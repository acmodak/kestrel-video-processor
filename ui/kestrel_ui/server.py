# SPDX-License-Identifier: GPL-3.0-or-later
"""HTTP server: the web UI plus a REST API in front of kestreld's control socket.

    GET  /api/status            live state (signal, counters, tone, aspect, timings)
    GET  /api/scopes            tone curve, waveform, preview (PNG data URL)
    GET  /api/settings          current settings
    POST /api/settings          JSON patch, applied live
    GET  /api/schema            ranges and choices for every setting
    POST /api/save              write settings to the engine's config file
    GET  /api/profiles          list
    POST /api/profiles/<name>   save current settings as <name>
    POST /api/profiles/<name>/load
    DELETE /api/profiles/<name>
    POST /api/debug/<cmd>       bypass | trace | tap | freeze | step  (JSON body = arguments)
    POST /api/projector         {"memory": n}: recall lens memory n now (testing the set-up)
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
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote, urlparse

from .engine_client import EngineClient, EngineError
from .luts import MAX_BYTES, Luts
from .png import encode_rgb
from .profiles import Profiles

WEB_DIR = os.path.join(os.path.dirname(__file__), "web")
DEBUG_CMDS = {"bypass", "trace", "tap", "freeze", "step"}
KEYS = {"menu", "info", "up", "down", "left", "right", "ok", "back"}


class Api:
    def __init__(self, engine, profiles, luts=None):
        self.engine = engine
        self.profiles = profiles
        self.luts = luts

    def _engine(self, cmd, **args):
        r = self.engine.call(cmd, **args)
        if not r.get("ok"):
            raise ValueError(r.get("error", "engine error"))
        return r

    def handle(self, method, path, body):
        parts = [unquote(p) for p in path.strip("/").split("/")[1:]]  # drop "api"
        if not parts:
            return 404, {"error": "not found"}
        head = parts[0]
        if method == "GET" and head == "status":
            return 200, self._engine("status")["status"]
        if method == "GET" and head == "scopes":
            r = self._engine("scopes", preview_width=320)
            p = r.pop("preview", None)
            r.pop("ok", None)
            if p:
                png = encode_rgb(p["width"], p["height"], p["rgb"])
                r["preview"] = {"width": p["width"], "height": p["height"],
                                "src": "data:image/png;base64," + base64.b64encode(png).decode()}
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
        if head == "projector" and method == "POST":
            mem = body.get("memory", 0) if isinstance(body, dict) else 0
            if not isinstance(mem, int) or not 0 <= mem <= 10:
                return 400, {"error": "memory must be 0 to 10"}
            r = self._engine("projector", memory=mem)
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

        def _send(self, code, payload, ctype="application/json"):
            data = payload if isinstance(payload, bytes) else json.dumps(payload).encode()
            self.send_response(code)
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
            try:
                code, out = api.handle(method, urlparse(self.path).path, body)
            except EngineError as e:
                code, out = 503, {"error": str(e)}
            except (ValueError, OSError) as e:
                code, out = 400, {"error": str(e)}
            self._send(code, out)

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


def serve(socket_path, bind, port, profiles_dir, luts_dir="/var/lib/kestrel/luts"):
    api = Api(EngineClient(socket_path), Profiles(profiles_dir), Luts(luts_dir))
    httpd = ThreadingHTTPServer((bind, port), make_handler(api))
    print(f"kestrel-ui on http://{bind}:{port}/ (engine: {socket_path})", flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    return httpd
