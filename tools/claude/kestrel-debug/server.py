#!/usr/bin/env python3
"""kestrel-debug: an MCP server (stdio) that lets Claude look at a running
Kestrel box: engine status and counters, logs, the journal, driver and
hardware checks, the full kestrel-diag report, the picture itself.

Python standard library only (nothing to install on the box). It runs as the
user who started Claude Code there, who needs to be in group `kestrel` (the
engine socket) and `systemd-journal` (the journal).

Access, chosen in the web UI (Security → Remote debugging) or by the admin:
  off      every tool refuses
  read     look only (the default)
  control  also the commands that change the picture or playback (bypass,
           freeze, step, pause, seek, set_settings, revert, key); each one is
           written to the engine's log (module "remote") so the web UI lists it
/etc/kestrel/remote-debug.json ({"access": LEVEL}, or the older
{"allow_control": true}) wins when it exists; otherwise the web UI's
/var/lib/kestrel/remote-debug.json, whose control ends at a time or at the
next restart (then: read). Same rules as ui/kestrel_ui/remote_debug.py.
Saving settings, stopping the engine and talking to the projector are never
offered. Passwords are blanked in everything returned.
"""

import base64
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib

VERSION = "0.2.0"
SOCK = os.environ.get("KESTREL_SOCKET", "/run/kestrel/kestreld.sock")
POLICY = os.environ.get("KESTREL_DEBUG_POLICY", "/etc/kestrel/remote-debug.json")
UI_POLICY = os.environ.get("KESTREL_DEBUG_UI_POLICY", "/var/lib/kestrel/remote-debug.json")
BOOT_ID = "/proc/sys/kernel/random/boot_id"
LEVELS = ("off", "read", "control")
RUN_DIR = os.path.dirname(SOCK)
TEXT_LIMIT = 100_000  # characters per tool answer; more goes to a file

READ_CMDS = {"status", "timings", "log", "get_settings", "get_saved", "schema", "trace", "tap"}
CONTROL_CMDS = {"bypass", "freeze", "step", "pause", "seek", "set_settings", "revert", "key"}


def log(msg):
    print(f"kestrel-debug: {msg}", file=sys.stderr, flush=True)


# ---------------------------------------------------------------- helpers

def _paths(patch, prefix=""):
    """Setting paths in a settings patch (values left out)."""
    out = []
    for k, v in patch.items() if isinstance(patch, dict) else []:
        out += _paths(v, f"{prefix}{k}.") if isinstance(v, dict) else [f"{prefix}{k}"]
    return out

SECRET = re.compile(r"password|passwd|secret|token|credential|api_?key", re.I)
URL_CRED = re.compile(r"(\w+://)[^/@\s]+@")


def redact(v, key=""):
    """Blank secrets in decoded JSON; strip credentials from URLs."""
    if isinstance(v, dict):
        return {k: redact(x, k) for k, x in v.items()}
    if isinstance(v, list):
        return [redact(x, key) for x in v]
    if isinstance(v, str):
        if v and SECRET.search(key):
            return "(set, removed)"
        return URL_CRED.sub(r"\1(removed)@", v)
    return v


def redact_text(text):
    text = URL_CRED.sub(r"\1(removed)@", text)
    return re.sub(r'(?i)("?[\w.]*(password|passwd|secret|token)[\w.]*"?\s*[:=]\s*)("[^"]*"|\S+)',
                  r'\1"(removed)"', text)


def _policy_file(path):
    try:
        with open(path) as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except FileNotFoundError:
        return None
    except (OSError, ValueError):
        return {}


def access():
    """(level, where it comes from) — see the top of this file."""
    d = _policy_file(POLICY)
    if d is not None:
        if d.get("access") in LEVELS:
            return d["access"], POLICY
        return ("control" if d.get("allow_control") is True else "read"), POLICY
    d = _policy_file(UI_POLICY) or {}
    lvl = d.get("access")
    if lvl not in LEVELS:
        return "read", "default"
    until, boot = d.get("until") or 0, d.get("boot_id") or ""
    if until and time.time() >= until:
        return "read", "web UI (control ended)"
    if boot and boot != read_text(BOOT_ID).strip():
        return "read", "web UI (control ended at restart)"
    if lvl == "control" and not until and not boot:
        return "read", "web UI (control without an end is ignored)"
    if lvl == "control":
        left = f"until {time.strftime('%H:%M', time.localtime(until))}" if until else "until the box restarts"
        return lvl, f"web UI, {left}"
    return lvl, "web UI"


