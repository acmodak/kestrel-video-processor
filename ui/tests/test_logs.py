# SPDX-License-Identifier: GPL-3.0-or-later
"""Logging in kestrel-ui: line format, the ring, /api/logs and what gets logged."""

import io
import json
import logging
import os
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.dirname(__file__))

from kestrel_ui import logs  # noqa: E402
from kestrel_ui import room as rm  # noqa: E402
from kestrel_ui.auth import Auth  # noqa: E402
from kestrel_ui.engine_client import EngineClient  # noqa: E402
from kestrel_ui.profiles import Profiles  # noqa: E402
from kestrel_ui.server import Api, make_handler  # noqa: E402
from test_server import FakeEngine  # noqa: E402


def ui_lines(after=0):
    return logs.ring.recent(after)[0]


def messages(after=0):
    return [e["message"] for e in ui_lines(after)]


class Format(unittest.TestCase):
    def test_journal_and_terminal_lines(self):
        self.assertEqual(logs.format_line("error", "room", "x", 0, True), "<3>error room      x")
        self.assertTrue(logs.format_line("warn", "auth", "x", 0, True).startswith("<4>warn "))
        line = logs.format_line("info", "ui", "hello", 1765100000.25, False)
        self.assertRegex(line, r"^\d\d:\d\d:\d\d\.250 info  ui        hello$")

    def test_handler_writes_one_line_per_message(self):
        out = io.StringIO()
        h = logs.LineHandler(out, journal=True)
        lg = logging.getLogger("kestrel.fmt-test")
        lg.addHandler(h)
        try:
            lg.warning("two\nlines")
        finally:
            lg.removeHandler(h)
        self.assertEqual(out.getvalue(), "<4>warn  fmt-test  two lines\n")

    def test_exceptions_fold_onto_the_line(self):
        start = logs.ring.seq
        try:
            raise RuntimeError("boom")
        except RuntimeError:
            logs.get("ui").exception("it failed")
        (e,) = ui_lines(start)
        self.assertEqual(e["level"], "error")
        self.assertIn("it failed | Traceback", e["message"])
        self.assertIn("RuntimeError: boom", e["message"])
        self.assertNotIn("\n", e["message"])


class Ring(unittest.TestCase):
    def test_numbered_and_bounded(self):
        r = logs.Ring(size=3)
        lg = logging.getLogger("kestrel.ring-test")
        lg.addHandler(r)
        try:
            for i in range(5):
                lg.info("line %d", i)
        finally:
            lg.removeHandler(r)
        lines, last = r.recent()
        self.assertEqual(last, 5)
        self.assertEqual([x["message"] for x in lines], ["line 2", "line 3", "line 4"])
        self.assertEqual([x["message"] for x in r.recent(after=4)[0]], ["line 4"])
        self.assertEqual(lines[0]["module"], "ring-test")


class Logged(unittest.TestCase):
    def test_wrong_passwords_and_lockout(self):
        with tempfile.TemporaryDirectory() as d:
            a = Auth(os.path.join(d, "auth.json"))
            start = logs.ring.seq
            a.set_password("correct horse")
            for _ in range(5):
                a.attempt("10.0.0.9", "nope")
            m = messages(start)
            self.assertIn("password set: every other browser and connection is signed out", m)
            self.assertEqual(m.count("wrong password from 10.0.0.9"), 4)
            self.assertTrue(any("10.0.0.9: 5 wrong passwords" in x for x in m))
            # Further tries while blocked are refused without filling the log.
            n = len(m)
            a.attempt("10.0.0.9", "nope")
            self.assertEqual(len(messages(start)), n)
            # The password itself never appears.
            self.assertFalse(any("nope" in x or "correct horse" in x for x in messages(start)))

    def test_trigger_results_without_url_credentials(self):
        with tempfile.TemporaryDirectory() as d:
            room = rm.Room(os.path.join(d, "room.json"), None, runner=lambda a, st: "connection refused")
            room.set_config({"triggers": [{"name": "masking", "on": "aspect", "is": "wide",
                                           "action": {"type": "http", "method": "GET",
                                                      "url": "http://admin:secret@10.0.0.5/mask?w=1"}}]})
            start = logs.ring.seq
            room.test(0)
            (e,) = ui_lines(start)
            self.assertEqual(e["level"], "warn")
            self.assertEqual(e["module"], "room")
            self.assertIn("trigger 1 (masking) (test) -> http://10.0.0.5/mask?w=1 failed: connection refused",
                          e["message"])
            self.assertNotIn("secret", e["message"])


class Api_(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.sock = os.path.join(self.tmp.name, "k.sock")
        self.engine = FakeEngine(self.sock)
        self.api = Api(EngineClient(self.sock), Profiles(os.path.join(self.tmp.name, "p")))
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(self.api))
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()
        self.base = f"http://127.0.0.1:{self.httpd.server_address[1]}"

    def tearDown(self):
        self.httpd.shutdown()
        self.httpd.server_close()
        self.engine.srv.close()
        self.tmp.cleanup()

    def get(self, path):
        with urllib.request.urlopen(self.base + path) as r:
            return r.headers, r.read()

    def post(self, path):
        req = urllib.request.Request(self.base + path, data=b"{}", method="POST",
                                     headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req) as r:
            return json.loads(r.read())

    def test_both_logs_and_cursors(self):
        start = logs.ring.seq
        self.post("/api/save")
        _, body = self.get(f"/api/logs?ui_after={start}")
        r = json.loads(body)
        self.assertEqual([x["message"] for x in r["engine"]], ["started", "flow late"])
        self.assertEqual(r["engine_last"], 2)
        self.assertEqual(r["level"], "info")
        self.assertIn("settings saved", [x["message"] for x in r["ui"]])
        _, body = self.get(f"/api/logs?engine_after=1&ui_after={r['ui_last']}")
        r2 = json.loads(body)
        self.assertEqual([x["message"] for x in r2["engine"]], ["flow late"])
        self.assertEqual(r2["ui"], [])

    def test_engine_down_still_shows_the_ui_log(self):
        self.engine.srv.close()
        os.remove(self.sock)
        _, body = self.get("/api/logs")
        r = json.loads(body)
        self.assertIn("engine_error", r)
        self.assertIsInstance(r["ui"], list)

    def test_download_for_a_bug_report(self):
        headers, body = self.get("/api/logs/download")
        text = body.decode()
        self.assertIn("attachment", headers["Content-Disposition"])
        self.assertTrue(headers["Content-Type"].startswith("text/plain"))
        self.assertIn("Status:", text)
        self.assertIn("engine info  engine    started", text)
        self.assertIn("engine warn  flow      flow late", text)
        self.assertNotIn("tonemap", text)  # no settings in the download

    def test_internal_errors_answer_500_and_are_logged(self):
        start = logs.ring.seq

        def broken(*a, **k):
            raise KeyError("oops")
        self.api.handle = broken
        with self.assertRaises(urllib.error.HTTPError) as cm:
            self.get("/api/status")
        self.assertEqual(cm.exception.code, 500)
        (e,) = [x for x in ui_lines(start) if x["level"] == "error"]
        self.assertIn("GET /api/status failed", e["message"])
        self.assertIn("KeyError", e["message"])


if __name__ == "__main__":
    unittest.main()
