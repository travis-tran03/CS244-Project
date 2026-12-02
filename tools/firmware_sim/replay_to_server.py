#!/usr/bin/env python3
"""Send the uploads the simulated board made to the real server/server.py and check the result.

The simulated secure element returns the SHA-256 digest the firmware asked it to sign. This script
checks that digest against the body, then signs the body with a throwaway P-256 key in the chip's
place, and checks that the real server accepts every message and stores what the board reported.
"""
import base64
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature

ROOT = Path(__file__).resolve().parents[2]
PORT = "8766"                               # same as mock/secrets.h SERVER_URL
PASSWORD = "sim-dashboard-password"
BASE = f"http://127.0.0.1:{PORT}"

fails = 0


def check(ok: bool, what: str) -> None:
    global fails
    print(f"  {'PASS' if ok else 'FAIL'}  {what}")
    fails += not ok


def sign(key, body: bytes) -> str:
    r, s = decode_dss_signature(key.sign(body, ec.ECDSA(hashes.SHA256())))
    return (r.to_bytes(32, "big") + s.to_bytes(32, "big")).hex()


def main() -> int:
    posts = [line.rstrip("\n").split("\t", 1) for line in open(sys.argv[1], encoding="utf8") if line.strip()]
    print(f"\n13. Simulated uploads -> real server ({len(posts)} messages)")
    check(all(sig == hashlib.sha256(body.encode()).hexdigest() + "0" * 64 for sig, body in posts),
          "the firmware asked the chip to sign the SHA-256 of exactly the bytes it sent")
    key = ec.generate_private_key(ec.SECP256R1())
    pub = key.public_key().public_bytes(serialization.Encoding.X962,
                                        serialization.PublicFormat.UncompressedPoint)[1:].hex()
    posts = [(sign(key, body.encode()), body) for _, body in posts]
    with tempfile.TemporaryDirectory() as tmp:
        env = dict(os.environ, IOT_DEVICE_PUBKEY=pub, IOT_DASH_PASSWORD=PASSWORD, IOT_PORT=PORT,
                   IOT_HOST="127.0.0.1", IOT_DB=str(Path(tmp) / "sim.db"))
        log_path = Path(tmp) / "server.log"
        with open(log_path, "w") as log:
            srv = subprocess.Popen([sys.executable, str(ROOT / "server" / "server.py")],
                                   env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            for _ in range(50):
                try:
                    urllib.request.urlopen(BASE + "/healthz", timeout=1)
                    break
                except OSError:
                    time.sleep(0.1)
            codes = []
            for sig, body in posts:
                req = urllib.request.Request(BASE + "/api/readings", data=body.encode(), method="POST",
                                             headers={"Content-Type": "application/json", "X-Signature": sig})
                try:
                    codes.append(urllib.request.urlopen(req, timeout=5).status)
                except urllib.error.HTTPError as e:
                    codes.append(e.code)
            bad = [c for c in codes if c != 200]
            check(not bad, f"server accepted every firmware message "
                           f"({codes.count(200)}/{len(codes)}; others: {sorted(set(bad))})")
            forged = urllib.request.Request(BASE + "/api/readings", data=posts[-1][1].replace("esp32-sim", "esp32-bad").encode(),
                                            method="POST", headers={"X-Signature": posts[-1][0]})
            try:
                forged_code = urllib.request.urlopen(forged, timeout=5).status
            except urllib.error.HTTPError as e:
                forged_code = e.code
            check(forged_code == 401, f"an altered message is rejected ({forged_code})")
            auth = "Basic " + base64.b64encode(f"admin:{PASSWORD}".encode()).decode()
            req = urllib.request.Request(BASE + "/api/readings?minutes=60&limit=20000", headers={"Authorization": auth})
            data = json.load(urllib.request.urlopen(req))
            rs = data["readings"]
            check(len(rs) == len(posts), f"dashboard API returns all {len(rs)} readings")
            check(any(r["alert"] for r in rs) and any(r["alert"] is False for r in rs),
                  "readings carry both alert=true and alert=false")
            check({r["threshold_c"] for r in rs} >= {28.0, 15.0, 23.8}, "threshold changes (28.0, 15.0, 23.8) are stored")
            check(any(r["buffered"] for r in rs), "readings that waited in flash are marked with a buffered count")
            gaps = sum(1 for a, b in zip(rs, rs[1:]) if b["seq"] - a["seq"] > 1)
            check(gaps >= 2, f"unsigned and dropped readings show up as missing seq numbers ({gaps} gaps)")
        finally:
            srv.terminate()
            srv.wait()
        log = log_path.read_text()
        check(log.count("ALERT START") >= 3 and "ALERT CLEARED" in log,
              f"server logged {log.count('ALERT START')} ALERT START and {log.count('ALERT CLEARED')} ALERT CLEARED")
    return fails


if __name__ == "__main__":
    sys.exit(main())
