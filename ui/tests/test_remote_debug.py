# SPDX-License-Identifier: GPL-3.0-or-later
import importlib.util
import json
import os
import stat
import tempfile
import unittest

from kestrel_ui.auth import Auth
from kestrel_ui.profiles import Profiles
from kestrel_ui.remote_debug import RemoteDebug
from kestrel_ui.server import Api


class Clock:
    def __init__(self):
        self.t = 1_765_000_000.0

    def __call__(self):
        return self.t


class RemoteDebugTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        d = self.tmp.name
        self.etc = os.path.join(d, "etc.json")
        self.boot = os.path.join(d, "boot_id")
        with open(self.boot, "w") as f:
            f.write("boot-1\n")
        self.clock = Clock()
        self.rd = RemoteDebug(os.path.join(d, "state"), etc_path=self.etc, boot_id_path=self.boot, clock=self.clock)

    def tearDown(self):
        self.tmp.cleanup()

    def test_default_is_read(self):
        st = self.rd.state()
        self.assertEqual((st["access"], st["source"], st["locked"]), ("read", "default", False))

    def test_off_and_read_last(self):
        self.assertEqual(self.rd.set("off")["access"], "off")
        self.clock.t += 365 * 86400
        self.assertEqual(self.rd.state()["access"], "off")

    def test_control_ends_after_its_time(self):
        st = self.rd.set("control", "1h")
        self.assertEqual((st["access"], st["until"]), ("control", round(self.clock.t) + 3600))
        self.clock.t += 3599
        self.assertEqual(self.rd.state()["access"], "control")
        self.clock.t += 2
        self.assertEqual(self.rd.state()["access"], "read")

    def test_control_until_restart(self):
        self.assertTrue(self.rd.set("control", "restart")["until_restart"])
        with open(self.boot, "w") as f:
            f.write("boot-2\n")
        self.assertEqual(self.rd.state()["access"], "read")

    def test_control_needs_an_end(self):
        with self.assertRaises(ValueError):
            self.rd.set("control")
        with self.assertRaises(ValueError):
            self.rd.set("everything")
        # A hand-written file with endless control is not honoured.
        os.makedirs(os.path.dirname(self.rd.path), exist_ok=True)
        with open(self.rd.path, "w") as f:
            json.dump({"access": "control", "until": 0, "boot_id": ""}, f)
        self.assertEqual(self.rd.state()["access"], "read")

    def test_file_is_group_readable_only(self):
        self.rd.set("control", "4h")
        self.assertEqual(stat.S_IMODE(os.stat(self.rd.path).st_mode), 0o640)

    def test_admin_file_wins_and_locks(self):
        self.rd.set("off")
        for content, level in (({"access": "control"}, "control"), ({"allow_control": True}, "control"),
                               ({"allow_control": False}, "read"), ({}, "read")):
            with open(self.etc, "w") as f:
                json.dump(content, f)
            st = self.rd.state()
            self.assertEqual((st["access"], st["source"], st["locked"]), (level, "admin", True), content)
        with self.assertRaises(PermissionError):
            self.rd.set("read")


class FakeEngine:
    def __init__(self):
        self.lines = [
            {"seq": 1, "time": 1.0, "level": "info", "module": "engine", "message": "started"},
            {"seq": 2, "time": 2.0, "level": "info", "module": "remote", "message": "kestrel-debug (amit): seek {\"to\":60}"},
            {"seq": 3, "time": 3.0, "level": "info", "module": "remote", "message": "kestrel-debug (amit): freeze {}"},
        ]

    def call(self, cmd, **args):
        if cmd == "log":
            return {"ok": True, "lines": self.lines, "last": 3, "level": "info"}
        return {"ok": False, "error": "unknown command"}


class ApiTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        d = self.tmp.name
        self.auth = Auth(os.path.join(d, "auth.json"))
        rd = RemoteDebug(os.path.join(d, "state"), etc_path=os.path.join(d, "none.json"),
                         boot_id_path=os.path.join(d, "none"))
        self.api = Api(FakeEngine(), Profiles(os.path.join(d, "profiles")), auth=self.auth, remote_debug=rd)

    def tearDown(self):
        self.tmp.cleanup()

    def test_get_lists_control_commands_newest_first(self):
        code, r = self.api.handle("GET", "/api/remote-debug", None)
        self.assertEqual((code, r["access"], r["password_set"]), (200, "read", False))
        self.assertEqual([c["time"] for c in r["commands"]], [3.0, 2.0])

    def test_control_needs_a_password(self):
        code, r = self.api.handle("POST", "/api/remote-debug", {"access": "control", "for": "1h"})
        self.assertEqual(code, 400)
        self.auth.set_password("correct horse")
        code, r = self.api.handle("POST", "/api/remote-debug", {"access": "control", "for": "1h"})
        self.assertEqual((code, r["access"]), (200, "control"))
        code, r = self.api.handle("POST", "/api/remote-debug", {"access": "control", "for": "forever"})
        self.assertEqual(code, 400)

    def test_off_without_password(self):
        code, r = self.api.handle("POST", "/api/remote-debug", {"access": "off"})
        self.assertEqual((code, r["access"]), (200, "off"))
        self.assertEqual(self.api.handle("POST", "/api/remote-debug", {"access": 3})[0], 400)


PLUGIN = os.path.join(os.path.dirname(__file__), "..", "..", "tools", "claude", "kestrel-debug", "server.py")


class PluginAgreesTest(unittest.TestCase):
    """The kestrel-debug plugin reads the same files with its own copy of the rules."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        d = self.tmp.name
        self.boot = os.path.join(d, "boot_id")
        with open(self.boot, "w") as f:
            f.write("boot-1\n")
        self.rd = RemoteDebug(os.path.join(d, "state"), etc_path=os.path.join(d, "etc.json"), boot_id_path=self.boot)
        spec = importlib.util.spec_from_file_location("kestrel_debug_plugin", PLUGIN)
        self.p = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.p)
        self.p.POLICY, self.p.UI_POLICY, self.p.BOOT_ID = self.rd.etc_path, self.rd.path, self.boot

    def tearDown(self):
        self.tmp.cleanup()

    def same(self):
        self.assertEqual(self.p.access()[0], self.rd.state()["access"])

    def test_levels(self):
        self.same()
        self.rd.set("off")
        self.same()
        res = self.p.call("kestrel_overview", {})
        self.assertTrue(res["isError"])
        self.assertIn("off", res["content"][0]["text"])
        self.rd.set("control", "restart")
        self.same()
        with open(self.boot, "w") as f:
            f.write("boot-2\n")
        self.same()
        with open(self.rd.etc_path, "w") as f:
            json.dump({"allow_control": True}, f)
        self.same()

    def test_control_refused_when_read(self):
        with self.assertRaises(PermissionError):
            self.p.tool_engine({"cmd": "seek", "args": {"to": 5}})


if __name__ == "__main__":
    unittest.main()