def box_user():
    try:
        import pwd
        return pwd.getpwuid(os.getuid()).pw_name
    except (ImportError, KeyError):
        return str(os.getuid())


def allow_control():
    return access()[0] == "control"


HOW_TO = "web UI → Security → Remote debugging"


def run(argv, timeout=20):
    """Output of a fixed command (never through a shell); errors as text."""
    if not shutil.which(argv[0]):
        return f"$ {' '.join(argv)}\n(not installed)\n"
    try:
        p = subprocess.run(argv, capture_output=True, text=True, timeout=timeout, errors="replace")
        out = p.stdout + (p.stderr if p.stderr.strip() else "")
        tail = "" if p.returncode == 0 else f"(exit {p.returncode})\n"
        return f"$ {' '.join(argv)}\n{out}{tail}"
    except subprocess.TimeoutExpired:
        return f"$ {' '.join(argv)}\n(timed out after {timeout} s)\n"


def read_text(path, limit=200_000):
    try:
        with open(path, errors="replace") as f:
            return f.read(limit)
    except OSError as e:
        return f"({e.strerror})"


def clip(text):
    """Keep an answer within TEXT_LIMIT; the whole text goes to a file."""
    if len(text) <= TEXT_LIMIT:
        return text
    fd, path = tempfile.mkstemp(prefix="kestrel-debug-", suffix=".txt")
    with os.fdopen(fd, "w") as f:
        f.write(text)
    return (text[:TEXT_LIMIT] + f"\n\n[cut at {TEXT_LIMIT} characters; the whole text is in {path}: "
            "read further parts with kestrel_read_file]")


class Engine:
    """One connection to kestreld's control socket (newline-delimited JSON)."""

    def __init__(self, timeout=10):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.settimeout(timeout)
        try:
            self.s.connect(SOCK)
        except PermissionError:
            raise RuntimeError(f"no permission for {SOCK}: add this user to group kestrel "
                               "(sudo usermod -aG kestrel $USER), then restart Claude Code")
        except (FileNotFoundError, ConnectionRefusedError):
            raise RuntimeError(f"engine not running (no socket at {SOCK}); check kestrel_system services")
        self.f = self.s.makefile("rw")

    def ask(self, **req):
        self.f.write(json.dumps(req) + "\n")
        self.f.flush()
        line = self.f.readline()
        if not line:
            raise RuntimeError("engine closed the connection")
        return json.loads(line)

    def close(self):
        self.s.close()


def engine_pid():
    out = subprocess.run(["systemctl", "show", "kestreld", "-p", "MainPID", "--value"],
                         capture_output=True, text=True).stdout.strip() if shutil.which("systemctl") else ""
    if out.isdigit() and out != "0":
        return out
    # The engine renames its main thread (kestrel-present), so look at what each
    # process runs, not at its name or command line.
    for pid in sorted((d for d in os.listdir("/proc") if d.isdigit()), key=int):
        try:
            if os.path.basename(os.readlink(f"/proc/{pid}/exe")) == "kestreld":
                return pid
        except OSError:
            continue
    return None


# ---------------------------------------------------------------- PNG / PFM

