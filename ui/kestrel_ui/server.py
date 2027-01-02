# SPDX-License-Identifier: GPL-3.0-or-later
"""HTTP server: the web UI plus a REST API in front of kestreld's control socket.

    GET  /api/auth              {"required", "signed_in"}  (always open)
    POST /api/auth/login        {"password"}: sign this browser in (cookie)
    POST /api/auth/logout
    POST /api/auth/password     {"current", "new"}: set, change or ("" ) remove the password
    When a password is set, every other /api/ call needs the session cookie or
    HTTP Basic authentication (curl -u :PASSWORD ...); see auth.py.

    GET  /api/status            live state (signal, counters, tone, aspect, timings)
    GET  /api/scopes            tone curve, waveform, preview (JPEG or PNG data URL; ?preview=width)
                                ?waveform=max|luma|rgb|parade &scale=source|display &colour=1
                                &analysis=N: also the measured source picture, N pixels wide
                                (PQ, BT.2020, 8-bit RGB, base64), for tools with their own scopes
    GET  /api/settings          current settings
    POST /api/settings          JSON patch, applied live
    GET  /api/schema            ranges and choices for every setting
    POST /api/save              write settings to the engine's config file
    POST /api/revert            back to the saved settings (undo unsaved changes)
    GET  /api/layers            {"unsaved", "base", "base_differs": [paths]}
    POST /api/base              keep the current settings as the base
    POST /api/base/restore      make the base settings active (Save keeps them)
    DELETE /api/base
    GET  /api/backups           list (newest first)
    POST /api/backups           back up now
    GET  /api/backups/<name>    download one (JSON)
    POST /api/backups/import    upload one (JSON body), e.g. from another box
    POST /api/backups/<name>/restore   base and profiles back; settings made active
    DELETE /api/backups/<name>
    GET  /api/profiles          list
    POST /api/profiles/<name>   save current settings as <name>
    POST /api/profiles/<name>/load
    DELETE /api/profiles/<name>
    POST /api/debug/<cmd>       bypass | trace | tap | freeze | step  (JSON body = arguments)
    POST /api/projector         {"memory": n}: recall lens memory n now (testing the set-up);
                                {"picture_mode": "0C"}: switch the projector's picture mode now
    GET  /api/room              room control: triggers, automation server, current events
    POST /api/room              replace the room configuration (validated)
    POST /api/room/test/<n>     run trigger n now
    POST /api/key/<name>        remote key: menu | info | up | down | left | right | ok | back | osd |
                                profiles | patterns | save | undo
    GET  /api/load              how busy the box is: CPU (box, engine, its threads), memory, GPU
    POST /api/seek              {"to": seconds} or {"by": seconds}: jump in the film playing
    POST /api/pause             {"on": true | false}, or {} to toggle
    POST /api/compare/hold      hold the settings as they are now as the right half of
                                the split-screen comparison (and show it) -> {"compare"}
    POST /api/compare/capture   the comparison on the screen as a PNG file (needs Compare on)
    GET  /api/remote-debug      what Claude's kestrel-debug tools may do on the box, and
                                their recent control commands
    POST /api/remote-debug      {"access": "off"|"read"|"control", "for": "1h"|"4h"|"restart"}
                                (control needs a password set and an end)
    GET  /api/logs              recent log lines of the engine and of kestrel-ui:
                                ?engine_after=SEQ&ui_after=SEQ (only newer ones)
                                -> {"engine": [...], "ui": [...], "engine_last", "ui_last", "level"};
                                each line {"seq", "time" (Unix s), "level", "module", "message"}
    GET  /api/logs/download     both logs and the status as text, for a bug report
    GET  /api/logs/files        daily log files: {"config": {"folder", "keep_days", "compress"},
                                "today_bytes", "waiting": [names], "last_move": {"at", "file", "error"}}
    POST /api/logs/files        set the configuration (the folder is checked by writing to it)
    POST /api/logs/files/test   {"folder"}: can Kestrel write there? -> {"error": "" or why not}
    POST /api/logs/files/move   move (or delete) finished days now
    GET  /api/luts              calibration LUTs on the box
    POST /api/luts/<name>       upload a .cube (raw body, up to 64 MB)
    DELETE /api/luts/<name>
    GET  /api/system            services (state, since, restarts), box uptime, whether the
                                web UI may restart/reboot ("allowed"), pending action, error
    POST /api/system/restart/<unit>   kestreld | kestrel-ui | kestrel-kodi (also starts it)
    POST /api/system/restart-all      engine, Kodi if it is on, then the web UI
    POST /api/system/reboot           the whole box (a second after answering)
    GET  /api/shares            network shares (never their passwords), whether each is mounted or
                                why not, other network mounts, state of Kodi's sources; see shares.py
    POST /api/shares            add one and mount it: {"kind": "nfs"|"smb"|"folder", "name", "host",
                                "path", "user", "password", "domain", "write", "category", "folder_names"}
    POST /api/shares/item/<id>  change one (without "password": the old one is kept)
    DELETE /api/shares/item/<id>  unmount it and take it out of Kodi
    POST /api/shares/browse     {"kind", "host", "user", "password"}: what the NAS offers
    POST /api/shares/retry      try again to mount what is not mounted

Standard library only, so it runs on a minimal system.
"""

