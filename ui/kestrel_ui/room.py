# SPDX-License-Identifier: GPL-3.0-or-later
"""Room control: events, triggers and a plain-text automation protocol.

Events come from the engine's state (polled a few times a second):

    hdr       hdr | sdr                  the content (source), not the output signal
    aspect    narrow | medium | wide     the film's shape: below 1.9, 1.9 to 2.2,
                                         2.2 and wider (held aspect_hold seconds,
                                         default 2, before it counts)
    playback  playing | paused | ended | menu | idle   (menu: Kodi's menus shown)
    input     file | decklink | v4l2 | kodi | patterns | testpattern | idle
    game      on | off                   game mode in effect

Triggers send something to another device when an event takes a value:
a TCP or UDP message (screen masking, receivers, lighting, most
controllers), or an HTTP request. Text may hold escapes (\\r \\n \\t \\xHH)
and fields: {hdr} {aspect} {ratio} {playback} {input} {game} {width}
{height} {fps}.

The automation server (TCP, default port 44077) takes one command per line
and answers "OK ..." or "ERROR ..."; events are pushed to every connected
client as "EVENT <name> <value> ...". See docs/automation.md.
"""

import json
import os
import re
import socket
import socketserver
import struct
import threading
import time
import urllib.request

from . import logs
from .engine_client import EngineError

log = logs.get("room")
alog = logs.get("automation")

EVENTS = {
    "hdr": ["hdr", "sdr"],
    "aspect": ["narrow", "medium", "wide"],
    "playback": ["playing", "paused", "ended", "menu", "idle"],
    "input": ["file", "decklink", "v4l2", "kodi", "patterns", "testpattern", "idle"],
    "game": ["on", "off"],
}
# Pushed to automation clients only: free text, so no use as a trigger's value.
PUSHED = ("input_name", "title", "lock", "ratio", "signal", "format", "output", "motion", "brightness")
ACTIONS = ("tcp", "udp", "http")
DEFAULT_PORT = 44077
SEND_TIMEOUT_S = 2  # a client that takes no data for this long is dropped
ASPECT_HOLD_S = 2.0  # default for "aspect_hold": seconds a film shape must last
KEYS = {"menu", "info", "up", "down", "left", "right", "ok", "back", "osd"}


def aspect_band(ratio):
    if not ratio or ratio <= 0:
        return ""
    if ratio < 1.9:
        return "narrow"
    if ratio < 2.2:
        return "medium"
    return "wide"


def one_line(text):
    """Text as one field of a reply: no tabs or line breaks, which separate things."""
    return " ".join(str(text).split())


def film_title(path):
    """A film's name from its file: no folder, no extension. "" for none."""
    return one_line(os.path.splitext(os.path.basename(path or ""))[0])


def describe(status, settings):
    """What INFO answers: the signal in, the signal out and what is done to it.
    [(name, value)], "-" for not known; no value has a space in it."""
    src, out = status.get("source") or {}, status.get("output") or {}
    asp, pb = status.get("aspect") or {}, status.get("playback") or {}
    shown = pb.get("state") in ("playing", "paused")
    hdr = shown and bool(src.get("hdr"))

    def num(v, digits, when=True):
        return f"{float(v):.{digits}f}" if when and v else "-"

    bright = (settings.get("tonemap") or {}).get("brightness")
    motion = (settings.get("interp") or {}).get("enabled")
    return [
        ("signal", src.get("signal") or "-"),
        ("range", "-" if not shown else "hdr" if hdr else "sdr"),
        ("width", num(src.get("width"), 0, shown)),
        ("height", num(src.get("height"), 0, shown)),
        ("fps", num(src.get("fps"), 3, shown)),
        ("mastering_nits", num(src.get("mastering_nits"), 0, hdr)),
        ("max_cll", num(src.get("max_cll"), 0, hdr)),
        ("max_fall", num(src.get("max_fall"), 0, hdr)),
        ("ratio", num(asp.get("ratio"), 2, shown)),
        ("detected", num(asp.get("detected"), 2, shown)),
        ("lock", asp.get("lock") or "auto"),
        ("out_width", num(out.get("width"), 0)),
        ("out_height", num(out.get("height"), 0)),
        ("out_hz", num(out.get("refresh"), 3)),
        ("out_mode", (settings.get("display") or {}).get("output") or "-"),
        ("delay_ms", num((status.get("delay") or {}).get("total_ms"), 0)),
        ("brightness", "-" if bright is None else f"{bright:.2f}"),
        ("motion", "-" if motion is None else "on" if motion else "off"),
        ("game", "on" if status.get("game_mode") else "off"),
        ("position", num(pb.get("position"), 0)),
        ("duration", num(pb.get("duration"), 0)),
        ("unsaved", "yes" if status.get("unsaved") else "no"),
    ]


