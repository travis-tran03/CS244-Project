#!/usr/bin/env python3
"""Pretend to be the ESP32, for testing the server + dashboard without hardware.

NOT for the vertical-slice demo: that must use a real sensor value from the real board.

  python tools/fake_device.py --new-key            # once: makes a throwaway key, prints IOT_DEVICE_PUBKEY
  python tools/fake_device.py [--url http://localhost:8000] [--count 10] [--interval 2]
  python tools/fake_device.py --bad-signature      # must be rejected with 401
  python tools/fake_device.py --replay             # second send of the same message: 409
  python tools/fake_device.py --url https://localhost:8443 --cafile server/cert.pem
  python tools/fake_device.py --threshold 23 --count 40 --interval 1   # crosses the threshold: alerts
"""
import argparse
import json
import math
import secrets
import ssl
import time
import urllib.error
import urllib.request
from datetime import datetime, timezone
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature

KEY_FILE = Path(__file__).with_name("fake_device.key")   # test key only; *.key is git-ignored


def public_hex(key) -> str:
    return key.public_key().public_bytes(serialization.Encoding.X962,
                                         serialization.PublicFormat.UncompressedPoint)[1:].hex()


def sign(key, body: bytes) -> str:
    r, s = decode_dss_signature(key.sign(body, ec.ECDSA(hashes.SHA256())))
    return (r.to_bytes(32, "big") + s.to_bytes(32, "big")).hex()      # same layout as the ATECC608A


def post(url: str, key, doc: dict, ctx=None) -> int:
    body = json.dumps(doc, separators=(",", ":")).encode()
    sig = sign(key, body)
    req = urllib.request.Request(
        url + "/api/readings", data=body,
        headers={"Content-Type": "application/json", "X-Signature": sig}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=5, context=ctx) as r:
            return r.status
    except urllib.error.HTTPError as e:
        return e.code


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default="http://localhost:8000")
    ap.add_argument("--count", type=int, default=10)
    ap.add_argument("--interval", type=float, default=2.0)
    ap.add_argument("--bad-signature", action="store_true")
    ap.add_argument("--replay", action="store_true", help="send each message twice; the 2nd must be 409")
    ap.add_argument("--cafile", help="PEM to trust for https:// URLs (self-signed server cert)")
    ap.add_argument("--threshold", type=float, default=28.0,
                    help="alert threshold in C (simulated temps swing 20.5..23.5 C; use 23 to see alerts)")
    ap.add_argument("--new-key", action="store_true", help="create the test key and print its public half")
    a = ap.parse_args()
    if a.new_key:
        key = ec.generate_private_key(ec.SECP256R1())
        KEY_FILE.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                               serialization.NoEncryption()))
        print("IOT_DEVICE_PUBKEY=" + public_hex(key))
        return
    if not KEY_FILE.exists():
        raise SystemExit("run once with --new-key, then start the server with the printed IOT_DEVICE_PUBKEY")
    key = serialization.load_pem_private_key(KEY_FILE.read_bytes(), password=None)
    if a.bad_signature:
        key = ec.generate_private_key(ec.SECP256R1())     # a key the server does not know
    ctx = ssl.create_default_context(cafile=a.cafile) if a.url.startswith("https") else None
    boot_id = secrets.token_hex(4)
    t0 = time.time()
    alert = False
    for seq in range(a.count):
        temp = round(22 + 1.5 * math.sin(seq / 5), 2)
        # Same rule as the firmware: on at/above the threshold, off below threshold - 0.5 C.
        if not alert and temp >= a.threshold:
            alert = True
        elif alert and temp < a.threshold - 0.5:
            alert = False
        doc = {"device_id": "fake-01", "boot_id": boot_id, "seq": seq,
               "ts": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
               "uptime_s": int(time.time() - t0),
               "temp_c": temp, "pressure_hpa": round(1013 + 0.5 * math.cos(seq / 7), 2), "rssi_dbm": -55, "buffered": 0,
               "threshold_c": a.threshold, "alert": alert}
        code = post(a.url, key, doc, ctx=ctx)
        print(f"seq={seq} -> HTTP {code}")
        if a.replay:
            print(f"seq={seq} (replayed) -> HTTP {post(a.url, key, doc, ctx=ctx)}")
        time.sleep(a.interval)


if __name__ == "__main__":
    main()