import base64
import contextlib
import json
import mimetypes
import os
import secrets
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, unquote, urlparse

from . import archive
from . import backups as bk
from . import logs
from .auth import Auth
from . import room as rm
from .engine_client import EngineClient, EngineError
from .luts import MAX_BYTES, Luts
from .png import encode_rgb
from .profiles import Profiles
from .load import Load
from .remote_debug import RemoteDebug
from . import shares as sh
from .system import System

WEB_DIR = os.path.join(os.path.dirname(__file__), "web")  # built from web/ (React); see docs/build.md
mimetypes.add_type("font/woff2", ".woff2")
mimetypes.add_type("text/javascript", ".js")
WAVEFORMS = {"max", "luma", "rgb", "parade"}


def preview_src(w, h, rgb):
    """The preview as a data URL: JPEG when Pillow is installed (a fraction
    of the size), else PNG."""
    try:
        import io
        from PIL import Image
    except ImportError:
        return "data:image/png;base64," + base64.b64encode(encode_rgb(w, h, rgb)).decode()
    buf = io.BytesIO()
    Image.frombytes("RGB", (w, h), bytes(rgb)).save(buf, "JPEG", quality=88)
    return "data:image/jpeg;base64," + base64.b64encode(buf.getvalue()).decode()
SCALES = {"source", "display"}
DEBUG_CMDS = {"bypass", "trace", "tap", "freeze", "step"}
log = logs.get("server")
slog = logs.get("settings")
KEYS = {"menu", "info", "up", "down", "left", "right", "ok", "back", "osd",
        "profiles", "patterns", "save", "undo"}


SEEK_LIMIT = 7 * 24 * 3600  # seconds; anything longer is a mistake


def _seek_args(body):
    """{"to": s} (from the start) or {"by": s} (from here) -> engine args, or None."""
    if not isinstance(body, dict) or ("to" in body) == ("by" in body):
        return None
    k = "to" if "to" in body else "by"
    v = body[k]
    if isinstance(v, bool) or not isinstance(v, (int, float)) or v != v or abs(v) > SEEK_LIMIT:
        return None
    if k == "to" and v < 0:
        return None
    return {k: float(v)}


def _int(query, key):
    v = (query.get(key) or ["0"])[0]
    return int(v) if v.isdigit() else 0


def _paths(patch, prefix=""):
    """Setting paths in a JSON patch, for the log (values are not logged)."""
    out = []
    for k, v in patch.items():
        p = f"{prefix}{k}"
        out += _paths(v, p + ".") if isinstance(v, dict) else [p]
    return out


def _shared(r):
    """From a get_settings answer: the settings without the selected virtual
    input's own values (the base and backups are about the shared ones)."""
    return r.get("shared", r["settings"])


