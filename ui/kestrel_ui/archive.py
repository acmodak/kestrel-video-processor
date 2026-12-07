# SPDX-License-Identifier: GPL-3.0-or-later
"""Daily log files.

While kestrel-ui runs, every log line of the engine (fetched over the control
socket) and of kestrel-ui itself is appended to today's file in
<state>/logs/. After midnight the day's file is closed, compressed, and moved
to the folder set in the web UI (Set-up -> Logs), e.g. a NAS share mounted on
the box. With no folder set it is deleted: the journal keeps its own history.

If the folder cannot be written (a NAS that is off), the file waits in
<state>/logs/ and is tried again every hour, for at most PENDING_DAYS days,
then deleted. In the folder, files older than `keep_days` are removed
(0 keeps them all); only Kestrel's own kestrel-YYYY-MM-DD.log[.gz] files are
ever touched there.

Configuration (<state>/logs.json): {"folder": "", "keep_days": 0, "compress": true}
"""

import datetime
import gzip
import json
import os
import re
import shutil
import threading
import time

from . import logs
from .engine_client import EngineError

log = logs.get("logfiles")

DEFAULT = {"folder": "", "keep_days": 0, "compress": True}
NAME = re.compile(r"^kestrel-(\d{4}-\d{2}-\d{2})\.log(\.gz)?$")
DAY_LIMIT = 200 * 1024 * 1024  # bytes per day; beyond it lines are counted, not written
PENDING_DAYS = 7


def validate(cfg):
    if not isinstance(cfg, dict):
        raise ValueError("expected a JSON object")
    out = dict(DEFAULT)
    folder = cfg.get("folder", "")
    if not isinstance(folder, str) or (folder and not os.path.isabs(folder)):
        raise ValueError("the folder must be a full path, e.g. /mnt/nas/kestrel-logs (or empty)")
    out["folder"] = folder.rstrip("/") if folder != "/" else folder
    keep = cfg.get("keep_days", 0)
    if not isinstance(keep, int) or isinstance(keep, bool) or not 0 <= keep <= 3650:
        raise ValueError("keep_days must be 0 to 3650")
    out["keep_days"] = keep
    out["compress"] = bool(cfg.get("compress", True))
    return out


def line_text(src, e):
    t = e["time"]
    stamp = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(t)) + f".{int(t % 1 * 1000):03d}"
    return f"{stamp} {src:<6} {e['level']:<5} {e['module']:<9} {e['message']}\n"


class DailyLogs:
    def __init__(self, state_dir, engine=None, clock=time.time, ring=None):
        self.dir = os.path.join(state_dir, "logs")
        self.cfg_path = os.path.join(state_dir, "logs.json")
        self.engine = engine
        self.clock = clock
        self.lock = threading.Lock()
        self.ring = ring or logs.ring
        self.cursor = {"engine": 0, "ui": self.ring.seq}  # the ui ring: only lines from now on
        self.last_move = {"at": "", "file": "", "error": ""}
        self._day = None
        self._fh = None
        self._bytes = 0
        self._over = 0
        self._engine_down = False
        self._since = self._last_written()  # after a restart: never write a line twice

    # ---- configuration -------------------------------------------------------------

    def config(self):
        try:
            with open(self.cfg_path) as f:
                return validate(json.load(f))
        except (OSError, ValueError):
            return dict(DEFAULT)

    def set_config(self, cfg):
        cfg = validate(cfg)
        if cfg["folder"]:
            err = self.check_folder(cfg["folder"])
            if err:
                raise ValueError(err)
        os.makedirs(os.path.dirname(self.cfg_path) or ".", exist_ok=True)
        tmp = self.cfg_path + ".tmp"
        with open(tmp, "w") as f:
            json.dump(cfg, f, indent=1)
        os.replace(tmp, self.cfg_path)
        log.info("daily log files: %s", f"moved to {cfg['folder']}" if cfg["folder"] else "not kept (no folder)")
        return cfg

    @staticmethod
    def check_folder(folder):
        """"" if Kestrel can write there, else why not."""
        if not os.path.isdir(folder):
            return f"{folder} does not exist (or is not mounted)"
        probe = os.path.join(folder, f".kestrel-write-test-{os.getpid()}")
        try:
            with open(probe, "w") as f:
                f.write("test\n")
            os.remove(probe)
        except OSError as e:
            return f"cannot write to {folder}: {e.strerror or e} (the kestrel user needs write access)"
        return ""

    # ---- collecting ------------------------------------------------------------------

    def _today(self):
        return datetime.date.fromtimestamp(self.clock()).isoformat()

    def _path(self, day):
        return os.path.join(self.dir, f"kestrel-{day}.log")

    def _last_written(self):
        """Time of the last line in today's file, or 0."""
        try:
            with open(self._path(self._today()), "rb") as f:
                f.seek(0, os.SEEK_END)
                f.seek(max(0, f.tell() - 4096))
                tail = f.read().decode(errors="replace").splitlines()
        except OSError:
            return 0.0
        for ln in reversed(tail):
            try:
                t = datetime.datetime.strptime(ln[:23], "%Y-%m-%d %H:%M:%S.%f")
                return t.timestamp()
            except ValueError:
                continue
        return 0.0

    def _write(self, text, when):
        day = datetime.date.fromtimestamp(when).isoformat()
        if day != self._day:
            if self._fh:
                self._fh.close()
            os.makedirs(self.dir, exist_ok=True)
            self._fh = open(self._path(day), "a", encoding="utf-8")
            self._day = day
            self._bytes = os.path.getsize(self._path(day))
            self._over = 0
        if self._bytes >= DAY_LIMIT:
            self._over += 1
            return
        self._fh.write(text)
        self._bytes += len(text.encode())

    def collect(self):
        """Append new lines of both programs to today's file (call every few seconds)."""
        with self.lock:
            entries = []
            if self.engine is not None:
                try:
                    r = self.engine.call("log", after=self.cursor["engine"], max=2000)
                    if r.get("ok"):
                        last = r.get("last", 0)
                        lines = r.get("lines", [])
                        if last < self.cursor["engine"]:  # the engine restarted: its count starts again
                            r = self.engine.call("log", after=0, max=2000)
                            lines, last = r.get("lines", []), r.get("last", 0)
                            entries.append((self.clock(), "ui", {"time": self.clock(), "level": "info",
                                                                 "module": "logfiles", "message": "(engine restarted)"}))
                        elif lines and lines[0]["seq"] > self.cursor["engine"] + 1 and self.cursor["engine"]:
                            missed = lines[0]["seq"] - self.cursor["engine"] - 1
                            entries.append((lines[0]["time"], "engine", {"time": lines[0]["time"], "level": "warn",
                                            "module": "logfiles", "message": f"({missed} engine lines missed)"}))
                        entries += [(e["time"], "engine", e) for e in lines]
                        self.cursor["engine"] = last
                    self._engine_down = False
                except (EngineError, OSError, ValueError):
                    self._engine_down = True  # the room watcher logs outages
            ui, last = self.ring.recent(self.cursor["ui"], limit=logs.RING_SIZE)
            self.cursor["ui"] = last
            entries += [(e["time"], "ui", e) for e in ui]
            entries = [x for x in entries if x[0] > self._since]
            if not entries:
                return 0
            entries.sort(key=lambda x: x[0])
            try:
                for t, src, e in entries:
                    self._write(line_text(src, e), t)
                self._fh.flush()
            except OSError as e:
                log.warning("cannot write today's log file in %s: %s", self.dir, e.strerror or e)
            return len(entries)

    # ---- the daily move ------------------------------------------------------------------

    def finished_days(self):
        """Day files in the local folder from before today, oldest first."""
        today = self._today()
        try:
            names = os.listdir(self.dir)
        except OSError:
            return []
        out = []
        for n in sorted(names):
            m = NAME.match(n)
            if m and m.group(1) < today:
                out.append((m.group(1), os.path.join(self.dir, n)))
        return out

    def roll(self):
        """Move (or delete) every finished day; tidy the folder. Returns what was done."""
        done = []
        with self.lock:
            if self._fh and self._day != self._today():
                if self._over:
                    self._fh.write(f"(size limit reached: {self._over} more lines not written)\n")
                self._fh.close()
                self._fh, self._day = None, None
            cfg = self.config()
            for day, path in self.finished_days():
                done.append(self._handle(day, path, cfg))
            if cfg["folder"] and cfg["keep_days"]:
                self._tidy(cfg)
        return done

    def _handle(self, day, path, cfg):
        if not cfg["folder"]:
            os.remove(path)
            return f"{os.path.basename(path)} deleted (no folder set)"
        src = path
        if cfg["compress"] and not path.endswith(".gz"):
            src = path + ".gz"
            with open(path, "rb") as fi, gzip.open(src + ".tmp", "wb") as fo:
                shutil.copyfileobj(fi, fo)
            os.replace(src + ".tmp", src)
            os.remove(path)
        name = os.path.basename(src)
        err = self.check_folder(cfg["folder"])
        if not err:
            try:
                dest = os.path.join(cfg["folder"], name)
                shutil.copyfile(src, dest + ".part")  # copy then rename: never a half file there
                os.replace(dest + ".part", dest)
                os.remove(src)
                self.last_move = {"at": time.strftime("%Y-%m-%d %H:%M"), "file": name, "error": ""}
                log.info("%s moved to %s", name, cfg["folder"])
                return f"{name} moved"
            except OSError as e:
                err = f"{e.strerror or e}"
        self.last_move = {"at": time.strftime("%Y-%m-%d %H:%M"), "file": name, "error": err}
        age_days = (datetime.date.fromtimestamp(self.clock()) - datetime.date.fromisoformat(day)).days
        if age_days > PENDING_DAYS:
            os.remove(src)
            log.warning("%s could not be moved for %d days (%s): deleted", name, PENDING_DAYS, err)
            return f"{name} deleted after {PENDING_DAYS} days"
        log.warning("%s not moved yet (%s): trying again in an hour", name, err)
        return f"{name} waiting"

    def _tidy(self, cfg):
        cutoff = (datetime.date.fromtimestamp(self.clock()) - datetime.timedelta(days=cfg["keep_days"])).isoformat()
        try:
            names = os.listdir(cfg["folder"])
        except OSError:
            return
        for n in names:
            m = NAME.match(n)
            if m and m.group(1) < cutoff:
                try:
                    os.remove(os.path.join(cfg["folder"], n))
                    log.info("%s removed from %s (older than %d days)", n, cfg["folder"], cfg["keep_days"])
                except OSError as e:
                    log.warning("cannot remove %s: %s", n, e.strerror or e)

    def info(self):
        today = self._path(self._today())
        try:
            size = os.path.getsize(today)
        except OSError:
            size = 0
        return {"config": self.config(), "today_bytes": size, "waiting": [os.path.basename(p) for _, p in
                                                                         self.finished_days()],
                "last_move": dict(self.last_move), "dir": self.dir}

    def run(self, collect_every_s=2.0, roll_every_s=3600):
        """Forever, on a thread: collect lines; roll at the day change and hourly."""
        self.roll()  # days left over from before a restart or power-off
        day, next_roll = self._today(), self.clock() + roll_every_s
        while True:
            try:
                self.collect()
                if self._today() != day or self.clock() >= next_roll:
                    day, next_roll = self._today(), self.clock() + roll_every_s
                    self.collect()  # the last lines of the day go into its file
                    self.roll()
            except Exception:  # never let the log keeper die
                log.exception("daily log files")
            time.sleep(collect_every_s)
