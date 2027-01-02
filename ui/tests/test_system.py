# SPDX-License-Identifier: GPL-3.0-or-later
import os
import tempfile
import time
import unittest

from kestrel_ui.profiles import Profiles
from kestrel_ui.server import Api
from kestrel_ui.system import System, parse_show

SHOW = """Id=kestreld.service
LoadState=loaded
ActiveState=active
SubState=running
UnitFileState=enabled
ActiveEnterTimestamp=@1765500000
NRestarts=2
MainPID=1234

Id=kestrel-ui.service
LoadState=loaded
ActiveState=active
SubState=running
UnitFileState=enabled
ActiveEnterTimestamp=@1765500005
NRestarts=0
MainPID=1300

Id=kestrel-kodi.service
LoadState=loaded
ActiveState=inactive
SubState=dead
UnitFileState=disabled
ActiveEnterTimestamp=
NRestarts=0
MainPID=0
"""


class Fake:
    """Stands in for systemctl: records calls, answers `show`."""

    def __init__(self, show=SHOW, fail=None):
        self.calls, self.show, self.fail = [], show, fail

    def __call__(self, args, timeout=20):
        self.calls.append(args[1:])
        if args[1] == "show":
            return 0, self.show, ""
        if self.fail:
            return 1, "", self.fail
        return 0, "", ""


def wait_for(cond, s=2.0):
    end = time.time() + s
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.01)
    return False


class SystemTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.rule = os.path.join(self.tmp.name, "60-kestrel.rules")
        up = os.path.join(self.tmp.name, "uptime")
        with open(up, "w") as f:
            f.write("5432.10 9000.00\n")
        self.fake = Fake()
        self.sys = System(run=self.fake, delay_s=0.01, rules=[self.rule], uptime_path=up)

    def tearDown(self):
        self.tmp.cleanup()

    def test_parse_show(self):
        b = parse_show(SHOW)
        self.assertEqual([x["Id"] for x in b], ["kestreld.service", "kestrel-ui.service", "kestrel-kodi.service"])

    def test_status(self):
        st = self.sys.status()
        e, ui, k = st["services"]
        self.assertEqual((e["unit"], e["active"], e["enabled"], e["since"], e["restarts"], e["pid"]),
                         ("kestreld", "active", True, 1765500000, 2, 1234))
        self.assertEqual((k["active"], k["enabled"], k["since"], k["installed"]), ("inactive", False, 0, True))
        self.assertEqual(st["uptime_s"], 5432)
        self.assertFalse(st["allowed"])
        open(self.rule, "w").close()
        self.assertTrue(self.sys.status()["allowed"])

    def test_missing_unit(self):
        self.fake.show = SHOW.replace("LoadState=loaded\nActiveState=inactive", "LoadState=not-found\nActiveState=inactive")
        self.assertFalse(self.sys.status()["services"][2]["installed"])

    def test_restart_engine_now(self):
        self.sys.restart("kestreld")
        self.assertIn(["restart", "--no-block", "kestreld.service"], self.fake.calls)

    def test_restart_only_kestrel_units(self):
        for bad in ("ssh", "kestreld.service", "../x", ""):
            with self.assertRaises(ValueError):
                self.sys.restart(bad)
        self.assertEqual([c for c in self.fake.calls if c[0] != "show"], [])

    def test_web_ui_restarts_after_answering(self):
        r = self.sys.restart("kestrel-ui")
        self.assertTrue(r["later"])
        self.assertTrue(wait_for(lambda: ["restart", "kestrel-ui.service"] in self.fake.calls))
        self.assertTrue(wait_for(lambda: self.sys.pending == ""))

    def test_restart_all_skips_kodi_when_off(self):
        self.sys.restart_all()
        self.assertIn(["restart", "--no-block", "kestreld.service"], self.fake.calls)
        self.assertTrue(wait_for(lambda: ["restart", "kestrel-ui.service"] in self.fake.calls))

    def test_restart_all_includes_kodi_when_on(self):
        self.fake.show = SHOW.replace("UnitFileState=disabled", "UnitFileState=enabled")
        self.sys.restart_all()
        self.assertIn(["restart", "--no-block", "kestreld.service", "kestrel-kodi.service"], self.fake.calls)

    def test_reboot_later_and_once(self):
        self.sys.delay_s = 0.2
        self.sys.reboot()
        with self.assertRaises(ValueError):
            self.sys.reboot()  # already pending
        self.assertTrue(wait_for(lambda: ["reboot"] in self.fake.calls))

    def test_denied_explains(self):
        self.fake.fail = "Failed to restart kestreld.service: Access denied"
        with self.assertRaises(PermissionError) as c:
            self.sys.restart("kestreld")
        self.assertIn("polkitd", str(c.exception))

    def test_delayed_failure_is_kept(self):
        self.fake.fail = "Failed to reboot: Interactive authentication required."
        self.sys.reboot()
        self.assertTrue(wait_for(lambda: self.sys.status()["error"] != ""))
        self.assertIn("reboot failed", self.sys.status()["error"])
        self.assertEqual(self.sys.status()["pending"], "")


class SystemApiTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.fake = Fake()
        self.api = Api(None, Profiles(self.tmp.name), system=System(run=self.fake, delay_s=0.01, rules=[]))

    def tearDown(self):
        self.tmp.cleanup()

    def test_routes(self):
        code, st = self.api.handle("GET", "/api/system", None)
        self.assertEqual((code, len(st["services"])), (200, 3))
        self.assertEqual(self.api.handle("POST", "/api/system/restart/kestrel-kodi", {})[0], 200)
        self.assertIn(["restart", "--no-block", "kestrel-kodi.service"], self.fake.calls)
        self.assertEqual(self.api.handle("GET", "/api/system/reboot", None)[0], 404)

    def test_denied_is_403(self):
        self.fake.fail = "Access denied"
        code, out = self.api.handle("POST", "/api/system/restart/kestreld", {})
        self.assertEqual(code, 403)
        self.assertIn("polkitd", out["error"])


class RuleTest(unittest.TestCase):
    def test_closed_rules_folder(self):
        """Ubuntu 26.04: rules.d cannot be looked into; that is not "missing"."""
        from unittest import mock
        with mock.patch("os.stat", side_effect=PermissionError):
            self.assertTrue(System(run=Fake(), rules=["/etc/polkit-1/rules.d/60-kestrel.rules"]).status()["allowed"])
        self.assertFalse(System(run=Fake(), rules=["/nonexistent/x"]).status()["allowed"])


if __name__ == "__main__":
    unittest.main()
