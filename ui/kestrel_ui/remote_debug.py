# SPDX-License-Identifier: GPL-3.0-or-later
"""How much the kestrel-debug tools (Claude on the box) may do.

Three levels: "off" (the tools refuse everything), "read" (look only: status,
logs, journal, pictures; the default) and "control" (also bypass, freeze,
step, pause, seek, live settings changes, revert and remote keys; never save,
stop or the projector).

Two files, the same rules in tools/claude/kestrel-debug/server.py:
  /etc/kestrel/remote-debug.json      written by the box's admin; when it
      exists it wins and the web UI can't change it. {"access": LEVEL}, or
      the older {"allow_control": true|false} (= control | read).
  /var/lib/kestrel/remote-debug.json  written here (web UI → Security):
      {"access": LEVEL, "until": unix seconds or 0, "boot_id": id or "",
       "set_at": unix seconds}. Control always ends: at "until", or when
      the box restarts (boot_id no longer matches). Once ended, it's "read".
"""

import json
import os
import time

LEVELS = ("off", "read", "control")
DEFAULT = "read"
DURATIONS = {"1h": 3600, "4h": 4 * 3600}  # plus "restart"
ETC_PATH = "/etc/kestrel/remote-debug.json"
BOOT_ID_PATH = "/proc/sys/kernel/random/boot_id"


def _read_json(path):
    try:
        with open(path) as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except FileNotFoundError:
        return None
    except (OSError, ValueError):
        return {}  # exists but unreadable or broken: treated as set, to the default


def _admin_level(d):
    if d.get("access") in LEVELS:
        return d["access"]
    if "allow_control" in d:
        return "control" if d.get("allow_control") is True else "read"
    return DEFAULT


class RemoteDebug:
    def __init__(self, state_dir, etc_path=ETC_PATH, boot_id_path=BOOT_ID_PATH, clock=time.time):
        self.path = os.path.join(state_dir, "remote-debug.json")
        self.etc_path = etc_path
        self.boot_id_path = boot_id_path
        self.clock = clock

    def boot_id(self):
        try:
            with open(self.boot_id_path) as f:
                return f.read().strip()
        except OSError:
            return ""

    def state(self):
        """{"access", "source": "admin"|"web"|"default", "until", "until_restart",
        "locked", "chosen"} — access is what the tools get now."""
        admin = _read_json(self.etc_path)
        if admin is not None:
            return {"access": _admin_level(admin), "source": "admin", "until": 0, "until_restart": False,
                    "locked": True, "chosen": None}
        d = _read_json(self.path) or {}
        chosen = d.get("access") if d.get("access") in LEVELS else None
        out = {"access": DEFAULT, "source": "default", "until": 0, "until_restart": False, "locked": False,
               "chosen": chosen}
        if not chosen:
            return out
        until = d.get("until") or 0
        boot = d.get("boot_id") or ""
        if (until and self.clock() >= until) or (boot and boot != self.boot_id()):
            return out  # ended
        if chosen == "control" and not until and not boot:
            return out  # control with no end is never accepted from this file
        out.update(access=chosen, source="web", until=until if until else 0, until_restart=bool(boot))
        return out

    def set(self, access, duration=""):
        """Choose a level. Control needs a duration: "1h", "4h" or "restart"."""
        if self.state()["locked"]:
            raise PermissionError(f"set by the box's admin in {self.etc_path}; change it there")
        if access not in LEVELS:
            raise ValueError("access must be off, read or control")
        rec = {"access": access, "until": 0, "boot_id": "", "set_at": round(self.clock())}
        if access == "control":
            if duration in DURATIONS:
                rec["until"] = round(self.clock() + DURATIONS[duration])
            elif duration == "restart":
                rec["boot_id"] = self.boot_id()
                if not rec["boot_id"]:
                    raise ValueError("this box can't tell when it restarts; choose 1 or 4 hours")
            else:
                raise ValueError('control needs an end: "1h", "4h" or "restart"')
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        tmp = self.path + ".tmp"
        # Group kestrel reads it: the user running Claude on the box is in that group.
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o640)
        with os.fdopen(fd, "w") as f:
            json.dump(rec, f)
        os.chmod(tmp, 0o640)
        os.replace(tmp, self.path)
        return self.state()