class Api:
    def __init__(self, engine, profiles, luts=None, store=None, room=None, automation=None, auth=None,
                 daily=None, remote_debug=None, load=None, system=None, shares=None):
        self.engine = engine
        self.shares = shares  # shares.Shares (or None)
        self.system = system  # system.System (or None)
        self.load = load  # load.Load (or None)
        self.remote_debug = remote_debug  # remote_debug.RemoteDebug (or None)
        self.daily = daily  # archive.DailyLogs (or None)
        self.profiles = profiles
        self.luts = luts
        self.store = store
        self.room = room
        self.automation = automation  # AutomationService (or None)
        self.auth = auth or Auth(os.devnull)  # no password when none is given

    def backup_if_due(self):
        """Daily backup of the saved settings (skipped when nothing changed)."""
        if self.store and self.store.due():
            return self.store.backup(self._engine("get_saved")["settings"])
        return None

    def _layers(self):
        r = self._engine("get_settings")
        out = {"unsaved": bool(r.get("unsaved")), "base": False, "base_differs": []}
        if self.store and self.store.has_base():
            out["base"] = True
            out["base_differs"] = bk.diff(bk.for_restore(_shared(r)), bk.for_restore(self.store.base()))
        return out

    def logs(self, engine_after=0, ui_after=0):
        ui, ui_last = logs.ring.recent(ui_after)
        out = {"ui": ui, "ui_last": ui_last, "engine": [], "engine_last": engine_after, "level": ""}
        try:
            r = self._engine("log", after=engine_after)
            out.update(engine=r.get("lines", []), engine_last=r.get("last", engine_after), level=r.get("level", ""))
        except (EngineError, ValueError, OSError) as e:
            out["engine_error"] = str(e)  # engine stopped: the UI's own lines still help
        return out

    def logs_text(self):
        """Both logs and the status, as text for a bug report. No settings
        (they can hold the projector's password)."""
        def lines(entries, src):
            return [f"{time.strftime('%Y-%m-%d %H:%M:%S', time.localtime(e['time']))}.{int(e['time'] % 1 * 1000):03d} "
                    f"{src:<6} {e['level']:<5} {e['module']:<9} {e['message']}" for e in entries]
        from . import __version__
        out = [f"Kestrel logs, {time.strftime('%Y-%m-%d %H:%M:%S %Z')}, kestrel-ui {__version__}", ""]
        try:
            st = self._engine("status")["status"]
            out += ["Status:", json.dumps(st, indent=1, sort_keys=True)[:20000], ""]
        except (EngineError, ValueError, OSError) as e:
            out += [f"Status: engine not reachable ({e})", ""]
        r = self.logs()
        merged = sorted([(e["time"], ln) for e, ln in zip(r["engine"], lines(r["engine"], "engine"))] +
                        [(e["time"], ln) for e, ln in zip(r["ui"], lines(r["ui"], "ui"))])
        out += ["Log (engine and web UI, oldest first):"] + [ln for _, ln in merged]
        if r.get("engine_error"):
            out.append(f"(engine log not available: {r['engine_error']})")
        return "\n".join(out) + "\n"

    def remote_debug_info(self):
        out = dict(self.remote_debug.state(), password_set=self.auth.required, commands=[])
        try:
            lines = self._engine("log", after=0, max=2000).get("lines", [])
            out["commands"] = [{"time": e["time"], "message": e["message"]}
                               for e in lines if e.get("module") == "remote"][-30:][::-1]
        except (EngineError, ValueError, OSError):
            pass
        return out

    def _engine(self, cmd, **args):
        r = self.engine.call(cmd, **args)
        if not r.get("ok"):
            raise ValueError(r.get("error", "engine error"))
        return r

    def capture_compare(self, wait=20.0):
        """The comparison on the screen as a PNG: (file name, bytes). The engine
        writes it next to its socket, a folder both may use; it is not kept."""
        path = os.path.join(os.path.dirname(os.path.abspath(self.engine.path)),
                            f"compare-{secrets.token_hex(8)}.png")
        self._engine("compare_capture", path=path)
        end = time.monotonic() + wait
        while True:
            st = self._engine("compare_capture_status")
            if st.get("state") == "done" and st.get("path") == path:
                break
            if st.get("state") == "failed":
                raise ValueError(st.get("error") or "the picture could not be saved")
            if st.get("path") != path or time.monotonic() > end:
                raise ValueError("saving the picture took too long; try again")
            time.sleep(0.1)
        try:
            with open(path, "rb") as f:
                data = f.read()
        finally:
            with contextlib.suppress(OSError):
                os.unlink(path)
        mode = st.get("mode") if st.get("mode") in ("original", "held", "motion", "upscaler") else "compare"
        hdr = "-hdr10" if st.get("hdr") else ""
        return time.strftime(f"kestrel-compare-{mode}{hdr}-%Y%m%d-%H%M%S.png"), data

    def handle(self, method, path, body, query=None):
        query = query or {}
        parts = [unquote(p) for p in path.strip("/").split("/")[1:]]  # drop "api"
        if not parts:
            return 404, {"error": "not found"}
        head = parts[0]
        if method == "GET" and head == "logs" and len(parts) == 1:
            return 200, self.logs(_int(query, "engine_after"), _int(query, "ui_after"))
        if head == "logs" and len(parts) >= 2 and parts[1] == "files":
            if not self.daily:
                return 404, {"error": "daily log files are not available here"}
            if len(parts) == 2 and method == "GET":
                return 200, self.daily.info()
            if len(parts) == 2 and method == "POST":
                self.daily.set_config(body)
                return 200, self.daily.info()
            if len(parts) == 3 and parts[2] == "test" and method == "POST":
                folder = body.get("folder", "") if isinstance(body, dict) else ""
                if not isinstance(folder, str) or not os.path.isabs(folder):
                    return 400, {"error": "a full path is needed, e.g. /mnt/nas/kestrel-logs"}
                return 200, {"error": self.daily.check_folder(folder)}
            if len(parts) == 3 and parts[2] == "move" and method == "POST":
                self.daily.collect()
                return 200, dict(self.daily.info(), done=self.daily.roll())
        if method == "GET" and head == "status":
            return 200, self._engine("status")["status"]
        if method == "GET" and head == "scopes":
            wf = query.get("waveform", ["max"])[0]
            sc = query.get("scale", ["source"])[0]
            aw = query.get("analysis", ["0"])[0]
            pw = query.get("preview", ["320"])[0]
            pw = min(max(int(pw), 64), 1280) if pw.isdigit() else 320
            r = self._engine("scopes", preview_width=pw, waveform=wf if wf in WAVEFORMS else "max",
                             scale=sc if sc in SCALES else "source", colour=query.get("colour", ["0"])[0] == "1",
                             analysis_width=int(aw) if aw.isdigit() else 0)
            p = r.pop("preview", None)
            r.pop("ok", None)
            if p:
                rgb = base64.b64decode(p["rgb_b64"]) if "rgb_b64" in p else bytes(p["rgb"])
                r["preview"] = {"width": p["width"], "height": p["height"],
                                "src": preview_src(p["width"], p["height"], rgb)}
            return 200, r
        if head == "settings":
            if method == "GET":
                return 200, self._engine("get_settings")["settings"]
            if method == "POST":
                if not isinstance(body, dict):
                    return 400, {"error": "expected a JSON object"}
                slog.debug("changed: %s", ", ".join(_paths(body))[:300])
                return 200, self._engine("set_settings", patch=body)["settings"]
        if method == "GET" and head == "schema":
            return 200, self._engine("schema")["schema"]
        if method == "GET" and head == "inputs" and len(parts) == 1:
            return 200, self._engine("inputs")["inputs"]
        if method == "POST" and head == "save":
            scope = body.get("scope", "input") if isinstance(body, dict) else "input"
            if scope not in ("input", "all"):
                return 400, {"error": "scope must be input or all"}
            # all: the selected virtual input's changes become shared.
            self._engine("save", **({"scope": "all"} if scope == "all" else {}))
            slog.info("settings saved%s", " for all inputs" if scope == "all" else "")
            return 200, {"saved": True}
        if method == "POST" and head == "revert":
            slog.info("unsaved changes reverted")
            return 200, self._engine("revert")["settings"]
        if method == "GET" and head == "layers":
            return 200, self._layers()
        if head == "base" and self.store:
            if len(parts) == 1 and method == "POST":
                self.store.set_base(_shared(self._engine("get_settings")))
                slog.info("current settings kept as the base")
                return 200, self._layers()
            if len(parts) == 2 and parts[1] == "restore" and method == "POST":
                base = self.store.base()
                if base is None:
                    return 404, {"error": "no base settings yet"}
                slog.info("base settings made active")
                return 200, self._engine("set_settings", patch=bk.for_restore(base), shared=True)["settings"]
            if len(parts) == 1 and method == "DELETE":
                self.store.clear_base()
                slog.info("base settings removed")
                return 200, self._layers()
        if head == "backups" and self.store:
            if len(parts) == 1 and method == "GET":
                return 200, {"backups": self.store.list()}
            if len(parts) == 1 and method == "POST":
                name = self.store.backup(self._engine("get_saved")["settings"], force=True)
                logs.get("backup").info("backup %s made", name)
                return 200, {"backup": name}
            if len(parts) == 2 and parts[1] == "import" and method == "POST":
                name = self.store.import_bundle(body)
                logs.get("backup").info("backup %s imported", name)
                return 200, {"backup": name}
            if len(parts) == 2 and method == "GET":
                return 200, self.store.read(parts[1])
            if len(parts) == 3 and parts[2] == "restore" and method == "POST":
                patch = self.store.restore(parts[1])
                logs.get("backup").info("backup %s restored", parts[1])
                if self.automation and self.room:
                    self.automation.apply(self.room.config()["automation"])
                return 200, self._engine("set_settings", patch=patch, shared=True)["settings"]
            if len(parts) == 2 and method == "DELETE":
                self.store.delete(parts[1])
                logs.get("backup").info("backup %s deleted", parts[1])
                return 200, {"deleted": parts[1]}
        if head == "profiles":
            if len(parts) == 1 and method == "GET":
                return 200, {"profiles": self.profiles.list()}
            if len(parts) == 2 and method == "POST":
                self.profiles.save(parts[1], self._engine("get_settings")["settings"])
                slog.info("profile %s saved", parts[1])
                return 200, {"saved": parts[1]}
            if len(parts) == 3 and parts[2] == "load" and method == "POST":
                patch = self.profiles.load(parts[1])
                slog.info("profile %s loaded", parts[1])
                return 200, self._engine("set_settings", patch=patch)["settings"]
            if len(parts) == 2 and method == "DELETE":
                self.profiles.delete(parts[1])
                slog.info("profile %s deleted", parts[1])
                return 200, {"deleted": parts[1]}
        if head == "luts" and self.luts:
            if len(parts) == 1 and method == "GET":
                return 200, {"dir": self.luts.dir, "luts": self.luts.list()}
            if len(parts) == 2 and method == "POST":
                if not isinstance(body, (bytes, bytearray)):
                    return 400, {"error": "send the .cube file as the request body"}
                out = self.luts.save(parts[1], bytes(body))
                slog.info("LUT %s uploaded (%d bytes)", parts[1], len(body))
                return 200, out
            if len(parts) == 2 and method == "DELETE":
                self.luts.delete(parts[1])
                slog.info("LUT %s deleted", parts[1])
                return 200, {"deleted": parts[1]}
        if head == "system" and self.system:
            try:
                if len(parts) == 1 and method == "GET":
                    return 200, self.system.status()
                if len(parts) == 3 and parts[1] == "restart" and method == "POST":
                    return 200, self.system.restart(parts[2])
                if len(parts) == 2 and parts[1] == "restart-all" and method == "POST":
                    return 200, self.system.restart_all()
                if len(parts) == 2 and parts[1] == "reboot" and method == "POST":
                    return 200, self.system.reboot()
            except PermissionError as e:
                return 403, {"error": str(e)}
        if head == "shares" and self.shares:
            try:
                if len(parts) == 1 and method == "GET":
                    return 200, self.shares.info()
                if len(parts) == 1 and method == "POST":
                    return 200, {"id": self.shares.put(body)}
                if len(parts) == 2 and method == "POST" and parts[1] == "browse":
                    return 200, self.shares.browse(body)
                if len(parts) == 2 and method == "POST" and parts[1] == "retry":
                    self.shares.apply()
                    return 200, {"retrying": True}
                if len(parts) == 3 and method == "POST" and parts[1] == "item":
                    return 200, {"id": self.shares.put(body, parts[2])}
                if len(parts) == 3 and method == "DELETE" and parts[1] == "item":
                    self.shares.delete(parts[2])
                    return 200, {"deleted": parts[2]}
            except PermissionError as e:
                return 403, {"error": str(e)}
        if head == "load" and len(parts) == 1 and method == "GET":
            return 200, self.load.get() if self.load else {}
        if head == "remote-debug" and len(parts) == 1 and self.remote_debug:
            if method == "GET":
                return 200, self.remote_debug_info()
            if method == "POST":
                b = body if isinstance(body, dict) else {}
                access, dur = b.get("access"), b.get("for", "")
                if access == "control" and not self.auth.required:
                    return 400, {"error": "set a web UI password first: anyone on the network could turn this on"}
                try:
                    self.remote_debug.set(access, dur if isinstance(dur, str) else "")
                except PermissionError as e:
                    return 409, {"error": str(e)}
                except ValueError as e:
                    return 400, {"error": str(e)}
                ends = {"1h": " for 1 hour", "4h": " for 4 hours", "restart": " until the box restarts"}
                logs.get("security").info("remote debugging: %s%s", access,
                                          ends.get(dur, "") if access == "control" else "")
                return 200, self.remote_debug_info()
        if head == "key" and len(parts) == 2 and method == "POST":
            if parts[1] not in KEYS:
                return 400, {"error": "unknown key"}
            self._engine("key", name=parts[1])
            return 200, {"sent": parts[1]}
        if head == "seek" and len(parts) == 1 and method == "POST":
            args = _seek_args(body)
            if args is None:
                return 400, {"error": "send {\"to\": seconds} or {\"by\": seconds}"}
            r = self._engine("seek", **args)
            return 200, {"to": r.get("to")}
        if head == "pause" and len(parts) == 1 and method == "POST":
            on = body.get("on") if isinstance(body, dict) else None
            if on is not None and not isinstance(on, bool):
                return 400, {"error": "on must be true or false"}
            r = self._engine("pause", **({} if on is None else {"on": on}))
            return 200, {"paused": r.get("paused")}
        if head == "compare" and parts[1:] == ["hold"] and method == "POST":
            r = self._engine("compare_hold")
            return 200, {"compare": r.get("compare")}
        if head == "room" and self.room:
            if len(parts) == 1 and method == "GET":
                out = dict(self.room.snapshot(), config=self.room.config(), events=rm.EVENTS)
                out["automation"] = self.automation.info() if self.automation else {"running": False}
                return 200, out
            if len(parts) == 1 and method == "POST":
                cfg = self.room.set_config(body)
                logs.get("room").info("room configuration saved (%d triggers)", len(cfg["triggers"]))
                if self.automation:
                    self.automation.apply(cfg["automation"])
                return 200, {"config": cfg, "automation": self.automation.info() if self.automation else {}}
            if len(parts) == 3 and parts[1] == "test" and method == "POST":
                if not parts[2].isdigit():
                    return 400, {"error": "trigger number expected"}
                err = self.room.test(int(parts[2]))
                return 200, {"error": err}
        if head == "projector" and method == "POST":
            mem = body.get("memory", 0) if isinstance(body, dict) else 0
            if not isinstance(mem, int) or not 0 <= mem <= 10:
                return 400, {"error": "memory must be 0 to 10"}
            pm = body.get("picture_mode", "") if isinstance(body, dict) else ""
            if not isinstance(pm, str) or len(pm) > 8:
                return 400, {"error": "picture_mode must be a short code"}
            r = self._engine("projector", memory=mem, picture_mode=pm)
            r.pop("ok", None)
            return 200, r
        if head == "debug" and len(parts) == 2 and method == "POST" and parts[1] in DEBUG_CMDS:
            args = body if isinstance(body, dict) else {}
            r = self._engine(parts[1], **args)
            r.pop("ok", None)
            return 200, r
        return 404, {"error": "not found"}


