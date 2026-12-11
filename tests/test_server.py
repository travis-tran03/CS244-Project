#!/usr/bin/env python3
"""Automated server tests (no hardware, no installs: standard library only).

Run from the repository root:

    python -m unittest discover -s tests -v

Each run starts a private copy of server/server.py on a free port with a throwaway database and
throwaway secrets, so it never touches your real data or environment. See docs/TEST_PLAN.md.
"""
import base64
import hashlib
import hmac
import json
import os
import secrets
import socket
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SERVER = ROOT / "server" / "server.py"
KEY = "unit-test-key-" + secrets.token_hex(8)
DASH_PW = "unit-test-pw-" + secrets.token_hex(6)


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def run_server(env_extra=None, port=None):
    port = port or free_port()
    tmp = tempfile.mkdtemp()
    env = {k: v for k, v in os.environ.items() if not k.startswith("IOT_")}
    env.update({"IOT_PORT": str(port), "IOT_HOST": "127.0.0.1", "IOT_DB": os.path.join(tmp, "t.db"),
                "IOT_SHARED_KEY": KEY, "IOT_DASH_PASSWORD": DASH_PW})
    env.update(env_extra or {})
    proc = subprocess.Popen([sys.executable, "-I", str(SERVER)], env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    return proc, port


def wait_up(port, proc, timeout=10):
    end = time.time() + timeout
    while time.time() < end:
        if proc.poll() is not None:
            return False
        try:
            urllib.request.urlopen(f"http://127.0.0.1:{port}/healthz", timeout=1).read()
            return True
        except Exception:
            time.sleep(0.1)
    return False


def http(method, url, body=None, headers=None):
    req = urllib.request.Request(url, data=body, headers=headers or {}, method=method)
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        try:
            return e.code, e.read()
        finally:
            e.close()


def basic(user="admin", pw=DASH_PW):
    return {"Authorization": "Basic " + base64.b64encode(f"{user}:{pw}".encode()).decode()}


class ServerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.proc, cls.port = run_server()
        if not wait_up(cls.port, cls.proc):
            raise RuntimeError("server did not start: " + cls.proc.stderr.read())
        cls.base = f"http://127.0.0.1:{cls.port}"
        cls.boot = secrets.token_hex(4)

    @classmethod
    def tearDownClass(cls):
        cls.proc.terminate()
        cls.proc.wait(timeout=5)
        cls.proc.stdout.close()
        cls.proc.stderr.close()

    def doc(self, seq, **kw):
        d = {"device": "test-01", "boot_id": self.boot, "seq": seq, "uptime_s": seq * 5,
             "temp_c": 22.5, "pressure_hpa": 1013.2, "rssi": -55, "threshold_c": 28.0, "alert": False}
        d.update(kw)
        return d

    def post(self, doc, key=KEY, raw=None):
        body = raw if raw is not None else json.dumps(doc, separators=(",", ":")).encode()
        sig = hmac.new(key.encode(), body, hashlib.sha256).hexdigest()
        return http("POST", self.base + "/api/readings", body,
                    {"Content-Type": "application/json", "X-Signature": sig})[0]

    # T-01 ... see docs/TEST_PLAN.md for the matching manual and hardware tests
    def test_01_valid_signed_reading_is_stored(self):
        self.assertEqual(self.post(self.doc(1)), 200)
        code, body = http("GET", self.base + "/api/latest", headers=basic())
        self.assertEqual(code, 200)
        r = json.loads(body)["reading"]
        self.assertEqual((r["device"], r["seq"], r["temp_c"]), ("test-01", 1, 22.5))

    def test_02_bad_signature_rejected(self):
        self.assertEqual(self.post(self.doc(2), key="some-other-key-0123456789"), 401)

    def test_03_missing_signature_rejected(self):
        body = json.dumps(self.doc(3)).encode()
        self.assertEqual(http("POST", self.base + "/api/readings", body)[0], 401)

    def test_04_replay_and_out_of_order_rejected(self):
        self.assertEqual(self.post(self.doc(10)), 200)
        self.assertEqual(self.post(self.doc(10)), 409)   # same seq again
        self.assertEqual(self.post(self.doc(9)), 409)    # older seq
        self.assertEqual(self.post(self.doc(11)), 200)

    def test_05_new_boot_id_restarts_sequence(self):
        other = secrets.token_hex(4)
        self.assertEqual(self.post(self.doc(1, boot_id=other)), 200)

    def test_06_out_of_range_values_rejected(self):
        self.assertEqual(self.post(self.doc(20, temp_c=200.0)), 422)
        self.assertEqual(self.post(self.doc(21, pressure_hpa=5.0)), 422)

    def test_07_malformed_fields_rejected(self):
        self.assertEqual(self.post(self.doc(22, boot_id="NOT-HEX!")), 422)
        self.assertEqual(self.post(self.doc(23, alert="yes")), 422)
        self.assertEqual(self.post(None, raw=b"not json"), 400)

    def test_08_oversized_body_rejected(self):
        self.assertEqual(self.post(self.doc(24, device="x"), raw=b"{" + b" " * 3000 + b"}"), 413)

    def test_09_dashboard_requires_login(self):
        for path in ("/", "/api/latest", "/api/readings"):
            self.assertEqual(http("GET", self.base + path)[0], 401, path)
            self.assertEqual(http("GET", self.base + path, headers=basic(pw="wrong-password-123"))[0], 401, path)
            self.assertEqual(http("GET", self.base + path, headers=basic())[0], 200, path)

    def test_10_healthz_is_public_and_leaks_nothing(self):
        code, body = http("GET", self.base + "/healthz")
        self.assertEqual((code, json.loads(body)), (200, {"ok": True}))

    def test_11_security_headers_present(self):
        req = urllib.request.Request(self.base + "/api/latest", headers=basic())
        with urllib.request.urlopen(req, timeout=5) as r:
            self.assertEqual(r.headers["X-Content-Type-Options"], "nosniff")
            self.assertEqual(r.headers["X-Frame-Options"], "DENY")
            self.assertIn("default-src 'self'", r.headers["Content-Security-Policy"])

    def test_12_alert_flag_round_trips(self):
        self.assertEqual(self.post(self.doc(30, temp_c=30.0, alert=True)), 200)
        r = json.loads(http("GET", self.base + "/api/latest", headers=basic())[1])["reading"]
        self.assertTrue(r["alert"])
        self.assertEqual(r["threshold_c"], 28.0)

    def test_13_unknown_path_and_method(self):
        self.assertEqual(http("POST", self.base + "/api/command", b"{}")[0], 404)  # no command path exists
        self.assertEqual(http("GET", self.base + "/nope", headers=basic())[0], 404)


class StartupGuardTests(unittest.TestCase):
    """The server must refuse to start with weak or missing secrets (no default credentials)."""

    def fails(self, env):
        proc, port = run_server(env)
        try:
            return proc.wait(timeout=10) != 0
        except subprocess.TimeoutExpired:
            proc.kill()
            return False
        finally:
            proc.stdout.close()
            proc.stderr.close()

    def test_short_key_refused(self):
        self.assertTrue(self.fails({"IOT_SHARED_KEY": "short"}))

    def test_placeholder_key_refused(self):
        self.assertTrue(self.fails({"IOT_SHARED_KEY": "change-me-to-a-long-random-string"}))

    def test_missing_dashboard_password_refused(self):
        self.assertTrue(self.fails({"IOT_DASH_PASSWORD": ""}))

    def test_weak_dashboard_password_refused(self):
        self.assertTrue(self.fails({"IOT_DASH_PASSWORD": "short"}))


class FakeDeviceTests(unittest.TestCase):
    """tools/fake_device.py works against the server, as the README says."""

    def test_fake_device_end_to_end(self):
        proc, port = run_server()
        try:
            self.assertTrue(wait_up(port, proc))
            env = {**os.environ, "IOT_SHARED_KEY": KEY}
            out = subprocess.run([sys.executable, "-I", str(ROOT / "tools" / "fake_device.py"),
                                  "--url", f"http://127.0.0.1:{port}", "--count", "3", "--interval", "0"],
                                 env=env, capture_output=True, text=True, timeout=30).stdout
            self.assertEqual(out.count("HTTP 200"), 3, out)
            out = subprocess.run([sys.executable, "-I", str(ROOT / "tools" / "fake_device.py"),
                                  "--url", f"http://127.0.0.1:{port}", "--count", "1", "--interval", "0",
                                  "--bad-signature"], env=env, capture_output=True, text=True, timeout=30).stdout
            self.assertIn("HTTP 401", out)
        finally:
            proc.terminate()
            proc.wait(timeout=5)
            proc.stdout.close()
            proc.stderr.close()


if __name__ == "__main__":
    unittest.main()