def parse_message(text):
    """"seconds=8 color=FF8000 at=top Dinner is ready" -> the engine's message."""
    out = {"seconds": 5.0}
    while m := re.match(r"(seconds|color|at|opacity|level)=(\S+)\s*", text, re.I):
        key, value = m.group(1).lower(), m.group(2)
        text = text[m.end():]
        if key == "color":
            value = value.lstrip("#")
            if not re.fullmatch(r"[0-9A-Fa-f]{6}", value):
                raise ValueError("color is RRGGBB, e.g. color=FF8000")
            out["color"] = value
        elif key == "at":
            if value.lower() not in ("top", "bottom"):
                raise ValueError("at=top or at=bottom")
            out["top"] = value.lower() == "top"
        else:
            most = 3600 if key == "seconds" else 100
            n = float(value) if re.fullmatch(r"\d{1,4}(\.\d+)?", value) else -1
            if not 0 <= n <= most or (key == "seconds" and not n):
                raise ValueError(f"{key} is a number up to {most}")
            out[key] = n if key == "seconds" else n / 100
    out["text"] = "\n".join(part.strip() for part in text.strip().split("\\n", 1))
    if len(out["text"].encode()) > 400:
        raise ValueError("the text is too long (400 bytes)")
    return out


def unescape(text):
    """\\r \\n \\t \\\\ and \\xHH in trigger text -> bytes."""
    out = bytearray()
    i = 0
    while i < len(text):
        c = text[i]
        if c == "\\" and i + 1 < len(text):
            n = text[i + 1]
            if n in "rnt\\":
                out += {"r": b"\r", "n": b"\n", "t": b"\t", "\\": b"\\"}[n]
                i += 2
                continue
            if n == "x" and re.fullmatch(r"[0-9A-Fa-f]{2}", text[i + 2:i + 4] or ""):
                out.append(int(text[i + 2:i + 4], 16))
                i += 4
                continue
        out += c.encode()
        i += 1
    return bytes(out)


def fill(text, state):
    """Replace {field} with the current state; unknown fields stay as they are."""
    return re.sub(r"\{(\w+)\}", lambda m: str(state.get(m.group(1), m.group(0))), text)


# ---- configuration --------------------------------------------------------------


def default_config():
    return {"automation": {"enabled": True, "port": DEFAULT_PORT}, "aspect_hold": ASPECT_HOLD_S,
            "triggers": []}