def make_handler(api):
    class Handler(BaseHTTPRequestHandler):
        server_version = "kestrel-ui"

        def log_message(self, fmt, *args):  # quiet: the UI polls several times a second
            pass

        def _send(self, code, payload, ctype="application/json", headers=()):
            data = payload if isinstance(payload, bytes) else json.dumps(payload).encode()
            self.send_response(code)
            for k, v in headers:
                self.send_header(k, v)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)

        def _api(self, method):
            body = None
            n = int(self.headers.get("Content-Length") or 0)
            # LUT uploads are raw files and can be several megabytes.
            raw = method == "POST" and urlparse(self.path).path.startswith("/api/luts/")
            if n:
                if n > (MAX_BYTES if raw else 1 << 20):
                    return self._send(413, {"error": "request too large"})
                data = self.rfile.read(n)
                if raw:
                    body = data
                else:
                    try:
                        body = json.loads(data)
                    except ValueError:
                        return self._send(400, {"error": "invalid JSON"})
            u = urlparse(self.path)
            if u.path == "/api/auth" or u.path.startswith("/api/auth/"):
                return self._auth(method, u.path, body)
            if not api.auth.request_ok(self.headers, self.client_address[0]):
                if api.auth.blocked(self.client_address[0]):
                    return self._send(429, {"error": "too many wrong passwords: wait a minute"})
                return self._send(401, {"error": "sign in needed", "auth": True})
            if method == "GET" and u.path == "/api/logs/download":
                name = time.strftime("kestrel-logs-%Y%m%d-%H%M.txt")
                return self._send(200, api.logs_text().encode(), "text/plain; charset=utf-8",
                                  [("Content-Disposition", f'attachment; filename="{name}"')])
            try:
                if method == "POST" and u.path == "/api/compare/capture":
                    name, png = api.capture_compare()
                    return self._send(200, png, "image/png",
                                      [("Content-Disposition", f'attachment; filename="{name}"')])
                code, out = api.handle(method, u.path, body, parse_qs(u.query))
            except EngineError as e:
                code, out = 503, {"error": str(e)}
            except (ValueError, OSError) as e:
                code, out = 400, {"error": str(e)}
            except Exception as e:  # a bug: answer, and leave a trace in the log
                log.exception("%s %s failed", method, u.path)
                code, out = 500, {"error": f"internal error ({e.__class__.__name__}); details in the log"}
            self._send(code, out)

        def _auth(self, method, path, body):
            auth, addr = api.auth, self.client_address[0]
            body = body if isinstance(body, dict) else {}
            secure = (self.headers.get("X-Forwarded-Proto") or "") == "https"
            if path == "/api/auth" and method == "GET":
                return self._send(200, {"required": auth.required, "signed_in": auth.request_ok(self.headers, addr)})
            if path == "/api/auth/login" and method == "POST":
                if auth.blocked(addr):
                    return self._send(429, {"error": "too many wrong passwords: wait a minute"})
                if not auth.attempt(addr, body.get("password")):
                    return self._send(401, {"error": "wrong password"})
                hdr = [("Set-Cookie", auth.cookie(auth.new_session(), secure))] if auth.required else []
                return self._send(200, {"signed_in": True}, headers=hdr)
            if path == "/api/auth/logout" and method == "POST":
                logs.get("auth").debug("browser at %s signed out", addr)
                return self._send(200, {"signed_in": False}, headers=[("Set-Cookie", auth.clear_cookie())])
            if path == "/api/auth/password" and method == "POST":
                if auth.required:
                    if not auth.request_ok(self.headers, addr):
                        return self._send(401, {"error": "sign in needed", "auth": True})
                    if auth.blocked(addr):
                        return self._send(429, {"error": "too many wrong passwords: wait a minute"})
                    if not auth.attempt(addr, body.get("current")):
                        return self._send(401, {"error": "the current password is wrong"})
                new = body.get("new") or ""
                if not isinstance(new, str):
                    return self._send(400, {"error": "the new password must be text"})
                try:
                    auth.set_password(new)
                except ValueError as e:
                    return self._send(400, {"error": str(e)})
                # This browser stays signed in; every other session ends.
                hdr = [("Set-Cookie", auth.cookie(auth.new_session(), secure) if auth.required else auth.clear_cookie())]
                return self._send(200, {"required": auth.required, "signed_in": True}, headers=hdr)
            return self._send(404, {"error": "not found"})

        def _static(self):
            path = urlparse(self.path).path
            if path == "/":
                path = "/index.html"
            full = os.path.realpath(os.path.join(WEB_DIR, path.lstrip("/")))
            if not full.startswith(os.path.realpath(WEB_DIR) + os.sep) or not os.path.isfile(full):
                return self._send(404, {"error": "not found"})
            ctype = mimetypes.guess_type(full)[0] or "application/octet-stream"
            with open(full, "rb") as f:
                self._send(200, f.read(), ctype)

        def do_GET(self):
            if self.path.startswith("/api/"):
                return self._api("GET")
            return self._static()

        def do_POST(self):
            if self.path.startswith("/api/"):
                return self._api("POST")
            self._send(405, {"error": "method not allowed"})

        def do_DELETE(self):
            if self.path.startswith("/api/"):
                return self._api("DELETE")
            self._send(405, {"error": "method not allowed"})

    return Handler


