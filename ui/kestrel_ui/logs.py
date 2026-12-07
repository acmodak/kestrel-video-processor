# SPDX-License-Identifier: GPL-3.0-or-later
"""Logging for kestrel-ui, in the same form as kestreld's.

One line per message on stderr. Under systemd (stderr connected to the
journal, JOURNAL_STREAM) each line starts with the journal's priority marker
so `journalctl -u kestrel-ui -p warning` shows only problems; elsewhere it
starts with the local time. The last lines are kept in memory for the web UI's
Logs page (GET /api/logs).

Loggers are children of "kestrel": log = logging.getLogger("kestrel.room").
The part after the dot is the module shown in the line.
"""

import collections
import logging
import os
import sys
import threading
import time

RING_SIZE = 2000
LEVELS = {"debug": logging.DEBUG, "info": logging.INFO, "warn": logging.WARNING, "error": logging.ERROR}
_NAMES = {logging.DEBUG: "debug", logging.INFO: "info", logging.WARNING: "warn", logging.ERROR: "error",
          logging.CRITICAL: "error"}
_PRIO = {"debug": 7, "info": 6, "warn": 4, "error": 3}


def level_name(levelno):
    for n in (logging.CRITICAL, logging.ERROR, logging.WARNING, logging.INFO):
        if levelno >= n:
            return _NAMES[n]
    return "debug"


def journal_attached(stream=None):
    """Whether `stream` (stderr) is the journal stream systemd connected."""
    js = os.environ.get("JOURNAL_STREAM", "")
    try:
        dev, ino = (int(x) for x in js.split(":"))
        st = os.fstat((stream or sys.stderr).fileno())
    except (ValueError, OSError, AttributeError):
        return False
    return st.st_dev == dev and st.st_ino == ino


def format_line(level, module, message, when, journal):
    if journal:
        head = f"<{_PRIO[level]}>"
    else:
        head = time.strftime("%H:%M:%S", time.localtime(when)) + f".{int((when % 1) * 1000):03d} "
    return f"{head}{level:<5} {module:<9} {message}"


def _message(record):
    msg = record.getMessage()
    if record.exc_info:
        # The traceback, folded onto the line (one message, one line).
        msg += " | " + logging.Formatter().formatException(record.exc_info).replace("\n", " | ")
    return " ".join(msg.splitlines())


class Ring(logging.Handler):
    """The last lines, numbered, for the web UI."""

    def __init__(self, size=RING_SIZE):
        super().__init__()
        self.lines = collections.deque(maxlen=size)
        self.seq = 0
        self.ring_lock = threading.Lock()

    def emit(self, record):
        with self.ring_lock:
            self.seq += 1
            self.lines.append({"seq": self.seq, "time": record.created, "level": level_name(record.levelno),
                               "module": record.name.rpartition(".")[2], "message": _message(record)})

    def recent(self, after=0, limit=500):
        with self.ring_lock:
            out = [e for e in self.lines if e["seq"] > after]
            return out[-limit:], self.seq


class LineHandler(logging.StreamHandler):
    def __init__(self, stream=None, journal=None):
        super().__init__(stream or sys.stderr)
        self.journal = journal_attached(self.stream) if journal is None else journal

    def format(self, record):
        return format_line(level_name(record.levelno), record.name.rpartition(".")[2], _message(record),
                           record.created, self.journal)


ring = Ring()
# The ring always listens, so the Logs page works even before setup() (tests,
# embedding); without setup() nothing is printed.
logging.getLogger("kestrel").addHandler(ring)
logging.getLogger("kestrel").propagate = False
logging.getLogger("kestrel").setLevel(logging.INFO)
_setup_done = False


def setup(level="info", stream=None, journal=None):
    """Configure the "kestrel" loggers once: stderr lines plus the ring."""
    global _setup_done
    root = logging.getLogger("kestrel")
    if not _setup_done:
        root.addHandler(LineHandler(stream, journal))
        _setup_done = True
    root.setLevel(LEVELS.get(level, logging.INFO))
    return root


def get(module):
    return logging.getLogger("kestrel." + module)