def validate(cfg):
    """Check and normalise a room configuration; raises ValueError."""
    if not isinstance(cfg, dict):
        raise ValueError("expected a JSON object")
    out = default_config()
    a = cfg.get("automation", {})
    if not isinstance(a, dict):
        raise ValueError("automation must be an object")
    out["automation"]["enabled"] = bool(a.get("enabled", True))
    port = a.get("port", DEFAULT_PORT)
    if not isinstance(port, int) or not 1024 <= port <= 65535:
        raise ValueError("automation port must be 1024 to 65535")
    out["automation"]["port"] = port
    hold = cfg.get("aspect_hold", ASPECT_HOLD_S)
    if isinstance(hold, bool) or not isinstance(hold, (int, float)) or not 0 <= hold <= 10:
        raise ValueError("aspect_hold must be 0 to 10 seconds")
    out["aspect_hold"] = hold
    trig = cfg.get("triggers", [])
    if not isinstance(trig, list) or len(trig) > 100:
        raise ValueError("triggers must be a list (at most 100)")
    for i, t in enumerate(trig):
        where = f"trigger {i + 1}"
        if not isinstance(t, dict):
            raise ValueError(f"{where}: expected an object")
        ev, val = t.get("on"), t.get("is", "")
        if ev not in EVENTS:
            raise ValueError(f"{where}: event must be one of {', '.join(EVENTS)}")
        if val and val not in EVENTS[ev]:
            raise ValueError(f"{where}: {ev} can be {', '.join(EVENTS[ev])} (or empty for any change)")
        act = t.get("action")
        if not isinstance(act, dict) or act.get("type") not in ACTIONS:
            raise ValueError(f"{where}: action type must be tcp, udp or http")
        clean = {"type": act["type"]}
        if act["type"] in ("tcp", "udp"):
            host, port = act.get("host", ""), act.get("port")
            if not isinstance(host, str) or not host.strip() or len(host) > 253:
                raise ValueError(f"{where}: host needed")
            if not isinstance(port, int) or not 1 <= port <= 65535:
                raise ValueError(f"{where}: port must be 1 to 65535")
            data = act.get("data", "")
            if not isinstance(data, str) or len(data) > 4096:
                raise ValueError(f"{where}: data must be text (up to 4096 characters)")
            clean.update(host=host.strip(), port=port, data=data)
        else:
            url = act.get("url", "")
            if not isinstance(url, str) or not re.match(r"^https?://[^\s]+$", url):
                raise ValueError(f"{where}: url must start with http:// or https://")
            method = act.get("method", "GET")
            if method not in ("GET", "POST", "PUT"):
                raise ValueError(f"{where}: method must be GET, POST or PUT")
            body = act.get("body", "")
            if not isinstance(body, str) or len(body) > 4096:
                raise ValueError(f"{where}: body must be text (up to 4096 characters)")
            clean.update(url=url, method=method, body=body)
        delay = t.get("delay", 0)
        if not isinstance(delay, (int, float)) or not 0 <= delay <= 60:
            raise ValueError(f"{where}: delay must be 0 to 60 seconds")
        name = t.get("name", "")
        out["triggers"].append({"name": str(name)[:64], "enabled": bool(t.get("enabled", True)),
                                "on": ev, "is": val, "delay": delay, "action": clean})
    return out


def run_action(action, state, timeout=3.0):
    """Send one action now. Returns "" or an error message."""
    try:
        if action["type"] in ("tcp", "udp"):
            data = unescape(fill(action.get("data", ""), state))
            kind = socket.SOCK_STREAM if action["type"] == "tcp" else socket.SOCK_DGRAM
            infos = socket.getaddrinfo(action["host"], action["port"], type=kind)
            fam, typ, proto, _, addr = infos[0]
            with socket.socket(fam, typ, proto) as s:
                s.settimeout(timeout)
                if action["type"] == "tcp":
                    s.connect(addr)
                    s.sendall(data)
                else:
                    s.sendto(data, addr)
            return ""
        url = fill(action["url"], state)
        body = fill(action.get("body", ""), state).encode() if action.get("method", "GET") != "GET" else None
        req = urllib.request.Request(url, data=body, method=action.get("method", "GET"))
        with urllib.request.urlopen(req, timeout=timeout) as r:
            if r.status >= 400:
                return f"HTTP {r.status}"
        return ""
    except (OSError, ValueError) as e:
        reason = getattr(e, "reason", None)  # urllib wraps the socket error
        return str(reason or e) or e.__class__.__name__


