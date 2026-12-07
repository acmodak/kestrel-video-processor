# SPDX-License-Identifier: GPL-3.0-or-later
"""Password, sessions, slow-down, and the API and automation server with a password."""

import base64
import json
import os
import socket
import stat
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from kestrel_ui import room as rm  # noqa: E402
from kestrel_ui.auth import COOKIE, Auth  # noqa: E402
from kestrel_ui.profiles import Profiles  # noqa: E402
from kestrel_ui.server import Api, make_handler  # noqa: E402


class FakeEngine:
    def call(self, cmd, **kw):
        if cmd == "status":
            return {"ok": True, "status": {"counters": {}}}
        if cmd == "get_settings":
            return {"ok": True, "settings": {"tonemap": {}}}
        return {"ok": True}


class AuthTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.t = [1000.0]
        self.auth = Auth(os.path.join(self.tmp.name, "auth.json"), clock=lambda: self.t[0])

    def tearDown(self):
        self.tmp.cleanup()

    def test_password_hash_only_and_private(self):
        self.assertFalse(self.auth.required)
        self.assertTrue(self.auth.check("anything"))
        with self.assertRaises(ValueError):
            self.auth.set_password("short")
        self.auth.set_password("correct horse")
        raw = open(self.auth.path).read()
        self.assertNotIn("correct horse", raw)
        self.assertEqual(stat.S_IMODE(os.stat(self.auth.path).st_mode), 0o600)
        self.assertTrue(self.auth.check("correct horse"))
        self.assertFalse(self.auth.check("wrong horse"))
        self.auth.set_password("")
        self.assertFalse(self.auth.required)

    def test_sessions_expire_and_end_on_change(self):
        self.auth.set_password("correct horse")
        tok = self.auth.new_session()
        self.assertTrue(self.auth.session_ok(tok))
        self.assertFalse(self.auth.session_ok(tok[:-1] + ("0" if tok[-1] != "0" else "1")))
        self.t[0] += 31 * 86400
        self.assertFalse(self.auth.session_ok(tok))
        self.t[0] -= 31 * 86400
        self.auth.set_password("battery staple")
        self.assertFalse(self.auth.session_ok(tok))  # new key: old sessions end

    def test_slow_down_after_failures(self):
        self.auth.set_password("correct horse")
        for _ in range(5):
            self.assertFalse(self.auth.attempt("10.0.0.2", "nope"))
        self.assertTrue(self.auth.blocked("10.0.0.2"))
        self.assertFalse(self.auth.attempt("10.0.0.2", "correct horse"))  # even the right one, for now
        self.assertTrue(self.auth.attempt("10.0.0.3", "correct horse"))   # other addresses are fine
        self.t[0] += 61
        self.assertTrue(self.auth.attempt("10.0.0.2", "correct horse"))

    def test_command_line_change_is_picked_up(self):
        other = Auth(self.auth.path)
        self.assertFalse(other.required)
        self.auth.set_password("correct horse")
        self.assertTrue(other.required)
        self.auth.set_password("")
        self.assertFalse(other.required)


class ServerAuthTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.auth = Auth(os.path.join(self.tmp.name, "auth.json"))
        api = Api(FakeEngine(), Profiles(os.path.join(self.tmp.name, "p")), auth=self.auth)
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(api))
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()
        self.base = f"http://127.0.0.1:{self.httpd.server_address[1]}"

    def tearDown(self):
        self.httpd.shutdown()
        self.httpd.server_close()
        self.tmp.cleanup()

    def req(self, path, method="GET", body=None, headers=None):
        data = json.dumps(body).encode() if body is not None else None
        h = dict(headers or {})
        if data:
            h["Content-Type"] = "application/json"
        r = urllib.request.Request(self.base + path, data=data, method=method, headers=h)
        try:
            with urllib.request.urlopen(r) as resp:
                return resp.status, json.loads(resp.read()), resp.headers
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read()), e.headers

    def test_open_until_a_password_is_set(self):
        self.assertEqual(self.req("/api/status")[0], 200)
        self.assertEqual(self.req("/api/auth")[1], {"required": False, "signed_in": True})
        code, out, h = self.req("/api/auth/password", "POST", {"new": "correct horse"})
        self.assertEqual(code, 200)
        cookie = h["Set-Cookie"].split(";")[0]
        self.assertIn("HttpOnly", h["Set-Cookie"])
        self.assertIn("SameSite=Strict", h["Set-Cookie"])
        # Others are locked out; this browser stays signed in.
        self.assertEqual(self.req("/api/status")[0], 401)
        self.assertEqual(self.req("/api/status", headers={"Cookie": cookie})[0], 200)
        self.assertEqual(self.req("/api/auth", headers={"Cookie": cookie})[1]["signed_in"], True)

    def test_login_basic_and_change(self):
        self.auth.set_password("correct horse")
        self.assertEqual(self.req("/api/auth")[1], {"required": True, "signed_in": False})
        self.assertEqual(self.req("/api/auth/login", "POST", {"password": "nope"})[0], 401)
        code, _, h = self.req("/api/auth/login", "POST", {"password": "correct horse"})
        self.assertEqual(code, 200)
        cookie = h["Set-Cookie"].split(";")[0]
        self.assertTrue(cookie.startswith(COOKIE + "="))
        # Scripts: HTTP Basic, any user name.
        basic = {"Authorization": "Basic " + base64.b64encode(b":correct horse").decode()}
        self.assertEqual(self.req("/api/status", headers=basic)[0], 200)
        # Changing needs the current password.
        self.assertEqual(self.req("/api/auth/password", "POST", {"current": "x", "new": "battery staple"},
                                  {"Cookie": cookie})[0], 401)
        self.assertEqual(self.req("/api/auth/password", "POST", {"current": "correct horse", "new": "battery staple"},
                                  {"Cookie": cookie})[0], 200)
        self.assertEqual(self.req("/api/status", headers={"Cookie": cookie})[0], 401)  # old session gone
        self.assertEqual(self.req("/api/status", headers=basic)[0], 401)

    def test_too_many_wrong_passwords(self):
        self.auth.set_password("correct horse")
        for _ in range(5):
            self.req("/api/auth/login", "POST", {"password": "nope"})
        self.assertEqual(self.req("/api/auth/login", "POST", {"password": "correct horse"})[0], 429)
        self.assertEqual(self.req("/api/status")[0], 429)

    def test_static_page_always_served(self):
        self.auth.set_password("correct horse")
        r = urllib.request.urlopen(self.base + "/")
        self.assertEqual(r.status, 200)


class AutomationAuthTest(unittest.TestCase):
    def test_auth_command(self):
        with tempfile.TemporaryDirectory() as d:
            auth = Auth(os.path.join(d, "auth.json"))
            auth.set_password("correct horse")
            room = rm.Room(os.path.join(d, "room.json"), FakeEngine())
            srv = rm.start_automation_server(room, "127.0.0.1", 0, auth)
            c = socket.create_connection(srv.server_address, timeout=3)
            f = c.makefile("rw", newline="\r\n")

            def ask(line):
                f.write(line + "\r\n")
                f.flush()
                return f.readline().strip()
            self.assertEqual(f.readline().strip(), "OK Kestrel ready")
            self.assertTrue(ask("HELLO").startswith("OK Kestrel"))
            self.assertEqual(ask("KEY menu"), "ERROR password needed: AUTH <password>")
            self.assertTrue(ask("AUTH nope").startswith("ERROR wrong password"))
            room.observe({"source": {"hdr": True}, "playback": {"state": "playing"}})  # no events before AUTH
            self.assertEqual(ask("AUTH correct horse"), "OK")
            self.assertEqual(ask("KEY menu"), "OK")
            auth.set_password("a new one")  # signs this connection out too
            self.assertEqual(ask("KEY menu"), "ERROR password needed: AUTH <password>")
            c.close()
            srv.shutdown()
            srv.server_close()


if __name__ == "__main__":
    unittest.main()