def png(width, height, rgb: bytes) -> bytes:
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    stride = width * 3
    raw = b"".join(b"\0" + rgb[y * stride:(y + 1) * stride] for y in range(height))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def pfm_to_rgb(path, max_width, flow=False, crop=None):
    """A tapped PFM (float RGB, bottom row first) as 8-bit RGB.
    crop = (x, y, w, h) in source pixels shows that part 1:1; otherwise the
    whole frame is shrunk to max_width by averaging blocks (never by skipping
    pixels: that aliases fine detail into stripes that are not there).
    Picture stages hold PQ code values 0..1, shown as they are (a PQ image
    looks flat but shows clipping and detail). The flow stage holds motion
    x / y in pixels and inconsistency: shown as 128 + 4 levels per pixel."""
    with open(path, "rb") as f:
        if f.readline().strip() != b"PF":
            raise ValueError("not a colour PFM")
        w, h = map(int, f.readline().split())
        scale = float(f.readline())
        data = f.read()
    endian = "<" if scale < 0 else ">"
    if crop:
        cx, cy, cw, ch = (int(v) for v in crop)
        cx, cy = max(0, min(cx, w - 1)), max(0, min(cy, h - 1))
        cw, ch = max(1, min(cw, w - cx, 1920)), max(1, min(ch, h - cy, 1080))
        step = 1
    else:
        cx, cy, cw, ch = 0, 0, w, h
        step = max(1, -(-w // max_width))
    ow, oh = cw // step, ch // step

    def to8(v, c):
        v = 128 + v * 4 if flow and c < 2 else v * 255
        return 0 if v != v else max(0, min(255, int(v + 0.5)))

    try:
        import numpy as np  # fast path when the box has it
        a = np.frombuffer(data, dtype=endian + "f4", count=w * h * 3).reshape(h, w, 3)[::-1]
        a = a[cy:cy + oh * step, cx:cx + ow * step].reshape(oh, step, ow, step, 3).mean(axis=(1, 3))
        a = np.nan_to_num(a)
        if flow:
            a[..., :2] = 128 + a[..., :2] * 4
            a[..., 2] *= 255
        else:
            a = a * 255
        return ow, oh, np.clip(a + 0.5, 0, 255).astype(np.uint8).tobytes(), (w, h)
    except ImportError:
        pass
    out = bytearray(ow * oh * 3)
    row_floats = w * 3
    i = 0
    for oy in range(oh):
        acc = [0.0] * (ow * 3)
        for k in range(step):
            y = h - 1 - (cy + oy * step + k)  # bottom row first in the file
            row = struct.unpack_from(f"{endian}{row_floats}f", data, y * row_floats * 4)
            base = cx * 3
            for ox in range(ow):
                j = base + ox * step * 3
                for c in range(3):
                    acc[ox * 3 + c] += sum(row[j + c:j + step * 3:3])
        n = step * step
        for ox in range(ow):
            for c in range(3):
                out[i] = to8(acc[ox * 3 + c] / n, c)
                i += 1
    return ow, oh, bytes(out), (w, h)


# ---------------------------------------------------------------- tools

def tool_overview(_):
    """Services, the engine's state and its recent problems, in one call."""
    parts = []
    if shutil.which("systemctl"):
        for u in ("kestreld", "kestrel-ui"):
            st = subprocess.run(["systemctl", "show", u, "-p", "ActiveState", "-p", "SubState", "-p", "NRestarts",
                                 "-p", "ExecMainStartTimestamp", "-p", "Result"], capture_output=True, text=True).stdout
            parts.append(f"{u}: " + (" ".join(st.split()) or "(no systemd)"))
    try:
        e = Engine()
        st = e.ask(cmd="status").get("status", {})
        lg = e.ask(cmd="log", after=0)
        e.close()
        st.pop("histogram", None)
        parts.append("engine status:\n" + json.dumps(redact(st), indent=1))
        bad = [l for l in lg.get("lines", []) if l.get("level") in ("warn", "error")]
        parts.append(f"engine log level {lg.get('level')}; last {min(len(bad), 30)} of {len(bad)} warnings/errors "
                     f"in the last {len(lg.get('lines', []))} lines:")
        parts += [f"{l['time']} {l['level']} {l['module']}: {l['message']}" for l in bad[-30:]]
    except (RuntimeError, OSError, ValueError) as ex:
        parts.append(f"engine: {ex}")
    lvl, src = access()
    parts.append(f"remote debugging access: {lvl} ({src})" +
                 ("" if lvl == "control" else f"; control commands need control ({HOW_TO})"))
    return clip("\n".join(parts))


def tool_counters(a):
    """Engine counters twice, N seconds apart: what changed, per second."""
    secs = max(1, min(int(a.get("seconds", 10)), 120))
    e = Engine(timeout=secs + 10)
    s0 = e.ask(cmd="status").get("status", {})
    t0 = time.monotonic()
    time.sleep(secs)
    s1 = e.ask(cmd="status").get("status", {})
    dt = time.monotonic() - t0
    e.close()
    c0, c1 = s0.get("counters", {}), s1.get("counters", {})
    lines = [f"over {dt:.1f} s (source {s1.get('source', {}).get('description')}, "
             f"output {s1.get('output', {}).get('sink')} @ {s1.get('output', {}).get('refresh')} Hz):"]
    for k, v in c1.items():
        d = v - c0.get(k, 0)
        lines.append(f"  {k:<15} +{d:<8} ({d / dt:.2f}/s)  total {v}")
    lines.append("timings_ms: " + json.dumps(s1.get("timings_ms", {})))
    lines.append("clock: " + json.dumps(s1.get("clock", {})))
    return "\n".join(lines)


def tool_engine(a):
    """A control-socket command, e.g. {"cmd":"log","after":0}."""
    cmd = str(a.get("cmd", ""))
    args = a.get("args") or {}
    if not isinstance(args, dict):
        raise ValueError("args must be an object")
    if cmd in CONTROL_CMDS and not allow_control():
        raise PermissionError(f"'{cmd}' changes the picture or playback; access on this box is "
                              f"'{access()[0]}'. The owner can allow it for a while: {HOW_TO}")
    if cmd not in READ_CMDS | CONTROL_CMDS:
        raise PermissionError(f"'{cmd}' is not offered. Read: {sorted(READ_CMDS)}; control: {sorted(CONTROL_CMDS)}")
    # Trace and tap files go to the engine's runtime folder (group kestrel can read it).
    if cmd in ("trace", "tap") and args.get("path"):
        p = os.path.realpath(str(args["path"]))
        if not (p.startswith(RUN_DIR + "/") or p.startswith("/tmp/")):
            raise PermissionError(f"trace/tap paths must be under {RUN_DIR}/ or /tmp/")
    if cmd == "trace":
        args.setdefault("max_mb", 64)
    if cmd in CONTROL_CMDS:
        # Logged by the engine (module "remote"), listed in the web UI. Setting
        # names only for set_settings: values can be passwords.
        what = ", ".join(_paths(args.get("patch") or {})) if cmd == "set_settings" else \
            json.dumps(redact(args), separators=(",", ":"))
        args["via"] = f"kestrel-debug ({box_user()}): {cmd} {what}"[:300]
    e = Engine()
    r = e.ask(**args, cmd=cmd)
    e.close()
    if isinstance(r.get("status"), dict):
        r["status"].pop("histogram", None)
    return clip(json.dumps(redact(r), indent=1))


SINCE_OK = re.compile(r"^[\w :.\-+]{1,40}$")


def tool_journal(a):
    """journalctl for the Kestrel services, or the kernel."""
    lines = max(1, min(int(a.get("lines", 200)), 5000))
    argv = ["journalctl", "--no-pager", "-o", "short-precise", "-n", str(lines)]
    if a.get("kernel"):
        argv += ["-k"]
    else:
        units = a.get("units") or ["kestreld", "kestrel-ui"]
        for u in units:
            if not re.fullmatch(r"[\w@.\-]{1,64}", u):
                raise ValueError(f"bad unit name {u!r}")
            argv += ["-u", u]
    since = a.get("since", "")
    if since:
        if not SINCE_OK.match(since):
            raise ValueError("since: e.g. '1 hour ago', 'today', '2026-12-08 17:00'")
        argv += ["--since", since]
    else:
        argv += ["-b"]
    prio = a.get("priority", "")
    if prio:
        if prio not in ("err", "warning", "notice", "info", "debug"):
            raise ValueError("priority: err, warning, notice, info or debug")
        argv += ["-p", prio]
    grep = a.get("grep", "")
    if grep:
        if len(grep) > 200:
            raise ValueError("grep too long")
        argv += ["--grep", grep]
    out = run(argv, timeout=30)
    if "No journal files were opened" in out or "insufficient permissions" in out.lower():
        out += "\n(this user cannot read the system journal: sudo usermod -aG systemd-journal $USER, then restart Claude Code)"
    return clip(redact_text(out))


def _displays():
    out = []
    for c in sorted(os.listdir("/sys/class/drm")) if os.path.isdir("/sys/class/drm") else []:
        d = f"/sys/class/drm/{c}"
        if os.path.exists(f"{d}/status"):
            modes = read_text(f"{d}/modes").split()[:6]
            out.append(f"{c}: {read_text(f'{d}/status').strip()} {read_text(f'{d}/enabled').strip()} {' '.join(modes)}")
    return out or ["no DRM connectors"]


def _video_devices():
    return sorted(f"/dev/{x}" for x in os.listdir("/dev") if re.fullmatch(r"video\d+", x))


def _threads():
    pid = engine_pid()
    if not pid:
        return ["kestreld is not running"]
    return [run(["ps", "-L", "-o", "tid,cls,rtprio,ni,psr,pcpu,stat,comm", "-p", pid]),
            "--- limits\n" + read_text(f"/proc/{pid}/limits")]


def _checks():
    return {
        "box": lambda: [run(["uname", "-a"]), "--- /etc/os-release\n" + read_text("/etc/os-release"),
                        "--- /proc/cmdline\n" + read_text("/proc/cmdline"), run(["uptime"]), run(["free", "-h"]),
                        run(["df", "-h", "/", "/var/lib/kestrel", "/tmp"]), run(["mokutil", "--sb-state"]),
                        "--- governor: " + read_text("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"),
                        run(["lscpu"])],
        "services": lambda: [run(["systemctl", "status", "--no-pager", "-l", "kestreld", "kestrel-ui"]),
                             run(["systemctl", "show", "kestreld", "-p", "LimitRTPRIO", "-p", "Nice", "-p", "NRestarts",
                                  "-p", "ExecStart", "-p", "User"]), run(["id", "kestrel"]),
                             run(["ls", "-l", "/dev/cpu_dma_latency"]), run(["ss", "-ltn"])],
        "threads": _threads,
        "gpu": lambda: [run(["lspci", "-nnk", "-d", "::0300"]), run(["nvidia-smi"]),
                        run(["nvidia-smi", "--query-gpu=name,driver_version,vbios_version,pcie.link.gen.current,"
                             "pcie.link.width.current,clocks.gr,clocks.max.graphics,power.draw,power.limit,"
                             "temperature.gpu,utilization.gpu,memory.used,memory.total", "--format=csv"]),
                        "--- nvidia module licence (Dual MIT/GPL = open modules, NVIDIA = closed)\n"
                        + run(["modinfo", "-F", "license", "nvidia"]),
                        "--- nvidia_drm modeset: " + read_text("/sys/module/nvidia_drm/parameters/modeset"),
                        read_text("/proc/driver/nvidia/version")],
        "vulkan": lambda: [run(["vulkaninfo", "--summary"])],
        "modules": lambda: [run(["lsmod"]), run(["dkms", "status"])],
        "displays": _displays,
        "capture": lambda: [run(["ls", "-l", "/dev/blackmagic"]), run(["lspci", "-nn", "-d", "bdbd:"]),
                            run(["BlackmagicFirmwareUpdater", "status"]), run(["v4l2-ctl", "--list-devices"])]
                           + [run(["v4l2-ctl", "-d", d, "--list-formats-ext", "--query-dv-timings", "--get-fmt-video"])
                              for d in _video_devices()],
        "audio": lambda: [run(["aplay", "-l"])],
        "packages": lambda: [run(["dpkg-query", "-W", "-f", "${Status;3} ${Package} ${Version}\n", "kestrel*",
                                  "nvidia-driver-*", "desktopvideo*", "tensorrt*", "libnvinfer*", "nodejs",
                                  "libplacebo*", "ffmpeg", "mesa-vulkan-drivers"])],
        "processes": lambda: [run(["ps", "-eo", "pid,user,etime,pcpu,rss,comm", "--sort=-pcpu"])],
    }


def tool_system(a):
    """Fixed checks of the box (names only, never a free command)."""
    checks = _checks()
    which = a.get("check", "")
    if which not in checks:
        raise ValueError(f"check must be one of {sorted(checks)}")
    return clip(redact_text("\n".join(checks[which]())))


def tool_report(a):
    """Run kestrel-diag and return its report."""
    exe = shutil.which("kestrel-diag") or os.path.join(os.path.dirname(__file__), "../../../scripts/kestrel-diag")
    if not os.path.exists(exe):
        raise RuntimeError("kestrel-diag not found")
    sample = max(0, min(int(a.get("sample_seconds", 10)), 120))
    out = tempfile.mkdtemp(prefix="kestrel-diag-")
    args = [exe, "-o", out, "--socket", SOCK, "--sample", str(sample),
            "--journal", str(max(10, min(int(a.get("journal_lines", 300)), 5000)))]
    # Full picture needs root: use sudo only if it is allowed without a password
    # (a sudoers rule for kestrel-diag, see docs/debugging.md).
    if os.geteuid() != 0 and shutil.which("sudo") and \
            subprocess.run(["sudo", "-n", "-l", exe], capture_output=True).returncode == 0:
        args = ["sudo", "-n"] + args
    p = subprocess.run(args, capture_output=True, text=True, timeout=sample + 180)
    files = [f for f in os.listdir(out) if f.endswith(".txt")]
    if not files:
        raise RuntimeError("kestrel-diag wrote no report:\n" + p.stderr[-3000:])
    path = os.path.join(out, files[0])
    return clip(f"(report saved at {path})\n" + read_text(path, 10_000_000))


READ_ROOTS = ("/etc/kestrel/", "/var/lib/kestrel/", "/run/kestrel/", "/tmp/kestrel-", "/proc/", "/sys/class/drm/",
              "/sys/module/", "/var/log/", "/etc/default/grub", "/etc/modprobe.d/", "/etc/X11/", "/usr/share/kestrel/", "/usr/local/share/kestrel/")


def tool_read_file(a):
    """A text file from Kestrel's folders or the system's log / driver places."""
    path = os.path.realpath(str(a.get("path", "")))
    if not path.startswith(READ_ROOTS) or os.path.basename(path) == "auth.json" or "/environ" in path:
        raise PermissionError(f"only files under {', '.join(READ_ROOTS)} (never auth.json)")
    offset = max(0, int(a.get("offset", 0)))
    try:
        with open(path, "rb") as f:
            f.seek(offset)
            data = f.read(TEXT_LIMIT)
            more = f.read(1)
    except OSError as e:
        raise RuntimeError(f"{path}: {e.strerror}")
    text = data.decode("utf-8", "replace")
    if path.endswith(".json"):
        try:
            text = json.dumps(redact(json.loads(text)), indent=1)
        except ValueError:
            text = redact_text(text)
    else:
        text = redact_text(text)
    if more:
        text += f"\n[more: call again with offset {offset + len(data)}]"
    return text


def tool_picture(a):
    """The engine's own preview of the output picture, as an image."""
    width = max(64, min(int(a.get("width", 960)), 1280))
    e = Engine()
    pv = {}
    for _ in range(40):  # the preview is made only while asked for, within ~200 ms
        sc = e.ask(cmd="scopes", preview_width=width, preview_every_ms=0)
        pv = sc.get("preview") or {}
        if pv.get("source_width") == width and pv.get("rgb_b64"):
            break
        time.sleep(0.1)
    st = e.ask(cmd="status").get("status", {})
    e.close()
    if not pv.get("rgb_b64"):
        raise RuntimeError("no picture: nothing is playing (or the engine makes no preview for this source)")
    img = png(pv["width"], pv["height"], base64.b64decode(pv["rgb_b64"]))
    src = st.get("source", {})
    return [{"type": "image", "data": base64.b64encode(img).decode(), "mimeType": "image/png"},
            {"type": "text", "text": f"{pv['width']}x{pv['height']} preview (tone-mapped for the display, sRGB) of "
                                      f"{src.get('description')} {src.get('width')}x{src.get('height')}, "
                                      f"hdr={src.get('hdr')}; tone {json.dumps(st.get('tone', {}))}"}]


def tool_tap(a):
    """One stage of the pipeline saved by the engine, shown as an image."""
    stage = a.get("stage", "final")
    if stage not in ("working", "flow", "synth", "final"):
        raise ValueError("stage: working, flow, synth or final")
    width = max(64, min(int(a.get("width", 1280)), 1920))
    path = os.path.join(RUN_DIR, f"kestrel-debug-{stage}.pfm")
    before = os.stat(path).st_mtime if os.path.exists(path) else 0
    e = Engine()
    r = e.ask(cmd="tap", stage=stage, path=path)
    e.close()
    if not r.get("ok"):
        raise RuntimeError(r.get("error", "tap refused"))
    for _ in range(100):  # written at the next frame that reaches that stage
        time.sleep(0.1)
        if os.path.exists(path) and os.stat(path).st_mtime != before:
            size = os.path.getsize(path)
            time.sleep(0.2)
            if os.path.getsize(path) == size:
                break
    else:
        raise RuntimeError("the engine did not write the tap within 10 s (paused? that stage not running?)")
    crop = a.get("crop")
    if crop is not None and (not isinstance(crop, list) or len(crop) != 4):
        raise ValueError("crop: [x, y, width, height] in source pixels")
    ow, oh, rgb, (w, h) = pfm_to_rgb(path, width, flow=(stage == "flow"), crop=crop)
    note = ("motion: red = x, green = y (128 = still, 4 levels per pixel), blue = inconsistency" if stage == "flow"
            else "PQ code values shown directly (looks flat: that is the signal, not the display picture)")
    return [{"type": "image", "data": base64.b64encode(png(ow, oh, rgb)).decode(), "mimeType": "image/png"},
            {"type": "text", "text": f"stage {stage}, {w}x{h}, "
                                      + (f"crop {crop} at 1:1" if crop else f"averaged down to {ow}x{oh}")
                                      + f"; {note}. Full file: {path}"}]


TOOLS = [
    ("kestrel_overview", tool_overview, True,
     "Start here. Kestrel services, the engine's live status (source, output, GPU, counters, timings, tone, clock) "
     "and its recent warnings/errors.", {}),
    ("kestrel_counters", tool_counters, True,
     "Watch the engine for N seconds (1-120): presented, ingested, synthesized, dropped, late_refreshes, flow_late, "
     "flow_failed, cuts_ignored, render_errors, scene_cuts as deltas and per second, plus timings incl. GPU per refresh vs budget.",
     {"seconds": {"type": "integer", "minimum": 1, "maximum": 120, "default": 10}}),
    ("kestrel_engine", tool_engine, False,
     "Send one command to kestreld's control socket. Read: status, timings, log (args {after: seq}), get_settings, "
     "get_saved, schema, trace (args {path: '/run/kestrel/x.jsonl', max_mb}; empty path stops), tap (prefer "
     "kestrel_tap). Control, only if the box allows it: bypass {tonemap|interp|warp|lut|ai_limit: bool}, freeze {on}, step {n}, "
     "pause, seek, set_settings {patch: {...}} (not saved), revert, key {name}. See docs/debugging.md.",
     {"cmd": {"type": "string"}, "args": {"type": "object", "default": {}}}),
    ("kestrel_journal", tool_journal, True,
     "systemd journal: the Kestrel services by default, other units, or the kernel log (driver messages: NVRM Xid, "
     "module signatures, blackmagic, v4l2). Default: this boot.",
     {"units": {"type": "array", "items": {"type": "string"}}, "kernel": {"type": "boolean", "default": False},
      "since": {"type": "string", "description": "e.g. '1 hour ago', 'today'"},
      "priority": {"type": "string", "enum": ["err", "warning", "notice", "info", "debug"]},
      "grep": {"type": "string"}, "lines": {"type": "integer", "default": 200, "maximum": 5000}}),
    ("kestrel_system", tool_system, True,
     "A fixed check of the box: box (OS, kernel, cmdline, Secure Boot, memory, disks), services, threads (engine "
     "threads with scheduling class/priority and limits), gpu (nvidia-smi, module kind, modeset), vulkan, modules "
     "(lsmod, dkms), displays (DRM connectors and modes), capture (DeckLink, V4L2 formats and timings), audio, "
     "packages, processes.",
     {"check": {"type": "string", "enum": ["box", "services", "threads", "gpu", "vulkan", "modules", "displays",
                                           "capture", "audio", "packages", "processes"]}}),
    ("kestrel_report", tool_report, True,
     "Run kestrel-diag: the whole box in one report with a FAIL/WARN/OK summary at the top. Takes sample_seconds + "
     "~15 s. Needs a sudoers rule for the full picture (else some parts are missing).",
     {"sample_seconds": {"type": "integer", "default": 10, "maximum": 120},
      "journal_lines": {"type": "integer", "default": 300}}),
    ("kestrel_read_file", tool_read_file, True,
     "Read a text file under /etc/kestrel, /var/lib/kestrel, /run/kestrel, /proc, /sys/class/drm, /sys/module, "
     "/var/log, /etc/modprobe.d, /etc/X11, /usr/share/kestrel, /tmp/kestrel-* (e.g. a trace, a saved report, "
     "/var/log/Xorg.0.log). Passwords blanked; auth.json never. Use offset for long files.",
     {"path": {"type": "string"}, "offset": {"type": "integer", "default": 0}}),
    ("kestrel_picture", tool_picture, True,
     "See the output picture: the engine's own preview, tone-mapped for the display, as a PNG up to 1280 wide.",
     {"width": {"type": "integer", "default": 960, "minimum": 64, "maximum": 1280}}),
    ("kestrel_tap", tool_tap, True,
     "Save one pipeline stage at the next frame and show it: working (after decode, PQ), synth (a made frame), "
     "flow (motion field), final (what goes to the display, before the output encoding).",
     {"stage": {"type": "string", "enum": ["working", "flow", "synth", "final"], "default": "final"},
      "width": {"type": "integer", "default": 1280, "maximum": 1920},
      "crop": {"type": "array", "items": {"type": "integer"}, "minItems": 4, "maxItems": 4,
               "description": "[x, y, width, height] in source pixels, shown 1:1 (up to 1920x1080): for detail, "
                              "banding, sharpness, interpolation artefacts"}}),
]


def tool_list():
    out = []
    for name, _, ro, desc, props in TOOLS:
        out.append({"name": name, "description": desc,
                    "inputSchema": {"type": "object", "properties": props,
                                    **({"required": ["cmd"]} if name == "kestrel_engine" else {}),
                                    **({"required": ["check"]} if name == "kestrel_system" else {}),
                                    **({"required": ["path"]} if name == "kestrel_read_file" else {})},
                    "annotations": {"readOnlyHint": ro, "openWorldHint": False}})
    return out


def call(name, args):
    for n, fn, *_ in TOOLS:
        if n == name:
            if access()[0] == "off":
                return {"content": [{"type": "text", "text": f"Remote debugging is off on this box. The owner can "
                                     f"turn it on: {HOW_TO}."}], "isError": True}
            try:
                r = fn(args or {})
                content = r if isinstance(r, list) else [{"type": "text", "text": r}]
                return {"content": content, "isError": False}
            except Exception as ex:  # every failure goes back to Claude as text
                log(f"{name}: {type(ex).__name__}: {ex}")
                return {"content": [{"type": "text", "text": f"{type(ex).__name__}: {ex}"}], "isError": True}
    return {"content": [{"type": "text", "text": f"unknown tool {name}"}], "isError": True}


def main():
    log(f"{VERSION} started; socket {SOCK}; access {'%s (%s)' % access()}")
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
        except ValueError:
            continue
        mid, method = msg.get("id"), msg.get("method", "")
        if mid is None:
            continue  # notifications (initialized, cancelled) need no answer
        if method == "initialize":
            res = {"protocolVersion": msg.get("params", {}).get("protocolVersion", "2025-06-18"),
                   "capabilities": {"tools": {}},
                   "serverInfo": {"name": "kestrel-debug", "version": VERSION},
                   "instructions": "Tools to inspect a Kestrel video processor box. Start with kestrel_overview; "
                                   "kestrel_report gives the whole box with a FAIL/WARN summary."}
            reply = {"jsonrpc": "2.0", "id": mid, "result": res}
        elif method == "tools/list":
            reply = {"jsonrpc": "2.0", "id": mid, "result": {"tools": tool_list()}}
        elif method == "tools/call":
            p = msg.get("params", {})
            reply = {"jsonrpc": "2.0", "id": mid, "result": call(p.get("name"), p.get("arguments"))}
        elif method == "ping":
            reply = {"jsonrpc": "2.0", "id": mid, "result": {}}
        else:
            reply = {"jsonrpc": "2.0", "id": mid, "error": {"code": -32601, "message": f"no method {method}"}}
        sys.stdout.write(json.dumps(reply) + "\n")
        sys.stdout.flush()


if __name__ == "__main__":
    main()
