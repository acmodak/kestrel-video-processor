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
    POST /api/key/<name>        remote key: menu | info | up | down | left | right | ok | back
    GET  /api/luts              calibration LUTs on the box
    POST /api/luts/<name>       upload a .cube (raw body, up to 64 MB)
    DELETE /api/luts/<name>

Standard library only, so it runs on a minimal system.
"""

import base64
import json
import mimetypes
import os
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, unquote, urlparse

from . import backups as bk
from .auth import Auth
from . import room as rm
from .engine_client import EngineClient, EngineError
from .luts import MAX_BYTES, Luts
from .png import encode_rgb
from .profiles import Profiles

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
KEYS = {"menu", "info", "up", "down", "left", "right", "ok", "back"}


class Api:
    def __init__(self, engine, profiles, luts=None, store=None, room=None, automation=None, auth=None):
        self.engine = engine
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
            out["base_differs"] = bk.diff(bk.for_restore(r["settings"]), bk.for_restore(self.store.base()))
        return out

    def _engine(self, cmd, **args):
        r = self.engine.call(cmd, **args)
        if not r.get("ok"):
            raise ValueError(r.get("error", "engine error"))
        return r

    def handle(self, method, path, body, query=None):
        query = query or {}
        parts = [unquote(p) for p in path.strip("/").split("/")[1:]]  # drop "api"
        if not parts:
            return 404, {"error": "not found"}
        head = parts[0]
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
                return 200, self._engine("set_settings", patch=body)["settings"]
        if method == "GET" and head == "schema":
            return 200, self._engine("schema")["schema"]
        if method == "POST" and head == "save":
            self._engine("save")
            return 200, {"saved": True}
        if method == "POST" and head == "revert":
            return 200, self._engine("revert")["settings"]
        if method == "GET" and head == "layers":
            return 200, self._layers()
        if head == "base" and self.store:
            if len(parts) == 1 and method == "POST":
                self.store.set_base(self._engine("get_settings")["settings"])
                return 200, self._layers()
            if len(parts) == 2 and parts[1] == "restore" and method == "POST":
                base = self.store.base()
                if base is None:
                    return 404, {"error": "no base settings yet"}
                return 200, self._engine("set_settings", patch=bk.for_restore(base))["settings"]
            if len(parts) == 1 and method == "DELETE":
                self.store.clear_base()
                return 200, self._layers()
        if head == "backups" and self.store:
            if len(parts) == 1 and method == "GET":
                return 200, {"backups": self.store.list()}
            if len(parts) == 1 and method == "POST":
                name = self.store.backup(self._engine("get_saved")["settings"], force=True)
                return 200, {"backup": name}
            if len(parts) == 2 and parts[1] == "import" and method == "POST":
                return 200, {"backup": self.store.import_bundle(body)}
            if len(parts) == 2 and method == "GET":
                return 200, self.store.read(parts[1])
            if len(parts) == 3 and parts[2] == "restore" and method == "POST":
                patch = self.store.restore(parts[1])
                if self.automation and self.room:
                    self.automation.apply(self.room.config()["automation"])
                return 200, self._engine("set_settings", patch=patch)["settings"]
            if len(parts) == 2 and method == "DELETE":
                self.store.delete(parts[1])
                return 200, {"deleted": parts[1]}
        if head == "profiles":
            if len(parts) == 1 and method == "GET":
                return 200, {"profiles": self.profiles.list()}
            if len(parts) == 2 and method == "POST":
                self.profiles.save(parts[1], self._engine("get_settings")["settings"])
                return 200, {"saved": parts[1]}
            if len(parts) == 3 and parts[2] == "load" and method == "POST":
                patch = self.profiles.load(parts[1])
                return 200, self._engine("set_settings", patch=patch)["settings"]
            if len(parts) == 2 and method == "DELETE":
                self.profiles.delete(parts[1])
                return 200, {"deleted": parts[1]}
        if head == "luts" and self.luts:
            if len(parts) == 1 and method == "GET":
                return 200, {"dir": self.luts.dir, "luts": self.luts.list()}
            if len(parts) == 2 and method == "POST":
                if not isinstance(body, (bytes, bytearray)):
                    return 400, {"error": "send the .cube file as the request body"}
                return 200, self.luts.save(parts[1], bytes(body))
            if len(parts) == 2 and method == "DELETE":
                self.luts.delete(parts[1])
                return 200, {"deleted": parts[1]}
        if head == "key" and len(parts) == 2 and method == "POST":
            if parts[1] not in KEYS:
                return 400, {"error": "unknown key"}
            self._engine("key", name=parts[1])
            return 200, {"sent": parts[1]}
        if head == "room" and self.room:
            if len(parts) == 1 and method == "GET":
                out = dict(self.room.snapshot(), config=self.room.config(), events=rm.EVENTS)
                out["automation"] = self.automation.info() if self.automation else {"running": False}
                return 200, out
            if len(parts) == 1 and method == "POST":
                cfg = self.room.set_config(body)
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
            try:
                code, out = api.handle(method, u.path, body, parse_qs(u.query))
            except EngineError as e:
                code, out = 503, {"error": str(e)}
            except (ValueError, OSError) as e:
                code, out = 400, {"error": str(e)}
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
                print(f"kestrel-ui: backup {name}", flush=True)
        except (EngineError, ValueError, OSError) as e:
            print(f"kestrel-ui: backup skipped: {e}", flush=True)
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
                    print(f"kestrel-ui: automation on port {want}", flush=True)
                except OSError as e:
                    self.error = f"port {want}: {e.strerror or e}"
                    print(f"kestrel-ui: automation not started: {self.error}", flush=True)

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
    api = Api(EngineClient(socket_path), profiles, Luts(luts_dir), bk.Store(state_dir, profiles, room=room),
              room, automation, auth)
    threading.Thread(target=_daily_backups, args=(api,), daemon=True).start()
    httpd = ThreadingHTTPServer((bind, port), make_handler(api))
    print(f"kestrel-ui on http://{bind}:{port}/ (engine: {socket_path})", flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    return httpd