def _daily_backups(api, every_s=3600):
    while True:
        try:
            name = api.backup_if_due()
            if name:
                logs.get("backup").info("daily backup %s made", name)
        except (EngineError, ValueError, OSError) as e:
            logs.get("backup").warning("daily backup skipped: %s", e)
        time.sleep(every_s)


class AutomationService:
    """Runs the automation server and restarts it when its settings change."""

    def __init__(self, room, bind, auth=None):
        self.room, self.bind, self.auth = room, bind, auth
        self.srv, self.port, self.error = None, 0, ""
        self.lock = threading.Lock()

    def apply(self, a):
        with self.lock:
            want = a["port"] if a["enabled"] else 0
            if self.srv and self.port == want:
                return
            if self.srv:
                self.srv.shutdown()
                self.srv.server_close()
                self.srv, self.port = None, 0
            self.error = ""
            if want:
                try:
                    self.srv, self.port = rm.start_automation_server(self.room, self.bind, want, self.auth), want
                    logs.get("automation").info("listening on port %d", want)
                except OSError as e:
                    self.error = f"port {want}: {e.strerror or e}"
                    logs.get("automation").error("not started: %s", self.error)

    def info(self):
        return {"running": self.srv is not None, "port": self.port, "error": self.error,
                "clients": len(self.room.listeners)}


