# SPDX-License-Identifier: GPL-3.0-or-later
"""packaging/kestrel-update: what counts as "still works", and going back."""
import argparse
import importlib.machinery
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

PATH = os.path.join(os.path.dirname(__file__), "..", "..", "packaging", "kestrel-update")


def load():
    sys.dont_write_bytecode = True
    loader = importlib.machinery.SourceFileLoader("kestrel_update", PATH)
    m = importlib.util.module_from_spec(importlib.util.spec_from_loader("kestrel_update", loader))
    loader.exec_module(m)
    return m


OLD, NEW = "0.1.0~alpha20261231.100000.aaaaaaa+ubuntu26.04", "0.1.0~alpha20261231.110000.bbbbbbb+ubuntu26.04"


def works(_version=OLD, **kw):
    w = {"version": _version, "capture": ["DeckLink", "V4L2"], "services": {"kestreld": "10", "kestrel-ui": "11"} if _version == OLD
         else {"kestreld": "20", "kestrel-ui": "21"},
         "engine": True, "gpu": "NVIDIA GeForce RTX 5070 Ti", "sink": "display", "picture": True, "doing": "menu",
         "card": "DeckLink 8K Pro", "tensorrt": True, "ncnn": True, "ui": True}
    w.update(kw)
    return w


def done(code=0, out=""):
    return subprocess.CompletedProcess([], code, stdout=out)


class Clock:
    def __init__(self):
        self.t = 0.0

    def __call__(self):
        return self.t

    def sleep(self, s):
        self.t += s


class Lost(unittest.TestCase):
    def setUp(self):
        self.u = load()

    def lost(self, before=None, **now):
        return self.u.lost(before or works(), works(NEW, **now), NEW)

    def test_same_box_is_fine(self):
        self.assertEqual(self.lost(services={"kestreld": "90", "kestrel-ui": "91"}), [])

    def test_each_loss_is_named(self):
        for now, words in [({"services": {"kestrel-ui": "9"}}, "kestreld is not running"),
                           ({"services": {"kestreld": "10", "kestrel-ui": "9"}}, "kestreld was not restarted"),
                           ({"engine": False, "gpu": ""}, "does not answer"),
                           ({"gpu": "llvmpipe"}, "graphics card"),
                           ({"card": ""}, "capture card"),
                           ({"capture": ["V4L2"]}, "DeckLink capture"),
                           ({"tensorrt": False}, "TensorRT"),
                           ({"ncnn": False}, "ncnn"),
                           ({"sink": ""}, "output"),
                           ({"picture": False}, "display"),
                           ({"ui": False}, "web UI"),
                           ({"version": ""}, "does not start")]:
            with self.subTest(words):
                got = self.lost(**now)
                self.assertEqual(len(got), 1, got)
                self.assertIn(words, got[0])

    def test_what_did_not_work_before_is_not_held_against_it(self):
        before = works(services={}, engine=False, gpu="", card="", tensorrt=False, ncnn=False, ui=False)
        self.assertEqual(self.lost(before, services={}, engine=False, gpu="", sink="", card="",
                                   tensorrt=False, ncnn=False, ui=False), [])

    def test_restart_ending_a_film_is_not_a_loss(self):
        self.assertEqual(self.lost(works(doing="playing"), doing="idle", sink="", picture=False), [])


class Wait(unittest.TestCase):
    def setUp(self):
        self.u, self.c = load(), Clock()

    def wait(self, look):
        return self.u.wait_well(works(), NEW, look=look, sleep=self.c.sleep, clock=self.c)

    def test_slow_start_is_waited_for(self):
        up = {"kestreld": "20", "kestrel-ui": "21"}
        self.assertEqual(self.wait(lambda: works(NEW, services=up, engine=self.c.t > 40)), [])
        self.assertGreater(self.c.t, 40 + self.u.STEADY_S - 1)

    def test_never_back(self):
        self.assertEqual(self.wait(lambda: works(NEW, engine=False)), ["the engine does not answer"])
        self.assertLess(self.c.t, self.u.READY_S + 5)

    def test_crash_loop_is_seen(self):
        # Up at every look, but each time as another process.
        got = self.wait(lambda: works(NEW, services={"kestreld": str(100 + int(self.c.t)), "kestrel-ui": "21"}))
        self.assertEqual(got, ["kestreld started and then stopped again"])


class Change(unittest.TestCase):
    """change_to with apt and the box replaced."""

    def setUp(self):
        self.u = load()
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.u.STATE = tmp.name
        self.put, self.said, self.started = [], [], []
        for name, value in {
                "installed": lambda: {"kestrel": OLD, "kestrel-ncnn": OLD},
                "run": lambda args, **kw: done(),
                "busy": lambda: "",
                "fetch": lambda v, names: [f"/{n}_{v}.deb" for n in names],
                "apt_install": lambda files, simulate=False: done(),
                "put_in": lambda files: self.put.append(files) or "",
                "start_again": lambda units: self.started.append(sorted(units)),
                "look": works, "wait_well": lambda before, v: [], "say": self.said.append}.items():
            setattr(self.u, name, value)
        p = mock.patch.object(self.u.signal, "signal")
        p.start()
        self.addCleanup(p.stop)

    def go(self, **kw):
        return self.u.change_to(NEW, argparse.Namespace(**dict({"now": False, "no_undo": False}, **kw)))

    def last(self):
        with open(os.path.join(self.u.STATE, "last.json")) as f:
            return json.load(f)

    def test_good_update_can_be_undone(self):
        self.assertEqual(self.go(), 0)
        self.assertEqual(self.put, [[f"/kestrel_{NEW}.deb", f"/kestrel-ncnn_{NEW}.deb"]])
        self.assertEqual((self.last()["result"], self.last()["undo"]), ("updated", OLD))

    def test_bad_update_goes_back(self):
        self.u.wait_well = lambda before, v: ["the engine does not answer"] if v == NEW else []
        self.assertEqual(self.go(), 2)
        self.assertEqual(self.put[-1], [f"/kestrel_{OLD}.deb", f"/kestrel-ncnn_{OLD}.deb"])
        self.assertEqual(self.started, [["kestrel-ui", "kestreld"]])   # what was up is started again
        self.assertEqual(self.last()["result"], "went back")

    def test_failed_install_goes_back(self):
        def half(files):    # dpkg got as far as one of the two packages
            self.put.append(files)
            self.u.installed = lambda: {"kestrel": files[0][9:-4], "kestrel-ncnn": OLD}
            return "dpkg: error" if NEW in files[0] else ""
        self.u.put_in = half
        self.assertEqual(self.go(), 2)
        self.assertEqual(len(self.put), 2)

    def test_install_that_changed_nothing(self):
        self.u.put_in = lambda files: self.put.append(files) or "E: Failed to fetch"
        with self.assertRaisesRegex(self.u.Stop, "Nothing was changed"):
            self.go()
        self.assertEqual(len(self.put), 1)      # nothing to go back from
        self.assertFalse(os.path.exists(os.path.join(self.u.STATE, "last.json")))

    def test_box_still_bad_after_going_back(self):
        self.u.wait_well = lambda before, v: ["the graphics card was X, now none"]
        self.assertEqual(self.go(), 3)
        self.assertEqual(self.last()["result"], "broken")

    def test_not_started(self):
        cases = {
            "playing": {"busy": lambda: "a film is playing"},
            "no way back": {"fetch": lambda v, names: ["/x.deb"] if v == NEW else None},
            "not in the repository": {"fetch": lambda v, names: None},
            "remove": {"apt_install": lambda f, simulate=False: done(0, "Inst kestrel\nRemv nvidia-driver-580-open [580]\n")},
            "held: libplacebo": {"apt_install": lambda f, simulate=False: done(0,
                "The following held packages will be changed:\n  kestrel libplacebo\nThe following packages will be upgraded:\n  x\n")},
        }
        for words, change in cases.items():
            keep = {k: getattr(self.u, k) for k in change}
            for k, v in change.items():
                setattr(self.u, k, v)
            with self.subTest(words), self.assertRaisesRegex(self.u.Stop, words):
                self.go()
            for k, v in keep.items():
                setattr(self.u, k, v)
        self.assertEqual(self.put, [])

    def test_now_and_no_undo(self):
        self.u.busy = lambda: "a film is playing"
        self.u.fetch = lambda v, names: ["/x.deb"] if v == NEW else None
        self.assertEqual(self.go(now=True, no_undo=True), 0)
        self.assertEqual(self.last()["undo"], "")


class Text(unittest.TestCase):
    def setUp(self):
        self.u = load()

    def test_channel(self):
        src = "Types: deb\nURIs: https://x\nSuites: resolute-stable\nComponents: main\n"
        self.assertEqual(self.u.channel_of(src), "stable")
        self.assertEqual(self.u.with_channel(src, "test"), src.replace("-stable", "-test"))
        self.assertEqual(self.u.channel_of("Suites: resolute\n"), "")

    def test_madison(self):
        text = (f"   kestrel | {NEW} | https://x resolute-test/main amd64 Packages\n"
                f"   kestrel | {OLD} | https://x resolute-test/main amd64 Packages\n")
        self.assertEqual(self.u.parse_madison(text), [NEW, OLD])

    def test_versions_cannot_be_paths(self):
        for v in ("../../etc", "1/2", "", "-o"):
            with self.assertRaises(self.u.Stop):
                self.u.folder(v)
        self.assertTrue(self.u.folder(NEW).endswith(NEW))

    @unittest.skipUnless(os.path.exists("/usr/bin/dpkg"), "needs dpkg")
    def test_order(self):
        # Same day: the later build is newer, whatever the commit ids are.
        a = "0.1.0~alpha20261231.090000.fffffff+ubuntu26.04"
        b = "0.1.0~alpha20261231.100000.0000000+ubuntu26.04"
        self.assertTrue(self.u.newer(b, a))
        self.assertTrue(self.u.newer(b, "0.1.0~alpha20261230.fffffff"))
        self.assertTrue(self.u.newer("0.1.0+ubuntu26.04", b))
        self.assertFalse(self.u.newer(a, a))


if __name__ == "__main__":
    unittest.main()
