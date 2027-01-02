# SPDX-License-Identifier: GPL-3.0-or-later
"""Kestrel's services and the box: state, restart, reboot (Set-up > System).

kestrel-ui runs as the kestrel user, so it asks systemd over D-Bus, and
polkit decides. packaging/polkit/60-kestrel.rules lets the kestrel user
start/restart only kestreld, kestrel-ui and kestrel-kodi (and the service that
mounts network shares, shares.py), and reboot the box; nothing else. Without that rule (or without polkitd) systemd answers "access
denied" and the page says how to fix it.

Restarting kestrel-ui itself and rebooting are started a second after the
answer has gone out, so the browser hears back; a failure then is kept and
shown by the next status.
"""

import os
import subprocess
import threading
import time

from . import logs

log = logs.get("system")

# Unit name -> what the page calls it. Order = order on the page.
UNITS = {
    "kestreld": "Engine (kestreld)",
    "kestrel-ui": "Web UI (kestrel-ui)",
    "kestrel-kodi": "Kodi (kestrel-kodi)",
}
SHOW = ["Id", "LoadState", "ActiveState", "SubState", "UnitFileState", "ActiveEnterTimestamp",
        "NRestarts", "MainPID"]
RULES = ["/etc/polkit-1/rules.d/60-kestrel.rules", "/usr/share/polkit-1/rules.d/60-kestrel.rules"]
DENIED = ("access denied", "interactive authentication required", "not authorized", "permission denied")
HINT = ("the box doesn't let the web UI do this: install polkitd and the rule "
        "60-kestrel.rules (scripts/install.sh or the kestrel package do both)")


def _run(args, timeout=20):
    p = subprocess.run(args, capture_output=True, text=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr


def parse_show(text):
    """`systemctl show` of several units: blocks of KEY=value split by blank lines."""
    out, cur = [], {}
    for line in text.splitlines():
        if not line.strip():
            if cur:
                out.append(cur)
                cur = {}
            continue
        k, _, v = line.partition("=")
        cur[k] = v
    if cur:
        out.append(cur)
    return out


def _since(v):
    """'@1702400000' (--timestamp=unix) -> seconds, or 0 when never."""
    v = (v or "").strip()
    if v.startswith("@") and v[1:].isdigit():
        return int(v[1:])
    return 0


def _maybe_there(path):
    """Whether the rule is there. Ubuntu 26.04 closes /etc/polkit-1/rules.d to
    everyone but polkit at each boot: then we can't tell, and say yes (an action
    that is refused still says what to install)."""
    try:
        os.stat(path)
        return True
    except PermissionError:
        return True
    except OSError:
        return False


class System:
    def __init__(self, run=_run, delay_s=1.0, rules=RULES, uptime_path="/proc/uptime"):
        self.run = run
        self.delay_s = delay_s
        self.rules = rules
        self.uptime_path = uptime_path
        self.pending = ""   # "reboot" / "restart kestrel-ui" while waiting to run
        self.error = ""     # why the last delayed action failed
        self.lock = threading.Lock()

    # ---- state -------------------------------------------------------------------
    def status(self):
        names = [u + ".service" for u in UNITS]
        services = []
        try:
            code, out, err = self.run(["systemctl", "show", "--timestamp=unix",
                                       "-p", ",".join(SHOW)] + names)
            blocks = parse_show(out) if code == 0 else []
        except (OSError, subprocess.SubprocessError) as e:
            blocks, err = [], str(e)
        by_id = {b.get("Id", ""): b for b in blocks}
        for u, label in UNITS.items():
            b = by_id.get(u + ".service", {})
            services.append({
                "unit": u,
                "label": label,
                "installed": b.get("LoadState", "not-found") == "loaded",
                "active": b.get("ActiveState", "unknown"),
                "sub": b.get("SubState", ""),
                "enabled": b.get("UnitFileState", "") in ("enabled", "enabled-runtime"),
                "since": _since(b.get("ActiveEnterTimestamp")),
                "restarts": int(b.get("NRestarts") or 0) if (b.get("NRestarts") or "0").isdigit() else 0,
                "pid": int(b.get("MainPID") or 0) if (b.get("MainPID") or "0").isdigit() else 0,
            })
        out = {
            "services": services,
            "uptime_s": self._uptime(),
            "hostname": os.uname().nodename,
            "allowed": any(_maybe_there(p) for p in self.rules),
            "pending": self.pending,
            "error": self.error,
        }
        if not blocks:
            out["error"] = out["error"] or f"systemd not reachable: {(err or '').strip()[:200]}"
        return out

    def _uptime(self):
        try:
            with open(self.uptime_path) as f:
                return int(float(f.read().split()[0]))
        except (OSError, ValueError, IndexError):
            return 0

    # ---- actions -----------------------------------------------------------------
    def _systemctl(self, *args):
        try:
            code, _, err = self.run(["systemctl", *args])
        except (OSError, subprocess.SubprocessError) as e:
            raise ValueError(f"systemctl failed: {e}")
        if code != 0:
            e = (err or "").strip()
            if any(d in e.lower() for d in DENIED):
                raise PermissionError(HINT)
            raise ValueError(e[:300] or f"systemctl {' '.join(args)} failed ({code})")

    def _later(self, what, *args):
        """Run systemctl after the answer has gone out (kestrel-ui restart, reboot)."""
        with self.lock:
            if self.pending:
                raise ValueError(f"already doing it: {self.pending}")
            self.pending, self.error = what, ""

        def go():
            time.sleep(self.delay_s)
            try:
                self._systemctl(*args)
            except (ValueError, PermissionError) as e:
                log.error("%s failed: %s", what, e)
                with self.lock:
                    self.error = f"{what} failed: {e}"
            finally:
                with self.lock:
                    self.pending = ""

        threading.Thread(target=go, daemon=True).start()

    def restart(self, unit):
        if unit not in UNITS:
            raise ValueError("unknown service")
        if unit == "kestrel-ui":
            log.info("restarting the web UI")
            self._later("restart kestrel-ui", "restart", "kestrel-ui.service")
            return {"restarting": unit, "later": True}
        log.info("restarting %s", unit)
        # --no-block: the engine can take a few seconds to stop; the page polls.
        self._systemctl("restart", "--no-block", unit + ".service")
        return {"restarting": unit}

    def restart_all(self):
        """Engine, Kodi (if it is on or switched on), then the web UI itself."""
        st = {s["unit"]: s for s in self.status()["services"]}
        units = ["kestreld"]
        k = st.get("kestrel-kodi", {})
        if k.get("installed") and (k.get("enabled") or k.get("active") in ("active", "activating")):
            units.append("kestrel-kodi")
        log.info("restarting everything: %s, kestrel-ui", ", ".join(units))
        self._systemctl("restart", "--no-block", *[u + ".service" for u in units])
        self._later("restart kestrel-ui", "restart", "kestrel-ui.service")
        return {"restarting": units + ["kestrel-ui"], "later": True}

    def reboot(self):
        log.warning("rebooting the box (asked from the web UI)")
        self._later("reboot", "reboot")
        return {"rebooting": True, "later": True}