def serve(socket_path, bind, port, profiles_dir, luts_dir="/var/lib/kestrel/luts",
          state_dir="/var/lib/kestrel"):
    profiles = Profiles(profiles_dir)
    auth = Auth(os.path.join(state_dir, "auth.json"))
    # The room watcher has its own connection, so polling never waits on the web UI.
    room = rm.Room(os.path.join(state_dir, "room.json"), EngineClient(socket_path), profiles)
    automation = AutomationService(room, bind, auth)
    automation.apply(room.config()["automation"])
    threading.Thread(target=room.watch, daemon=True).start()
    # Daily log files: their own engine connection, like the room watcher.
    daily = archive.DailyLogs(state_dir, EngineClient(socket_path))
    threading.Thread(target=daily.run, daemon=True).start()
    load = Load()
    load.start()
    system = System()
    shares = sh.Shares(state_dir, system)
    # Kodi's sources: again its own engine connection.
    watcher = EngineClient(socket_path)
    threading.Thread(target=sh.Kodi(shares, system, lambda: watcher.call("status")["status"]["playback"]).watch,
                     daemon=True).start()
    api = Api(EngineClient(socket_path), profiles, Luts(luts_dir), bk.Store(state_dir, profiles, room=room),
              room, automation, auth, daily, RemoteDebug(state_dir), load, system, shares)
    threading.Thread(target=_daily_backups, args=(api,), daemon=True).start()
    httpd = ThreadingHTTPServer((bind, port), make_handler(api))
    log.info("web UI on http://%s:%d/ (engine: %s)", bind, port, socket_path)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    return httpd
