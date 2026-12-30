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

from kestrel_ui import backups as bk  # noqa: E402
from kestrel_ui import room as rm  # noqa: E402
from kestrel_ui.engine_client import EngineClient  # noqa: E402
from kestrel_ui.png import encode_rgb  # noqa: E402
from kestrel_ui.luts import Luts  # noqa: E402
from kestrel_ui.profiles import Profiles  # noqa: E402
from kestrel_ui.server import Api, make_handler  # noqa: E402


class FakeEngine:
    """Speaks the control protocol with a tiny in-memory state."""

    def __init__(self, path):
        self.settings = {"tonemap": {"brightness": 0.0, "curve": "spline"}, "input": {"source": "file"}}
        self.saved = json.loads(json.dumps(self.settings))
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
            return {"ok": True, "settings": self.settings, "unsaved": self.settings != self.saved}
        if cmd == "get_saved":
            return {"ok": True, "settings": self.saved}
        if cmd == "revert":
            self.settings = json.loads(json.dumps(self.saved))
            return {"ok": True, "settings": self.settings, "unsaved": False}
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
            return {"ok": True, "memory": req.get("memory", 0), "picture_mode": req.get("picture_mode", ""), "error": ""}
        if cmd == "save":
            self.saved = json.loads(json.dumps(self.settings))
            return {"ok": True}
        if cmd == "log":
            lines = [{"seq": 1, "time": 1765100000.0, "level": "info", "module": "engine", "message": "started"},
                     {"seq": 2, "time": 1765100001.0, "level": "warn", "module": "flow", "message": "flow late"}]
            return {"ok": True, "lines": [x for x in lines if x["seq"] > req.get("after", 0)], "last": 2,
                    "level": "info"}
        if cmd in ("bypass", "trace", "tap", "freeze", "step"):
            return {"ok": True}
        return {"ok": False, "error": "unknown command"}


class ServerTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        sock = os.path.join(self.tmp.name, "k.sock")
        self.engine = FakeEngine(sock)
        profiles = Profiles(os.path.join(self.tmp.name, "profiles"))
        self.room = rm.Room(os.path.join(self.tmp.name, "state", "room.json"), EngineClient(sock), profiles,
                            runner=lambda a, st: "connection refused")
        self.store = bk.Store(os.path.join(self.tmp.name, "state"), profiles, room=self.room)
        api = Api(EngineClient(sock), profiles, Luts(os.path.join(self.tmp.name, "luts")), self.store, self.room)
        self.api = api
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

    def test_scopes_waveform_choices_forwarded(self):
        self.req("/api/scopes?waveform=parade&scale=display&colour=1")
        c = self.engine.calls[-1]
        self.assertEqual((c["waveform"], c["scale"], c["colour"]), ("parade", "display", True))
        self.req("/api/scopes?waveform=evil&scale=x")
        c = self.engine.calls[-1]
        self.assertEqual((c["waveform"], c["scale"], c["colour"]), ("max", "source", False))

    def test_scopes_preview_is_an_image(self):
        _, s = self.req("/api/scopes?preview=640")
        self.assertRegex(s["preview"]["src"], r"^data:image/(png|jpeg);base64,")
        self.assertEqual(self.engine.calls[-1]["preview_width"], 640)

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
        self.assertEqual(self.req("/api/key/osd", "POST")[0], 200)  # Kestrel's menu over Kodi's
        self.assertEqual(self.engine.calls[-1], {"cmd": "key", "name": "osd"})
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

    def test_profiles_never_keep_a_comparison(self):
        self.req("/api/settings", "POST", {"compare": {"mode": "held", "split": 0.3}, "look": {"contrast": 0.2}})
        self.req("/api/profiles/C", "POST")
        self.req("/api/profiles/C/load", "POST")
        patch = self.engine.calls[-1]["patch"]
        self.assertNotIn("compare", patch)
        self.assertEqual(patch["look"]["contrast"], 0.2)
        self.req("/api/profiles/C", "DELETE")

    def test_bad_profile_name_rejected(self):
        self.assertEqual(self.req("/api/profiles/..%2Fetc", "POST")[0], 400)

    def test_debug_commands_only_whitelisted(self):
        self.assertEqual(self.req("/api/debug/bypass", "POST", {"interp": True})[0], 200)
        self.assertEqual(self.req("/api/debug/stop", "POST", {})[0], 404)

    def test_unsaved_and_revert(self):
        self.assertFalse(self.req("/api/layers")[1]["unsaved"])
        self.req("/api/settings", "POST", {"tonemap": {"brightness": 0.7}})
        self.assertTrue(self.req("/api/layers")[1]["unsaved"])
        code, s = self.req("/api/revert", "POST")
        self.assertEqual(code, 200)
        self.assertEqual(s["tonemap"]["brightness"], 0.0)
        self.assertFalse(self.req("/api/layers")[1]["unsaved"])

    def test_base_set_compare_restore(self):
        self.assertEqual(self.req("/api/base/restore", "POST")[0], 404)
        self.req("/api/settings", "POST", {"tonemap": {"brightness": 0.4}, "geometry": {"barrel": 0.1, "pattern": "grid"}})
        _, layers = self.req("/api/base", "POST")
        self.assertTrue(layers["base"])
        self.assertEqual(layers["base_differs"], [])
        self.assertNotIn("pattern", self.store.base()["geometry"])  # live-only, never kept
        self.req("/api/settings", "POST", {"tonemap": {"brightness": 1.0}, "input": {"source": "decklink"}})
        self.assertEqual(self.req("/api/layers")[1]["base_differs"], ["tonemap.brightness"])  # input ignored
        self.req("/api/base/restore", "POST")
        patch = self.engine.calls[-1]["patch"]
        self.assertEqual(patch["tonemap"]["brightness"], 0.4)
        self.assertNotIn("input", patch)  # restoring never switches what is playing
        self.assertEqual(self.req("/api/base", "DELETE")[1]["base"], False)

    def test_backup_restore_and_import(self):
        self.req("/api/settings", "POST", {"tonemap": {"brightness": 0.3}})
        self.req("/api/save", "POST")
        self.req("/api/profiles/Film", "POST")
        self.req("/api/base", "POST")
        _, r = self.req("/api/backups", "POST")
        name = r["backup"]
        self.assertTrue(name.startswith("kestrel-"))
        _, bundle = self.req("/api/backups/" + name)
        self.assertEqual(bundle["settings"]["tonemap"]["brightness"], 0.3)
        self.assertIn("Film", bundle["profiles"])
        # Lose everything, then restore.
        self.req("/api/profiles/Film", "DELETE")
        self.req("/api/base", "DELETE")
        self.req("/api/settings", "POST", {"tonemap": {"brightness": -1.0}})
        self.assertEqual(self.req(f"/api/backups/{name}/restore", "POST")[0], 200)
        self.assertEqual(self.engine.calls[-1]["patch"]["tonemap"]["brightness"], 0.3)
        self.assertEqual(self.req("/api/profiles")[1]["profiles"], ["Film"])
        self.assertTrue(self.req("/api/layers")[1]["base"])
        # Upload to another box.
        code, r = self.req("/api/backups/import", "POST", bundle)
        self.assertEqual(code, 200)
        self.assertEqual(len(self.req("/api/backups")[1]["backups"]), 2)
        self.assertEqual(self.req("/api/backups/import", "POST", {"hello": 1})[0], 400)
        self.assertEqual(self.req("/api/backups/..%2Fbase", "GET")[0], 400)
        self.assertEqual(self.req(f"/api/backups/{name}", "DELETE")[0], 200)

    def test_backups_and_base_are_about_the_shared_settings(self):
        # With a virtual input in use, "settings" has its values, "shared" not.
        vi = {"in01": {"name": "Apple TV", "port": "decklink:0", "settings": {"tonemap": {"brightness": 0.5}}}}
        doc = {"tonemap": {"brightness": 0.0}, "input": {"source": "decklink", "virtual_inputs": vi, "selected": "in01"}}
        calls = []

        class Engine:
            def call(self, cmd, **kw):
                calls.append((cmd, kw))
                if cmd == "get_saved":
                    return {"ok": True, "settings": doc}
                return {"ok": True, "settings": dict(doc, tonemap={"brightness": 0.5}), "shared": doc}

        with tempfile.TemporaryDirectory() as d:
            profiles = Profiles(os.path.join(d, "p"))
            api = Api(Engine(), profiles, store=bk.Store(d, profiles))
            api.handle("POST", "/api/base", None)
            self.assertEqual(api.store.base()["tonemap"]["brightness"], 0.0)
            self.assertEqual(api.handle("GET", "/api/layers", None)[1]["base_differs"], [])
            api.handle("POST", "/api/base/restore", None)
            self.assertEqual(calls[-1], ("set_settings", {"patch": {"tonemap": {"brightness": 0.0}}, "shared": True}))
            name = api.handle("POST", "/api/backups", None)[1]["backup"]
            api.handle("POST", f"/api/backups/{name}/restore", None)
            # The inputs come back; what is being watched is left alone.
            self.assertEqual(calls[-1], ("set_settings", {"patch": {"tonemap": {"brightness": 0.0},
                                                                    "input": {"virtual_inputs": vi}}, "shared": True}))

    def test_daily_backup_only_when_due_and_changed(self):
        self.assertIsNotNone(self.api.backup_if_due())
        self.assertIsNone(self.api.backup_if_due())        # not due yet
        self.assertIsNone(self.store.backup(self.engine.saved))  # due or not: nothing changed

    def test_room_config_test_and_backup(self):
        _, r = self.req("/api/room")
        self.assertEqual(r["config"]["triggers"], [])
        self.assertIn("aspect", r["events"])
        trig = {"name": "Masking", "on": "aspect", "is": "wide",
                "action": {"type": "tcp", "host": "10.0.0.9", "port": 23, "data": "SCOPE\\r"}}
        code, r = self.req("/api/room", "POST", {"triggers": [trig]})
        self.assertEqual(code, 200)
        self.assertEqual(r["config"]["triggers"][0]["name"], "Masking")
        self.assertEqual(self.req("/api/room", "POST", {"triggers": [{"on": "moon"}]})[0], 400)
        self.assertEqual(self.req("/api/room/test/0", "POST")[1], {"error": "connection refused"})
        self.assertEqual(self.req("/api/room")[1]["results"]["0"]["error"], "connection refused")
        # Room set-up goes into backups and comes back with them.
        name = self.req("/api/backups", "POST")[1]["backup"]
        self.req("/api/room", "POST", {"triggers": []})
        self.req(f"/api/backups/{name}/restore", "POST")
        self.assertEqual(len(self.req("/api/room")[1]["config"]["triggers"]), 1)

    def test_projector_picture_mode_forwarded(self):
        self.assertEqual(self.req("/api/projector", "POST", {"picture_mode": "0C"})[1]["picture_mode"], "0C")
        self.assertEqual(self.req("/api/projector", "POST", {"picture_mode": 12})[0], 400)

    def test_engine_down_gives_503(self):
        self.engine.srv.close()
        os.unlink(os.path.join(self.tmp.name, "k.sock"))
        self.assertEqual(self.req("/api/status")[0], 503)


class BackupStoreTest(unittest.TestCase):
    def test_keeps_the_newest_and_diffs(self):
        import datetime
        with tempfile.TemporaryDirectory() as d:
            t = [datetime.datetime(2026, 1, 1, 12, 0, 0)]
            store = bk.Store(d, Profiles(os.path.join(d, "p")), keep=3, clock=lambda: t[0])
            for i in range(5):
                t[0] += datetime.timedelta(days=1)
                store.backup({"tonemap": {"brightness": i * 0.1}})
            names = [b["name"] for b in store.list()]
            self.assertEqual(len(names), 3)
            self.assertEqual(names[0], "kestrel-20260106-120000")
        self.assertEqual(bk.diff({"a": {"b": 1, "c": 2}}, {"a": {"b": 1, "c": 3}, "d": 0}), ["a.c", "d"])


class PngTest(unittest.TestCase):
    def test_signature_and_size_check(self):
        png = encode_rgb(1, 1, [1, 2, 3])
        self.assertTrue(png.startswith(b"\x89PNG"))
        with self.assertRaises(ValueError):
            encode_rgb(2, 2, [0] * 3)


if __name__ == "__main__":
    unittest.main()