class Room:
    """Owns the configuration, watches the engine and fires triggers."""

    def __init__(self, path, engine, profiles=None, runner=run_action, clock=time.monotonic):
        self.path = path
        self.engine = engine
        self.profiles = profiles
        self.runner = runner
        self.clock = clock
        self.lock = threading.Lock()
        self.cfg = self._load()
        self.state = {}             # current event values (and fields for templates)
        self.pushed = {}            # PUSHED values last sent to automation clients
        self.results = {}           # trigger index -> {"at", "error"}
        self._aspect_seen = ("", "", 0.0)  # shape, locked ratio, since when
        self._aspect_locked = ""    # the locked ratio last reported
        self._settings_at = -1e9
        self._input = ""
        self._settings = {}
        self._ratio_seen = (0.0, 0.0)  # a ratio, since when
        self._ratio_sent = ""          # the last one pushed: lasting, unlike {ratio}
        self.listeners = []         # callables(name, value, state)
        self.prev_source = ""       # input before patterns were shown (PATTERN OFF)

    # ---- configuration ----------------------------------------------------------

    def _load(self):
        try:
            with open(self.path) as f:
                return validate(json.load(f))
        except (OSError, ValueError):
            return default_config()

    def config(self):
        with self.lock:
            return json.loads(json.dumps(self.cfg))

    def set_config(self, cfg):
        clean = validate(cfg)
        os.makedirs(os.path.dirname(self.path) or ".", exist_ok=True)
        tmp = self.path + ".tmp"
        with open(tmp, "w") as f:
            json.dump(clean, f, indent=2)
        os.replace(tmp, self.path)
        with self.lock:
            self.cfg = clean
        return clean

    # ---- events -----------------------------------------------------------------

    def observe(self, status, settings=None):
        """Feed one engine status (and, now and then, its settings). Returns the
        events that happened: [(name, value)]."""
        now = self.clock()
        src = status.get("source", {}) or {}
        pb = status.get("playback", {}) or {}
        play = pb.get("state", "idle")
        if settings is not None:
            self._input = (settings.get("input") or {}).get("source", "") or self._input
            self._settings = settings
        new = {
            "hdr": "hdr" if src.get("hdr") else "sdr",
            "playback": play,
            "input": self._input or ("idle" if play == "idle" else ""),
            "game": "on" if status.get("game_mode") else "off",
        }
        asp = status.get("aspect") or {}
        ratio = float(asp.get("ratio") or 0)
        band = aspect_band(ratio) if play in ("playing", "paused") else ""
        # The shape has to stay for a moment: bars detected while a film
        # starts, or a logo, should not move the masking.
        locked = f"{ratio:.2f}" if band and asp.get("lock") == "ratio" else ""
        if (band, locked) != self._aspect_seen[:2]:
            self._aspect_seen = (band, locked, now)
        relocked = False
        if band and now - self._aspect_seen[2] >= self.cfg["aspect_hold"]:
            new["aspect"] = band
            # Locked to another ratio of the same kind (1.78 -> 1.85), or let
            # go: news for a controller that takes the number.
            relocked = locked != self._aspect_locked
            self._aspect_locked = locked
        # The same for the number itself: 1.78 -> 1.85 is no other shape, but
        # masking that goes to any width wants to know.
        if not band or abs(ratio - self._ratio_seen[0]) > 0.01 * ratio:
            self._ratio_seen = (ratio if band else 0.0, now)
        elif now - self._ratio_seen[1] >= self.cfg["aspect_hold"]:
            old = float(self._ratio_sent or 0)
            if abs(ratio - old) > 0.01 * ratio:
                self._ratio_sent = f"{ratio:.2f}"
        fields = {"ratio": f"{ratio:.2f}", "width": src.get("width", 0), "height": src.get("height", 0),
                  "fps": f"{float(src.get('fps') or 0):.3f}",
                  "input_name": (status.get("virtual_input") or {}).get("name", ""),
                  "title": film_title(pb.get("path")),
                  "position": f"{float(pb.get('position') or 0):.1f}",
                  "duration": f"{float(pb.get('duration') or 0):.1f}"}
        mode = asp.get("lock") or "auto"
        pushed = {"input_name": one_line(fields["input_name"]) or "-", "title": fields["title"] or "-",
                  "lock": f"ratio {ratio:.2f}" if mode == "ratio" else mode, "ratio": self._ratio_sent or "-"}
        i = dict(describe(status, self._settings))
        pushed.update(signal=i["signal"], motion=i["motion"], brightness=i["brightness"],
                      format="-" if i["width"] == "-" else f"{i['width']}x{i['height']} {i['fps']}",
                      output="-" if i["out_width"] == "-" else f"{i['out_width']}x{i['out_height']} {i['out_hz']} {i['out_mode']}")
        events = []
        with self.lock:
            for k, v in new.items():
                if v and self.state.get(k) != v:
                    events.append((k, v))
                    self.state[k] = v
            if relocked and ("aspect", band) not in events:
                events.append(("aspect", band))
            else:
                relocked = False
            self.state.update(fields)
            state = dict(self.state)
            news = [(k, v) for k, v in pushed.items() if self.pushed.get(k) != v]
            self.pushed = pushed
        for name, value in events:
            self._fire(name, value, state, any_only=relocked and name == "aspect")
            self._push(name, value, state)
        for name, value in news:
            self._push(name, value, state)
        return events

    def _push(self, name, value, state):
        for fn in list(self.listeners):
            try:
                fn(name, value, state)
            except Exception:  # a client gone away must not stop the others
                pass

    def _fire(self, name, value, state, any_only=False):
        """any_only: only the ratio changed, so "becomes scope" and the like have nothing to do."""
        for i, t in enumerate(self.config()["triggers"]):
            if t["enabled"] and t["on"] == name and (not t["is"] or (t["is"] == value and not any_only)):
                threading.Thread(target=self._run, args=(i, t, state), daemon=True).start()

    def _run(self, i, t, state):
        if t.get("delay"):
            time.sleep(t["delay"])
        err = self.runner(t["action"], state)
        self._log_result(i, t, err, f"on {t['on']} {state.get(t['on'], '')}")
        with self.lock:
            self.results[i] = {"at": time.strftime("%H:%M:%S"), "error": err}

    @staticmethod
    def _log_result(i, t, err, why):
        a = t["action"]
        # A URL may carry a user name and password: never log them.
        where = re.sub(r"//[^/@]*@", "//", a.get("url") or "") or f"{a.get('type')} {a.get('host')}:{a.get('port')}"
        name = f"trigger {i + 1}" + (f" ({t['name']})" if t.get("name") else "")
        if err:
            log.warning("%s %s -> %s failed: %s", name, why, where, err)
        else:
            log.info("%s %s -> %s", name, why, where)

    def test(self, i):
        """Run trigger i now (from the web UI). Returns "" or an error."""
        trig = self.config()["triggers"]
        if not 0 <= i < len(trig):
            raise ValueError("no such trigger")
        with self.lock:
            state = dict(self.state)
        err = self.runner(trig[i]["action"], state)
        self._log_result(i, trig[i], err, "(test)")
        with self.lock:
            self.results[i] = {"at": time.strftime("%H:%M:%S"), "error": err}
        return err

    def snapshot(self):
        with self.lock:
            return {"state": {k: self.state.get(k, "") for k in EVENTS}, "results": dict(self.results)}

    def watch(self, every_s=0.25, settings_every_s=1.0):
        """Poll the engine forever (run on a thread)."""
        down = None  # logged once per outage, not every poll
        while True:
            try:
                st = self.engine.call("status").get("status", {})
                settings = None
                if self.clock() - self._settings_at >= settings_every_s:
                    settings = self.engine.call("get_settings").get("settings")
                    self._settings_at = self.clock()
                if down:
                    log.info("engine reachable again")
                    down = None
                self.observe(st, settings)
            except Exception as e:  # engine restarting: keep trying
                if down is None:
                    down = str(e) or e.__class__.__name__
                    log.warning("engine not reachable (%s): room events paused until it is back", down)
            time.sleep(every_s)

    # ---- automation commands ------------------------------------------------------

    def command(self, line):
        """One automation command -> one reply line."""
        parts = line.strip().split(None, 2)
        if not parts:
            return None
        cmd, args = parts[0].upper(), parts[1:]
        try:
            return self._command(cmd, args)
        except (ValueError, KeyError, OSError, EngineError) as e:
            return f"ERROR {one_line(e)}"

    def _engine(self, cmd, **kw):
        r = self.engine.call(cmd, **kw)
        if not r.get("ok"):
            raise ValueError(r.get("error", "engine error"))
        return r

    def _command(self, cmd, args):
        from . import __version__
        if cmd == "HELLO":
            return f"OK Kestrel {__version__}"
        if cmd == "STATUS":
            snap = self.snapshot()["state"]
            with self.lock:
                f = {k: self.state.get(k, "") for k in ("ratio", "width", "height", "fps", "position", "duration")}
            items = dict(snap, **f)
            return "OK " + " ".join(f"{k}={v if v != '' else '-'}" for k, v in items.items())
        if cmd == "INFO":
            info = describe(self._engine("status")["status"], self._engine("get_settings")["settings"])
            return "OK " + " ".join(f"{k}={v}" for k, v in info)
        if cmd == "MESSAGE":
            self._engine("message", **parse_message(" ".join(args)))
            return "OK"
        if cmd == "ADJUST":
            m = re.fullmatch(r"[+-]?\d{1,6}(\.\d+)?", args[1]) if len(args) > 1 else None
            now = json.loads(self._command("GET", args[:1])[3:]) if m else None
            if isinstance(now, bool) or not isinstance(now, (int, float)):
                raise ValueError("ADJUST <setting> <step>, e.g. ADJUST tonemap.brightness -0.1")
            new = now + float(m.group(0))
            return self._command("SET", [args[0], json.dumps(round(new) if isinstance(now, int) else round(new, 4))])
        if cmd == "KEY":
            k = (args[0] if args else "").lower()
            if k not in KEYS:
                raise ValueError("keys: " + " ".join(sorted(KEYS)))
            self._engine("key", name=k)
            return "OK"
        if cmd in ("PLAY", "PAUSE"):
            self._engine("pause", on=cmd == "PAUSE")
            return "OK"
        if cmd in ("STOP", "SEEK"):
            pb = self._engine("status")["status"].get("playback") or {}
            if not pb.get("path"):  # HDMI sources and menus: nothing of ours to stop
                raise ValueError("no film is playing")
            if cmd == "STOP":
                self._engine("home")
                return "OK"
            m = re.fullmatch(r"([+-]?)(\d{1,6}(?:\.\d+)?)", args[0]) if args else None
            if not m:
                raise ValueError("SEEK <seconds> from the start, or SEEK +30, SEEK -30")
            n = float(m.group(1) + m.group(2))
            r = self._engine("seek", **({"by": n} if m.group(1) else {"to": n}))
            return f"OK {float(r.get('to') or 0):.1f}"
        if cmd == "TITLE":
            pb = self._engine("status")["status"].get("playback") or {}
            return "OK " + (film_title(pb.get("path")) or "-")
        if cmd == "INPUTS":
            v = self._engine("get_settings")["settings"].get("input", {}).get("virtual_inputs") or {}
            return ("OK " + "\t".join(one_line(i["name"]) for i in v.values())).rstrip()
        if cmd == "PROFILES":
            return ("OK " + "\t".join(self.profiles.list() if self.profiles else [])).rstrip()
        if cmd == "PROFILE":
            if not args or not self.profiles:
                raise ValueError("PROFILE <name>")
            name = " ".join(args)
            self._engine("set_settings", patch=self.profiles.load(name))
            return "OK"
        if cmd == "INPUT":
            s = self._engine("get_settings")["settings"].get("input", {})
            inputs = s.get("virtual_inputs") or {}
            if not args:
                cur = inputs.get(s.get("selected", ""))
                return "OK " + (cur["name"] if cur else "-")
            want = " ".join(args).casefold()
            for vid, v in inputs.items():
                if want in (vid.casefold(), " ".join(v["name"].split()).casefold()):
                    self._engine("set_settings", patch={"input": {"selected": vid}})
                    return "OK"
            if want in ("next", "previous") and inputs:  # round and round, in the order of INPUTS
                ids = list(inputs)
                cur = s.get("selected", "")
                at = ids.index(cur) if cur in ids else (-1 if want == "next" else 0)
                vid = ids[(at + (1 if want == "next" else -1)) % len(ids)]
                self._engine("set_settings", patch={"input": {"selected": vid}})
                return "OK " + one_line(inputs[vid]["name"])
            raise ValueError("no such input; there are: " + (", ".join(v["name"] for v in inputs.values()) or "none"))
        if cmd == "ASPECT":
            if not args:
                a = self._engine("status")["status"].get("aspect", {})
                return f"OK {a.get('lock', 'auto')} {float(a.get('ratio') or 0):.2f}"
            what = args[0].lower()
            if what in ("auto", "hold", "widen"):
                patch = {"lock": what}
            else:
                try:
                    ratio = float(what[:-2] if what.endswith(":1") else what)
                except ValueError:
                    ratio = 0
                if not 1 <= ratio <= 3:
                    raise ValueError("ASPECT AUTO, HOLD, WIDEN or a ratio from 1 to 3, e.g. ASPECT 2.39")
                patch = {"lock": "ratio", "lock_ratio": ratio}
            a = self._engine("set_settings", patch={"aspect": patch})["settings"]["aspect"]
            return "OK " + (f"ratio {a['lock_ratio']:.2f}" if a["lock"] == "ratio" else a["lock"])
        if cmd == "GET":
            if not args:
                raise ValueError("GET <setting>, e.g. GET tonemap.brightness")
            v = self._engine("get_settings")["settings"]
            for k in args[0].split("."):
                if not isinstance(v, dict) or k not in v:
                    raise ValueError(f"no setting {args[0]}")
                v = v[k]
            return "OK " + json.dumps(v)
        if cmd == "SET":
            if len(args) < 2:
                raise ValueError("SET <setting> <JSON value>, e.g. SET tonemap.brightness 0.5")
            try:
                value = json.loads(args[1])
            except ValueError:
                value = args[1]  # bare words are text
            patch = value
            for k in reversed(args[0].split(".")):
                patch = {k: patch}
            s = self._engine("set_settings", patch=patch)["settings"]
            v = s
            for k in args[0].split("."):
                v = v.get(k) if isinstance(v, dict) else None
            return "OK " + json.dumps(v)
        if cmd == "PATTERN":
            name = (args[0] if args else "").lower()
            cur = self._engine("get_settings")["settings"].get("input", {}).get("source", "")
            if name in ("off", ""):
                back = self.prev_source if cur == "patterns" else cur
                self._engine("set_settings", patch={"input": {"source": back or "idle"}})
                return "OK"
            if cur != "patterns":
                self.prev_source = cur
            r = self._engine("set_settings", patch={"input": {"source": "patterns", "pattern": name}})
            if r["settings"]["input"]["pattern"] != name:
                raise ValueError("unknown pattern")
            return "OK"
        if cmd == "LENS":
            n = int(args[0]) if args else 0
            if not 1 <= n <= 10:
                raise ValueError("LENS 1..10")
            r = self._engine("projector", memory=n)
            return "OK" if not r.get("error") else f"ERROR {r['error']}"
        if cmd == "PICTUREMODE":
            if not args:
                raise ValueError("PICTUREMODE <code>")
            self._engine("projector", picture_mode=args[0])
            return "OK"
        if cmd == "SAVE":
            self._engine("save")
            return "OK"
        if cmd == "REVERT":
            self._engine("revert")
            return "OK"
        if cmd == "HELP":
            return ("OK HELLO AUTH STATUS INFO MESSAGE KEY PLAY PAUSE STOP SEEK TITLE PROFILE PROFILES INPUT INPUTS ASPECT GET SET ADJUST PATTERN LENS PICTUREMODE SAVE REVERT QUIT; "
                    "events: " + " ".join([*EVENTS, *PUSHED]))
        raise ValueError(f"unknown command {cmd} (HELP lists them)")


