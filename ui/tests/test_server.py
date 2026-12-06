# SPDX-License-Identifier: GPL-3.0-or-later
"""kestrel-ui tests against a fake engine on a temporary Unix socket."""

import json
import os
import socket
import sys
import tempfile
import threading
import unittest
import urllib.request
from http.server import ThreadingHTTPServer

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from kestrel_ui.engine_client import EngineClient  # noqa: E402
from kestrel_ui.png import encode_rgb  # noqa: E402
from kestrel_ui.luts import Luts  # noqa: E402
from kestrel_ui.profiles import Profiles  # noqa: E402
from kestrel_ui.server import Api, make_handler  # noqa: E402


class FakeEngine:
    """Speaks the control protocol with a tiny in-memory state."""

    def __init__(self, path):
        self.settings = {"tonemap": {"brightness": 0.0, "curve": "spline"}, "input": {"source": "file"}}
        self.calls = []
        self.srv = socket.socket(socket.AF_UNIX)
        self.srv.bind(path)
        self.srv.listen(4)
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while True:
            try:
                c, _ = self.srv.accept()
            except OSError:
                return
            threading.Thread(target=self._client, args=(c,), daemon=True).start()

    def _client(self, c):
        buf = b""
        while True:
            d = c.recv(65536)
            if not d:
                return
            buf += d
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                req = json.loads(line)
                self.calls.append(req)
                c.sendall((json.dumps(self.reply(req)) + "\n").encode())

    def reply(self, req):
        cmd = req["cmd"]
        if cmd == "status":
            return {"ok": True, "status": {"counters": {"presented": 1}}}
        if cmd == "get_settings":
            return {"ok": True, "settings": self.settings}
        if cmd == "set_settings":
            for k, v in req["patch"].items():
                self.settings.setdefault(k, {}).update(v)
            return {"ok": True, "settings": self.settings}
        if cmd == "scopes":
            return {"ok": True, "curve": {"in_nits": [1], "out_nits": [1]},
                    "preview": {"width": 2, "height": 1, "rgb": [255, 0, 0, 0, 255, 0]}}
        if cmd == "key":
            return {"ok": True}
        if cmd == "projector":
            return {"ok": True, "memory": req.get("memory", 0), "error": ""}
        if cmd in ("bypass", "trace", "tap", "freeze", "step", "save"):
            return {"ok": True}
        return {"ok": False, "error": "unknown command"}


class ServerTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        sock = os.path.join(self.tmp.name, "k.sock")
        self.engine = FakeEngine(sock)
        api = Api(EngineClient(sock), Profiles(os.path.join(self.tmp.name, "profiles")),
                  Luts(os.path.join(self.tmp.name, "luts")))
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(api))
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()
        self.base = f"http://127.0.0.1:{self.httpd.server_address[1]}"

    def tearDown(self):
        self.httpd.shutdown()
        self.httpd.server_close()
        self.engine.srv.close()
        self.tmp.cleanup()

    def req(self, path, method="GET", body=None):
        data = json.dumps(body).encode() if body is not None else None
        r = urllib.request.Request(self.base + path, data=data, method=method,
                                   headers={"Content-Type": "application/json"} if data else {})
        try:
            with urllib.request.urlopen(r) as resp:
                return resp.status, json.loads(resp.read())
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read())

    def test_status_and_settings_patch(self):
        self.assertEqual(self.req("/api/status")[1]["counters"]["presented"], 1)
        code, s = self.req("/api/settings", "POST", {"tonemap": {"brightness": 0.5}})
        self.assertEqual(code, 200)
        self.assertEqual(s["tonemap"]["brightness"], 0.5)

    def test_scopes_preview_is_png(self):
        _, s = self.req("/api/scopes")
        self.assertTrue(s["preview"]["src"].startswith("data:image/png;base64,"))

    def test_profiles_round_trip_excludes_box_settings(self):
        self.assertEqual(self.req("/api/profiles/Film", "POST")[0], 200)
        self.assertEqual(self.req("/api/profiles")[1]["profiles"], ["Film"])
        self.req("/api/profiles/Film/load", "POST")
        patch = self.engine.calls[-1]["patch"]
        self.assertIn("tonemap", patch)
        self.assertNotIn("input", patch)  # profiles never change the input
        self.assertEqual(self.req("/api/profiles/Film", "DELETE")[0], 200)

    def test_profiles_keep_geometry_but_not_the_alignment_pattern(self):
        self.req("/api/settings", "POST", {"geometry": {"barrel": 0.1, "pattern": "grid", "pattern_focus": 3}})
        self.req("/api/profiles/Scope", "POST")
        self.req("/api/profiles/Scope/load", "POST")
        geo = self.engine.calls[-1]["patch"]["geometry"]
        self.assertEqual(geo["barrel"], 0.1)
        self.assertNotIn("pattern", geo)
        self.assertNotIn("pattern_focus", geo)
        self.req("/api/profiles/Scope", "DELETE")

    def test_projector_recall_validated_and_forwarded(self):
        code, _ = self.req("/api/projector", "POST", {"memory": 3})
        self.assertEqual(code, 200)
        self.assertEqual(self.engine.calls[-1]["cmd"], "projector")
        self.assertEqual(self.engine.calls[-1]["memory"], 3)
        self.assertEqual(self.req("/api/projector", "POST", {"memory": 42})[0], 400)
        self.assertEqual(self.req("/api/projector", "POST", {"memory": "1"})[0], 400)

    def raw(self, path, data, method="POST"):
        r = urllib.request.Request(self.base + path, data=data, method=method)
        try:
            with urllib.request.urlopen(r) as resp:
                return resp.status, json.loads(resp.read())
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read())

    def test_lut_upload_list_delete(self):
        lines = ["# made by a test", "TITLE \"identity\"", "LUT_3D_SIZE 2"]
        for b in (0, 1):
            for g in (0, 1):
                for r in (0, 1):
                    lines.append(f"{r}.0 {g}.0 {b}.0")
        code, out = self.raw("/api/luts/Projector%20SDR", "\n".join(lines).encode())
        self.assertEqual(code, 200)
        self.assertEqual(out["name"], "Projector SDR.cube")
        self.assertEqual(out["points"], 2)
        code, out = self.req("/api/luts")
        self.assertEqual([l["name"] for l in out["luts"]], ["Projector SDR.cube"])
        self.assertTrue(out["luts"][0]["path"].endswith("/Projector SDR.cube"))
        self.assertEqual(self.req("/api/luts/Projector%20SDR.cube", "DELETE")[0], 200)
        self.assertEqual(self.req("/api/luts")[1]["luts"], [])

    def test_lut_upload_rejects_bad_files_and_names(self):
        self.assertEqual(self.raw("/api/luts/x", b"LUT_3D_SIZE 2\n0 0 0\n")[0], 400)   # too few entries
        self.assertEqual(self.raw("/api/luts/x", b"LUT_1D_SIZE 4\n0 0 0\n")[0], 400)   # 1D
        self.assertEqual(self.raw("/api/luts/..%2Fevil", b"LUT_3D_SIZE 2\n")[0], 400)

    def test_remote_keys_whitelisted(self):
        self.assertEqual(self.req("/api/key/menu", "POST")[0], 200)
        self.assertEqual(self.engine.calls[-1], {"cmd": "key", "name": "menu"})
        self.assertEqual(self.req("/api/key/reboot", "POST")[0], 400)

    def test_profiles_never_keep_track_numbers(self):
        self.req("/api/settings", "POST", {"subtitles": {"track": 4, "scale": 1.2}, "audio": {"track": 2}})
        self.req("/api/profiles/T", "POST")
        self.req("/api/profiles/T/load", "POST")
        patch = self.engine.calls[-1]["patch"]
        self.assertNotIn("track", patch["subtitles"])
        self.assertEqual(patch["subtitles"]["scale"], 1.2)
        self.assertNotIn("track", patch["audio"])
        self.req("/api/profiles/T", "DELETE")

    def test_bad_profile_name_rejected(self):
        self.assertEqual(self.req("/api/profiles/..%2Fetc", "POST")[0], 400)

    def test_debug_commands_only_whitelisted(self):
        self.assertEqual(self.req("/api/debug/bypass", "POST", {"interp": True})[0], 200)
        self.assertEqual(self.req("/api/debug/stop", "POST", {})[0], 404)

    def test_engine_down_gives_503(self):
        self.engine.srv.close()
        os.unlink(os.path.join(self.tmp.name, "k.sock"))
        self.assertEqual(self.req("/api/status")[0], 503)


class PngTest(unittest.TestCase):
    def test_signature_and_size_check(self):
        png = encode_rgb(1, 1, [1, 2, 3])
        self.assertTrue(png.startswith(b"\x89PNG"))
        with self.assertRaises(ValueError):
            encode_rgb(2, 2, [0] * 3)


if __name__ == "__main__":
    unittest.main()
