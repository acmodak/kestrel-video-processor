# SPDX-License-Identifier: GPL-3.0-or-later
import os
import stat
import tempfile
import unittest

from kestrel_ui.load import Load, parse_nvidia, NVIDIA_FIELDS


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def proc_stat(user, idle):
    return f"cpu  {user} 0 0 {idle} 0 0 0 0 0 0\ncpu0 0 0 0 0\n"


def pid_stat(comm, utime, stime):
    fields = ["S"] + ["0"] * 10 + [str(utime), str(stime)] + ["0"] * 30
    return f"42 ({comm}) " + " ".join(fields) + "\n"


class Clock:
    t = 100.0

    def __call__(self):
        return self.t


class LoadTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.proc = os.path.join(self.tmp.name, "proc")
        write(os.path.join(self.proc, "meminfo"), "MemTotal: 8192000 kB\nMemFree: 1 kB\nMemAvailable: 6144000 kB\n")
        write(os.path.join(self.proc, "1", "cmdline"), "/sbin/init\0")
        self.set_engine(0, 0, 0)
        self.clock = Clock()
        self.load = Load(proc=self.proc, sys=os.path.join(self.tmp.name, "sys"), nvidia_smi="", clock=self.clock)
        self.load._ticks = 100

    def tearDown(self):
        self.tmp.cleanup()

    def set_engine(self, total_user, present, flow, box_user=0, box_idle=0):
        write(os.path.join(self.proc, "stat"), proc_stat(box_user, box_idle))
        d = os.path.join(self.proc, "42")
        write(os.path.join(d, "cmdline"), "/usr/local/bin/kestreld\0--socket\0")
        write(os.path.join(d, "stat"), pid_stat("kestrel-present", total_user, 0))
        write(os.path.join(d, "status"), "Name: kestreld\nVmRSS:  2160564 kB\n")
        write(os.path.join(d, "task", "42", "stat"), pid_stat("kestrel-present", present, 0))
        write(os.path.join(d, "task", "43", "stat"), pid_stat("kestrel flow", flow, 0))

    def test_cpu_engine_threads_memory(self):
        self.assertNotIn("cpu", self.load.sample())  # first sample: nothing to compare yet
        # One second later: box 25 % busy; engine used 1.5 cores (present 1.0, flow 0.5).
        self.clock.t += 1.0
        self.set_engine(150, 100, 50, box_user=100, box_idle=300)
        s = self.load.sample()
        self.assertEqual(s["cpu"], 25.0)
        self.assertEqual(s["engine"]["cpu"], 150.0)
        self.assertEqual(s["engine"]["rss_mb"], 2110)
        self.assertEqual(s["engine"]["threads"], [{"name": "kestrel-present", "cpu": 100.0},
                                                  {"name": "kestrel flow", "cpu": 50.0}])
        self.assertEqual(s["memory"], {"used_mb": 2000, "total_mb": 8000})
        self.assertNotIn("gpu", s)
        self.assertEqual(self.load.get()["cpu"], 25.0)

    def test_no_engine(self):
        import shutil
        shutil.rmtree(os.path.join(self.proc, "42"))
        self.load.sample()
        self.clock.t += 1
        self.assertNotIn("engine", self.load.sample())

    def test_amd_sysfs(self):
        dev = os.path.join(self.tmp.name, "sys", "class", "drm", "card0", "device")
        write(os.path.join(dev, "gpu_busy_percent"), "63\n")
        write(os.path.join(dev, "mem_info_vram_used"), str(3 * 2**30))
        write(os.path.join(dev, "mem_info_vram_total"), str(8 * 2**30))
        g = self.load.sample()["gpu"]
        self.assertEqual((g["busy"], g["mem_used_mb"], g["mem_total_mb"]), (63.0, 3072, 8192))

    def test_capture_fan(self):
        hw = os.path.join(self.tmp.name, "sys", "class", "hwmon")
        for d, files in {"hwmon0": {"name": "coretemp\n"},
                         "hwmon3": {"name": "nct6798\n", "fan1_input": "3120\n", "pwm1": "158\n", "fan2_input": "900\n"}}.items():
            os.makedirs(os.path.join(hw, d))
            for f, v in files.items():
                with open(os.path.join(hw, d, f), "w") as h:
                    h.write(v)
        conf = os.path.join(self.tmp.name, "capture-fan")
        l = Load(sys=os.path.join(self.tmp.name, "sys"), nvidia_smi="", fan_file=conf)

        def fan(text):
            with open(conf, "w") as h:
                h.write(text)
            return l._capture_fan()
        self.assertIsNone(l._capture_fan())  # not set up
        self.assertEqual(fan("nct6 1\n"), {"rpm": 3120, "percent": 62})
        self.assertEqual(fan("nct6798 2"), {"rpm": 900})  # no speed control
        for bad in ("", "nct6", "nct6 x", "nct6 5", "it87 1"):
            self.assertIsNone(fan(bad), bad)

    def test_nvidia_smi(self):
        # A fake nvidia-smi that knows only the older throttle field name.
        fake = os.path.join(self.tmp.name, "nvidia-smi")
        write(fake, "#!/bin/sh\ncase \"$1\" in *clocks_event_reasons*) exit 2;; esac\n"
                    "echo '71, 34, 5120, 8192, 64, 1607, 1911, 120.5, NVIDIA GeForce GTX 1070, 0x0000000000000040'\n")
        os.chmod(fake, os.stat(fake).st_mode | stat.S_IEXEC)
        self.load.nvidia_smi = fake
        g = self.load.sample()["gpu"]
        self.assertEqual(g["name"], "NVIDIA GeForce GTX 1070")
        self.assertEqual((g["busy"], g["decoder"], g["mem_used_mb"], g["temp_c"], g["clock_mhz"]),
                         (71.0, 34.0, 5120.0, 64.0, 1607.0))
        self.assertEqual(g["slowed"], ["temperature"])
        self.assertEqual(self.load._throttle_field, "clocks_throttle_reasons.active")

    def test_parse_nvidia_not_supported(self):
        g = parse_nvidia("[N/A], [N/A], 100, 8192, 50, 300, 1900, [N/A], Some GPU\n", NVIDIA_FIELDS)
        self.assertNotIn("busy", g)
        self.assertEqual(g["mem_used_mb"], 100.0)


if __name__ == "__main__":
    unittest.main()