# ---- automation server -------------------------------------------------------------


def start_automation_server(room, bind="0.0.0.0", port=DEFAULT_PORT, auth=None):
    """Serve the automation protocol on a thread. Returns the server. With a
    password set (auth.py), a connection sends `AUTH <password>` first."""
    open_cmds = {"HELLO", "HELP", "AUTH"}

    class Handler(socketserver.StreamRequestHandler):
        def setup(self):
            super().setup()
            # A control system keeps its connection open for days. Events are
            # sent from the thread that watches the engine, so one that lost
            # power must neither hold that up nor stay connected for ever.
            c = self.connection
            c.setsockopt(socket.SOL_SOCKET, socket.SO_SNDTIMEO, struct.pack("ll", SEND_TIMEOUT_S, 0))
            c.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
            for opt, value in (("TCP_KEEPIDLE", 30), ("TCP_KEEPINTVL", 10), ("TCP_KEEPCNT", 3)):
                if hasattr(socket, opt):
                    c.setsockopt(socket.IPPROTO_TCP, getattr(socket, opt), value)
            self.wlock = threading.Lock()
            self.authed = None  # the secret signed in with; a new password changes it
            room.listeners.append(self.on_event)
            alog.info("client %s connected", self.client_address[0])
            self.send("OK Kestrel ready")

        def finish(self):
            try:
                room.listeners.remove(self.on_event)
            except ValueError:
                pass
            alog.info("client %s disconnected", self.client_address[0])
            super().finish()

        def send(self, line):
            with self.wlock:
                try:
                    self.wfile.write((line + "\r\n").encode())
                except OSError:
                    try:  # wakes the reading thread, which then cleans up
                        self.connection.shutdown(socket.SHUT_RDWR)
                    except OSError:
                        pass
                    raise

        def allowed(self):
            if auth is None or not auth.required:
                return True
            return self.authed is not None and self.authed == auth.data.get("secret")

        def on_event(self, name, value, state):
            if not self.allowed():
                return
            extra = f" {state.get('ratio')}" if name == "aspect" else ""
            self.send(f"EVENT {name} {value}{extra}")

        def handle(self):
            try:
                self.serve_lines()
            except OSError:  # gone: reset, timed out, or dropped by send()
                pass

        def serve_lines(self):
            for raw in self.rfile:
                if len(raw) > 4096:
                    self.send("ERROR line too long")
                    return
                line = raw.decode(errors="replace").strip()
                if line.upper() == "QUIT":
                    self.send("OK bye")
                    return
                word = line.split(None, 1)[0].upper() if line else ""
                if word == "AUTH":
                    pw = line.split(None, 1)[1] if " " in line else ""
                    if auth is None or not auth.required:
                        self.send("OK no password is set")
                    elif auth.attempt(self.client_address[0], pw):
                        self.authed = auth.data.get("secret")
                        self.send("OK")
                    else:
                        self.send("ERROR wrong password (or too many tries: wait a minute)")
                    continue
                if line and word not in open_cmds and not self.allowed():
                    self.send("ERROR password needed: AUTH <password>")
                    continue
                reply = room.command(line)
                if reply and reply.startswith("ERROR"):
                    alog.info("%s: %s -> %s", self.client_address[0], line[:80], reply)
                elif line:
                    alog.debug("%s: %s", self.client_address[0], line[:80])
                if reply:
                    self.send(reply)

    class Server(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    srv = Server((bind, port), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv
