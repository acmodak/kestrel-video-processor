# SPDX-License-Identifier: GPL-3.0-or-later
"""How busy the box is: CPU (whole box, the engine, its busiest threads; its
temperature and power), memory, the GPU (Nvidia through nvidia-smi; AMD through
sysfs) and the fans on the motherboard.

Sampled about once a second on a background thread; GET /api/load returns the
latest sample. Nothing here talks to the engine: Kestrel's own timings (GPU
time per refresh, motion time per film frame) come from /api/status and the web
UI puts the two side by side.
"""

import os
import shutil
import subprocess
import threading
import time

NVIDIA_FIELDS = ["utilization.gpu", "utilization.decoder", "memory.used", "memory.total", "temperature.gpu",
                 "clocks.gr", "clocks.max.gr", "power.draw", "fan.speed", "name"]
# Older drivers call it clocks_throttle_reasons, newer clocks_event_reasons.
THROTTLE_FIELDS = ["clocks_event_reasons.active", "clocks_throttle_reasons.active"]
# Reasons that mean the card is slowed down (not idle or app-clock limits).
THROTTLE_BITS = {0x20: "power", 0x40: "temperature", 0x8: "power brake", 0x80: "power", 0x100: "temperature"}
# hwmon chips that measure the CPU, with the label of the whole-chip sensor, best first.
CPU_CHIPS = {"coretemp": ("Package id",), "k10temp": ("Tdie", "Tctl"), "zenpower": ("Tdie", "Tctl")}
# Without one of those (ARM boards): the kernel's thermal zones, best first.
CPU_ZONES = ("x86_pkg_temp", "cpu-thermal", "cpu_thermal", "package-thermal", "soc-thermal")
GPU_CHIPS = ("amdgpu", "radeon", "nouveau")  # their fans are the graphics card's


def _num(s):
    try:
        return float(s)
    except (TypeError, ValueError):
        return None


class Load:
    def __init__(self, proc="/proc", sys="/sys", nvidia_smi=None, engine_name="kestreld", clock=time.monotonic,
                 fan_file="/etc/kestrel/capture-fan", names_file="/etc/kestrel/fans"):
        self.proc = proc
        self.sys = sys
        self.engine_name = engine_name
        self.clock = clock
        self.fan_file = fan_file
        self.names_file = names_file
        self._fans_seen = set()  # (chip folder, header): turned at least once since the start
        self._energy = None  # (time, {package: microjoules})
        self._cpu_name = None
        self.nvidia_smi = nvidia_smi if nvidia_smi is not None else shutil.which("nvidia-smi")
        self._throttle_field = None
        self._prev = None  # (time, box (busy, total), engine ticks, {tid: ticks})
        self._ticks = os.sysconf("SC_CLK_TCK") if hasattr(os, "sysconf") else 100
        self._ncpu = os.cpu_count() or 1
        self._pid = None
        self.latest = {}
        self._lock = threading.Lock()
        self._stop = threading.Event()

    # ------------------------------------------------------------------ CPU
    def _read(self, path):
        with open(path) as f:
            return f.read()

    def _box_cpu(self):
        f = self._read(os.path.join(self.proc, "stat")).splitlines()[0].split()[1:]
        v = [int(x) for x in f]
        idle = v[3] + (v[4] if len(v) > 4 else 0)
        return sum(v) - idle, sum(v)

    def _find_engine(self):
        if self._pid and os.path.exists(os.path.join(self.proc, str(self._pid))):
            return self._pid
        self._pid = None
        for d in os.listdir(self.proc):
            if not d.isdigit():
                continue
            try:
                exe = os.readlink(os.path.join(self.proc, d, "exe"))
            except OSError:
                try:  # another user's process: its exe link is hidden, its name isn't
                    comm = self._read(os.path.join(self.proc, d, "cmdline")).split("\0")[0]
                    exe = comm
                except OSError:
                    continue
            if os.path.basename(exe.replace(" (deleted)", "")) == self.engine_name:
                self._pid = int(d)
                break
        return self._pid

    @staticmethod
    def _stat_fields(text):
        # comm can hold spaces and brackets: split after the last ')'
        close = text.rindex(")")
        comm = text[text.index("(") + 1:close]
        rest = text[close + 2:].split()
        return comm, rest

    def _engine_cpu(self, pid):
        comm, f = self._stat_fields(self._read(os.path.join(self.proc, str(pid), "stat")))
        total = int(f[11]) + int(f[12])  # utime + stime
        rss_kb = 0
        for line in self._read(os.path.join(self.proc, str(pid), "status")).splitlines():
            if line.startswith("VmRSS:"):
                rss_kb = int(line.split()[1])
        threads = {}
        task = os.path.join(self.proc, str(pid), "task")
        for tid in os.listdir(task):
            try:
                name, tf = self._stat_fields(self._read(os.path.join(task, tid, "stat")))
                threads[int(tid)] = (name, int(tf[11]) + int(tf[12]))
            except (OSError, ValueError, IndexError):
                pass
        return total, rss_kb, threads

    def _mem(self):
        m = {}
        for line in self._read(os.path.join(self.proc, "meminfo")).splitlines():
            k, _, v = line.partition(":")
            if k in ("MemTotal", "MemAvailable"):
                m[k] = int(v.split()[0])
        if "MemTotal" in m and "MemAvailable" in m:
            return {"used_mb": round((m["MemTotal"] - m["MemAvailable"]) / 1024), "total_mb": round(m["MemTotal"] / 1024)}
        return None

    # ------------------------------------------------------------------ CPU temperature, power
    def _hwmon(self):
        """[(folder, chip name)], in the kernel's order."""
        root = os.path.join(self.sys, "class", "hwmon")
        out = []
        try:
            dirs = sorted(os.listdir(root), key=lambda d: (len(d), d))
        except OSError:
            return out
        for d in dirs:
            try:
                out.append((os.path.join(root, d), self._read(os.path.join(root, d, "name")).strip()))
            except OSError:
                pass
        return out

    def _int(self, *path):
        try:
            return int(self._read(os.path.join(*path)))
        except (OSError, ValueError):
            return None

    def _cpu_temp(self, chips):
        """(°C, the CPU's own limit or None); the hottest CPU when there are several."""
        found = []
        for d, chip in chips:
            best = None
            for f in os.listdir(d) if chip in CPU_CHIPS else ():
                if not (f.startswith("temp") and f.endswith("_label")):
                    continue
                try:
                    label = self._read(os.path.join(d, f)).strip()
                except OSError:
                    continue
                rank = next((i for i, w in enumerate(CPU_CHIPS[chip]) if label.startswith(w)), None)
                t = self._int(d, f[:-6] + "_input")
                if rank is not None and t is not None and (best is None or rank < best[0]):
                    best = (rank, t, self._int(d, f[:-6] + "_crit"))
            if best:
                found.append(best[1:])
        if found:
            t, crit = max(found, key=lambda x: x[0])
            return t / 1000, crit / 1000 if crit and crit > 0 else None
        root = os.path.join(self.sys, "class", "thermal")
        zones = {}
        try:
            for z in sorted(os.listdir(root)):
                if z.startswith("thermal_zone"):
                    t = self._int(root, z, "temp")
                    if t is not None:
                        zones.setdefault(self._read(os.path.join(root, z, "type")).strip(), t)
        except OSError:
            pass
        t = next((zones[z] for z in CPU_ZONES if z in zones), None)
        return (None if t is None else t / 1000), None

    def _cpu_power(self, now):
        """Watts since the last sample, from the CPU's energy counters (Intel,
        and AMD Ryzen under the same name). Only root may read them, unless
        kestrel-ui.service has opened them to the kestrel group."""
        root = os.path.join(self.sys, "class", "powercap")
        energy, span = {}, {}
        try:
            for z in os.listdir(root):
                # intel-rapl:0 is a whole CPU; intel-rapl:0:0 a part of it.
                if z.startswith("intel-rapl:") and z.count(":") == 1 \
                        and self._read(os.path.join(root, z, "name")).startswith("package"):
                    energy[z] = int(self._read(os.path.join(root, z, "energy_uj")))
                    span[z] = self._int(root, z, "max_energy_range_uj") or 0
        except (OSError, ValueError):
            energy = {}
        prev, self._energy = self._energy, (now, energy)
        if not energy or not prev or prev[1].keys() != energy.keys() or now <= prev[0]:
            return None
        used = 0
        for z, e in energy.items():
            d = e - prev[1][z]
            if d < 0:  # the counter started again from 0
                d += span[z]
            if d < 0:
                return None
            used += d
        return used / 1e6 / (now - prev[0])

    def _cpu_model(self):
        if self._cpu_name is None:
            self._cpu_name = ""
            try:
                for line in self._read(os.path.join(self.proc, "cpuinfo")).splitlines():
                    k, _, v = line.partition(":")
                    if k.strip() == "model name":
                        self._cpu_name = " ".join(v.replace("(R)", "").replace("(TM)", "").split())
                        break
            except OSError:
                pass
        return self._cpu_name

    def _cpu_info(self, now, chips):
        temp, limit = self._cpu_temp(chips)
        power = self._cpu_power(now)
        out = {"name": self._cpu_model() or None, "temp_c": None if temp is None else round(temp, 1),
               "limit_c": limit, "power_w": None if power is None else round(power, 1)}
        return {k: v for k, v in out.items() if v is not None}

    # ------------------------------------------------------------------ fans
    def _fan_lines(self, path):
        """Lines "CHIP N [NAME]" of a settings file: [(chip or its start, header, name)]."""
        out = []
        try:
            lines = self._read(path).splitlines()
        except (OSError, ValueError):
            return out
        for line in lines:
            p = line.split("#")[0].split(None, 2)
            if len(p) >= 2 and p[1].isdecimal():
                out.append((p[0], int(p[1]), p[2].strip() if len(p) > 2 else ""))
        return out

    def _fans(self, chips):
        """Every fan on the motherboard that turns, or has turned since the
        start. The board does not say what a header cools: names_file does, a
        line each, "CHIP N NAME" (e.g. "nct6 2 CPU fan"); a fan named there is
        always shown. The capture card's fan has its own place."""
        names = self._fan_lines(self.names_file)
        card = self._fan_lines(self.fan_file)[:1]
        out = []
        for d, chip in chips:
            if chip in GPU_CHIPS:
                continue
            try:
                heads = sorted(int(f[3:-6]) for f in os.listdir(d)
                               if f.startswith("fan") and f.endswith("_input") and f[3:-6].isdecimal())
            except OSError:
                continue
            for n in heads:
                if any(chip.startswith(c) and n == k for c, k, _ in card):
                    continue
                rpm = self._int(d, f"fan{n}_input")
                if rpm is None:
                    continue
                if rpm > 0:
                    self._fans_seen.add((d, n))
                name = next((w for c, k, w in names if w and chip.startswith(c) and k == n), "")
                if not name and (d, n) not in self._fans_seen:
                    continue  # nothing plugged in
                if not name:
                    try:
                        name = self._read(os.path.join(d, f"fan{n}_label")).strip()
                    except OSError:
                        pass
                out.append({"name": name or f"Fan {n}", "rpm": rpm})
        return out

    # ------------------------------------------------------------------ GPU
    def _nvidia(self):
        if not self.nvidia_smi:
            return None
        fields = NVIDIA_FIELDS + ([self._throttle_field] if self._throttle_field else [])
        tries = [fields] if self._throttle_field else [NVIDIA_FIELDS + [t] for t in THROTTLE_FIELDS] + [NVIDIA_FIELDS]
        for fl in tries:
            try:
                r = subprocess.run([self.nvidia_smi, "--query-gpu=" + ",".join(fl), "--format=csv,noheader,nounits"],
                                   capture_output=True, text=True, timeout=3)
            except (OSError, subprocess.TimeoutExpired):
                return None
            if r.returncode == 0 and r.stdout.strip():
                if len(fl) > len(NVIDIA_FIELDS):
                    self._throttle_field = fl[-1]
                return parse_nvidia(r.stdout, fl)
        return None

    def _sysfs_gpu(self):
        drm = os.path.join(self.sys, "class", "drm")
        try:
            cards = sorted(c for c in os.listdir(drm) if c.startswith("card") and "-" not in c)
        except OSError:
            return None
        for c in cards:
            dev = os.path.join(drm, c, "device")
            busy = os.path.join(dev, "gpu_busy_percent")  # amdgpu
            if os.path.exists(busy):
                g = {"name": c, "busy": _num(self._read(busy).strip())}
                used, total = os.path.join(dev, "mem_info_vram_used"), os.path.join(dev, "mem_info_vram_total")
                if os.path.exists(used) and os.path.exists(total):
                    g["mem_used_mb"] = round(int(self._read(used)) / 2**20)
                    g["mem_total_mb"] = round(int(self._read(total)) / 2**20)
                return g
        return None

    # ------------------------------------------------------------------ capture card's fan
    def _capture_fan(self):
        """The fan that cools the capture card. The card does not know it: it
        hangs on a motherboard header, named in fan_file as "CHIP N" (hwmon
        chip name or its start, header number), e.g. "nct6 1". None: not set up."""
        try:
            chip, n = self._read(self.fan_file).split()[:2]
            n = int(n)
        except (OSError, ValueError):
            return None
        root = os.path.join(self.sys, "class", "hwmon")
        try:
            dirs = sorted(os.listdir(root))
        except OSError:
            return None
        for d in dirs:
            d = os.path.join(root, d)
            try:
                if not self._read(os.path.join(d, "name")).startswith(chip):
                    continue
                fan = {"rpm": int(self._read(os.path.join(d, f"fan{n}_input")))}
            except (OSError, ValueError):
                continue
            try:
                fan["percent"] = round(int(self._read(os.path.join(d, f"pwm{n}"))) * 100 / 255)
            except (OSError, ValueError):
                pass  # a header without speed control
            return fan
        return None

    # ------------------------------------------------------------------ sample
    def sample(self):
        now = self.clock()
        out = {"time": time.time(), "cpus": self._ncpu}
        box = self._box_cpu()
        pid = self._find_engine()
        eng = None
        if pid:
            try:
                eng = self._engine_cpu(pid)
            except (OSError, ValueError, IndexError):
                self._pid, eng = None, None
        prev, self._prev = self._prev, (now, box, eng)
        if prev:
            dt = now - prev[0]
            db = box[1] - prev[1][1]
            if db > 0:
                out["cpu"] = round(100.0 * (box[0] - prev[1][0]) / db, 1)  # share of the whole box
            if eng and prev[2] and dt > 0:
                hz = self._ticks * dt
                # Engine use in "cores": 100 % = one CPU core busy.
                out["engine"] = {"cpu": round(100.0 * (eng[0] - prev[2][0]) / hz, 1), "rss_mb": round(eng[1] / 1024)}
                by_name = {}
                for tid, (name, ticks) in eng[2].items():
                    old = prev[2][2].get(tid)
                    if old:
                        by_name[name] = by_name.get(name, 0.0) + 100.0 * (ticks - old[1]) / hz
                out["engine"]["threads"] = [{"name": n, "cpu": round(v, 1)}
                                            for n, v in sorted(by_name.items(), key=lambda kv: -kv[1])[:6] if v >= 0.5]
        chips = self._hwmon()
        info = self._cpu_info(now, chips)
        if info:
            out["cpu_info"] = info
        fans = self._fans(chips)
        if fans:
            out["fans"] = fans
        mem = self._mem()
        if mem:
            out["memory"] = mem
        gpu = self._nvidia() or self._sysfs_gpu()
        if gpu:
            out["gpu"] = gpu
        fan = self._capture_fan()
        if fan:
            out["capture_fan"] = fan
        with self._lock:
            self.latest = out
        return out

    def get(self):
        with self._lock:
            return dict(self.latest)

    def start(self, every=1.0):
        def loop():
            while not self._stop.is_set():
                try:
                    self.sample()
                except Exception:  # noqa: BLE001 — never let a sensor kill the UI
                    pass
                self._stop.wait(every)
        threading.Thread(target=loop, name="load", daemon=True).start()

    def stop(self):
        self._stop.set()


def parse_nvidia(text, fields):
    """First GPU's line from nvidia-smi --format=csv,noheader,nounits."""
    vals = [v.strip() for v in text.strip().splitlines()[0].split(",")]
    d = dict(zip(fields, vals))
    g = {"name": d.get("name", ""), "busy": _num(d.get("utilization.gpu")), "decoder": _num(d.get("utilization.decoder")),
         "mem_used_mb": _num(d.get("memory.used")), "mem_total_mb": _num(d.get("memory.total")),
         "temp_c": _num(d.get("temperature.gpu")), "clock_mhz": _num(d.get("clocks.gr")),
         "clock_max_mhz": _num(d.get("clocks.max.gr")), "power_w": _num(d.get("power.draw")),
         "fan_percent": _num(d.get("fan.speed"))}
    reasons = next((d[f] for f in THROTTLE_FIELDS if f in d), None)
    if reasons:
        try:
            bits = int(reasons, 16)
            g["slowed"] = sorted({why for bit, why in THROTTLE_BITS.items() if bits & bit})
        except ValueError:
            pass
    return {k: v for k, v in g.items() if v is not None}
