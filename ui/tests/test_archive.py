# SPDX-License-Identifier: GPL-3.0-or-later
"""Daily log files: collected from both programs, moved after the day or deleted."""

import datetime
import gzip
import logging
import os
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from kestrel_ui import archive, logs  # noqa: E402


def ts(day, hh=12, mm=0, ss=0):
    return datetime.datetime.fromisoformat(f"{day} {hh:02d}:{mm:02d}:{ss:02d}").timestamp()


class Clock:
    def __init__(self, t):
        self.t = t

    def __call__(self):
        return self.t


class Engine:
    """The engine's "log" command over a list of lines."""

    def __init__(self):
        self.lines = []

    def add(self, t, msg, level="info", module="engine"):
        self.lines.append({"seq": len(self.lines) + 1, "time": t, "level": level, "module": module, "message": msg})

    def call(self, cmd, after=0, max=500):
        assert cmd == "log"
        out = [x for x in self.lines if x["seq"] > after][-max:]
        return {"ok": True, "lines": out, "last": len(self.lines), "level": "info"}


class DailyLogsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.state = os.path.join(self.tmp.name, "state")
        self.nas = os.path.join(self.tmp.name, "nas")
        os.makedirs(self.nas)
        self.clock = Clock(ts("2026-12-07", 21))
        self.engine = Engine()
        # The web UI's lines through a ring of the test's own, stamped with the fake clock.
        self.ring = logs.Ring()
        self.d = archive.DailyLogs(self.state, self.engine, clock=self.clock, ring=self.ring)

    def ui_line(self, level, module, msg):
        r = logging.LogRecord("kestrel." + module, level, __file__, 0, msg, None, None)
        r.created = self.clock()
        self.ring.emit(r)

    def tearDown(self):
        self.tmp.cleanup()

    def day_file(self, day):
        return os.path.join(self.state, "logs", f"kestrel-{day}.log")

    def test_both_programs_in_one_file_in_time_order(self):
        self.engine.add(ts("2026-12-07", 20, 59, 59), "clock: audio")
        self.ui_line(logging.WARNING, "room", "trigger 1 failed")
        self.engine.add(self.clock() + 0.5, "later engine line", "warn", "flow")
        self.d.collect()
        text = open(self.day_file("2026-12-07")).read().splitlines()
        self.assertEqual(len(text), 3)
        self.assertIn("engine info  engine    clock: audio", text[0])
        self.assertIn("ui     warn  room      trigger 1 failed", text[1])
        self.assertIn("engine warn  flow      later engine line", text[2])
        # Nothing new: nothing written twice.
        self.d.collect()
        self.assertEqual(len(open(self.day_file("2026-12-07")).read().splitlines()), 3)

    def test_lines_go_to_the_day_they_happened(self):
        self.engine.add(ts("2026-12-07", 23, 59, 59), "before midnight")
        self.clock.t = ts("2026-12-08", 0, 0, 1)
        self.engine.add(ts("2026-12-08", 0, 0, 0), "after midnight")
        self.d.collect()
        self.assertIn("before midnight", open(self.day_file("2026-12-07")).read())
        self.assertIn("after midnight", open(self.day_file("2026-12-08")).read())

    def test_no_folder_deletes_finished_days(self):
        self.engine.add(self.clock(), "monday")
        self.d.collect()
        self.clock.t = ts("2026-12-08", 0, 5)
        self.engine.add(self.clock(), "tuesday")
        self.d.collect()
        done = self.d.roll()
        self.assertEqual(done, ["kestrel-2026-12-07.log deleted (no folder set)"])
        self.assertFalse(os.path.exists(self.day_file("2026-12-07")))
        self.assertTrue(os.path.exists(self.day_file("2026-12-08")))  # today stays

    def test_moved_compressed_to_the_folder(self):
        self.d.set_config({"folder": self.nas})
        self.engine.add(self.clock(), "film night")
        self.d.collect()
        self.clock.t = ts("2026-12-08", 0, 5)
        self.assertEqual(self.d.roll(), ["kestrel-2026-12-07.log.gz moved"])
        moved = os.path.join(self.nas, "kestrel-2026-12-07.log.gz")
        with gzip.open(moved, "rt") as f:
            self.assertIn("film night", f.read())
        self.assertEqual(self.d.info()["waiting"], [])
        self.assertEqual(self.d.last_move["error"], "")
        self.assertFalse([n for n in os.listdir(self.nas) if n.endswith(".part")])

    def test_uncompressed_when_asked(self):
        self.d.set_config({"folder": self.nas, "compress": False})
        self.engine.add(self.clock(), "plain")
        self.d.collect()
        self.clock.t = ts("2026-12-08", 1)
        self.d.roll()
        self.assertIn("plain", open(os.path.join(self.nas, "kestrel-2026-12-07.log")).read())

    def test_unreachable_folder_waits_then_gives_up(self):
        self.d.set_config({"folder": self.nas})
        self.engine.add(self.clock(), "kept for later")
        self.d.collect()
        shutil.rmtree(self.nas)  # the NAS went away
        self.clock.t = ts("2026-12-08", 1)
        self.assertEqual(self.d.roll(), ["kestrel-2026-12-07.log.gz waiting"])
        self.assertIn("does not exist", self.d.last_move["error"])
        self.assertEqual(self.d.info()["waiting"], ["kestrel-2026-12-07.log.gz"])
        os.makedirs(self.nas)  # back the next day: moved then
        self.clock.t = ts("2026-12-09", 1)
        self.assertEqual(self.d.roll(), ["kestrel-2026-12-07.log.gz moved"])
        # Gone for good: deleted after PENDING_DAYS.
        self.engine.add(self.clock(), "lost")
        self.d.collect()
        shutil.rmtree(self.nas)
        self.clock.t = ts("2026-12-20", 1)
        self.assertEqual(self.d.roll(), [f"kestrel-2026-12-09.log.gz deleted after {archive.PENDING_DAYS} days"])
        self.assertEqual(self.d.info()["waiting"], [])

    def test_keep_days_tidies_only_kestrels_files(self):
        self.d.set_config({"folder": self.nas, "keep_days": 30})
        for name in ("kestrel-2026-10-01.log.gz", "kestrel-2026-11-20.log.gz", "holiday.jpg",
                     "kestrel-notes.log"):
            open(os.path.join(self.nas, name), "w").close()
        self.d.roll()
        self.assertEqual(sorted(os.listdir(self.nas)),
                         ["holiday.jpg", "kestrel-2026-11-20.log.gz", "kestrel-notes.log"])

    def test_configuration_is_checked(self):
        with self.assertRaises(ValueError):
            self.d.set_config({"folder": "relative/path"})
        with self.assertRaises(ValueError) as cm:
            self.d.set_config({"folder": os.path.join(self.tmp.name, "not-mounted")})
        self.assertIn("does not exist", str(cm.exception))
        with self.assertRaises(ValueError):
            self.d.set_config({"folder": self.nas, "keep_days": -1})
        self.assertEqual(self.d.set_config({"folder": self.nas + "/"})["folder"], self.nas)
        self.assertEqual(self.d.config()["folder"], self.nas)

    def test_restart_writes_nothing_twice(self):
        self.engine.add(self.clock(), "one")
        self.engine.add(self.clock() + 1, "two")
        self.d.collect()
        again = archive.DailyLogs(self.state, self.engine, clock=self.clock, ring=logs.Ring())  # kestrel-ui restarted
        self.engine.add(self.clock() + 2, "three")
        again.collect()
        text = open(self.day_file("2026-12-07")).read()
        self.assertEqual((text.count("one"), text.count("two"), text.count("three")), (1, 1, 1))

    def test_engine_restart_and_gaps_are_noted(self):
        for i in range(3):
            self.engine.add(self.clock() + i, f"old {i}")
        self.d.collect()
        self.engine.lines = []  # engine restarted: its count begins again
        self.engine.add(self.clock() + 10, "new start")
        self.d.collect()
        text = open(self.day_file("2026-12-07")).read()
        self.assertIn("(engine restarted)", text)
        self.assertIn("new start", text)


if __name__ == "__main__":
    unittest.main()
