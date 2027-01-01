# SPDX-License-Identifier: GPL-3.0-or-later
"""Room control: events, triggers, actions and the automation protocol."""

import json
import os
import socket
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from kestrel_ui import room as rm  # noqa: E402
from kestrel_ui.engine_client import EngineError  # noqa: E402
from kestrel_ui.profiles import Profiles  # noqa: E402


class FakeEngine:
    def __init__(self):
        self.settings = {"tonemap": {"brightness": 0.0}, "input": {"source": "file", "pattern": "black_clipping"}}
        self.calls = []
        self.path = ""     # the film playing
        self.down = False  # as while the engine restarts

    def call(self, cmd, **kw):
        if self.down:
            raise EngineError("engine not reachable")
        self.calls.append(dict(kw, cmd=cmd))
        if cmd == "get_settings":
            return {"ok": True, "settings": self.settings}
        if cmd == "set_settings":
            def merge(a, b):
                for k, v in b.items():
                    if isinstance(v, dict) and isinstance(a.get(k), dict):
                        merge(a[k], v)
                    else:
                        a[k] = v
            merge(self.settings, kw["patch"])
            if self.settings["input"].get("pattern") not in ("black_clipping", "framing"):
                self.settings["input"]["pattern"] = "black_clipping"  # as the engine sanitises
            return {"ok": True, "settings": self.settings}
        if cmd == "status":
            st = status(ratio=2.39)
            st["playback"]["path"] = self.path
            return {"ok": True, "status": st}
        if cmd == "seek":
            return {"ok": True, "to": kw["to"] if "to" in kw else 100.0 + kw["by"]}
        if cmd == "projector":
            return {"ok": True, "memory": kw.get("memory", 0), "error": ""}
        return {"ok": True}


def status(hdr=False, ratio=1.78, play="playing", game=False):
    return {"source": {"hdr": hdr, "width": 3840, "height": 2160, "fps": 23.976},
            "aspect": {"ratio": ratio}, "playback": {"state": play}, "game_mode": game}


class Clock:
    def __init__(self):
        self.t = 100.0

    def __call__(self):
        return self.t


class HelpersTest(unittest.TestCase):
    def test_unescape_and_fill(self):
        self.assertEqual(rm.unescape(r"PWON\r"), b"PWON\r")
        self.assertEqual(rm.unescape(r"\x21\x89\x01x\\n"), b"\x21\x89\x01x\\n")
        self.assertEqual(rm.fill("ratio {ratio} {nope}", {"ratio": "2.39"}), "ratio 2.39 {nope}")
        self.assertEqual([rm.aspect_band(r) for r in (1.78, 2.0, 2.39, 0)], ["narrow", "medium", "wide", ""])

    def test_validate(self):
        ok = rm.validate({"triggers": [{"on": "aspect", "is": "wide",
                                        "action": {"type": "tcp", "host": " 10.0.0.5 ", "port": 23, "data": "x"}}]})
        self.assertEqual(ok["triggers"][0]["action"]["host"], "10.0.0.5")
        self.assertEqual(ok["automation"], {"enabled": True, "port": 44077})
        bad = [
            {"triggers": [{"on": "moon", "action": {"type": "tcp", "host": "a", "port": 1}}]},
            {"triggers": [{"on": "hdr", "is": "dolby", "action": {"type": "tcp", "host": "a", "port": 1}}]},
            {"triggers": [{"on": "hdr", "action": {"type": "ssh"}}]},
            {"triggers": [{"on": "hdr", "action": {"type": "http", "url": "file:///etc/passwd"}}]},
            {"triggers": [{"on": "hdr", "action": {"type": "udp", "host": "a", "port": 70000}}]},
            {"automation": {"port": 80}},
        ]
        for b in bad:
            with self.assertRaises(ValueError, msg=json.dumps(b)):
                rm.validate(b)


class EventsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.sent = []
        self.clock = Clock()
        self.room = rm.Room(os.path.join(self.tmp.name, "room.json"), FakeEngine(),
                            runner=lambda a, st: self.sent.append((rm.fill(a["data"], st), dict(st))) or "",
                            clock=self.clock)

    def tearDown(self):
        self.tmp.cleanup()

    def wait_sent(self, n):
        for _ in range(100):
            if len(self.sent) >= n:
                return
            time.sleep(0.01)

    def test_events_and_aspect_hold(self):
        ev = self.room.observe(status(), {"input": {"source": "file"}})
        self.assertIn(("hdr", "sdr"), ev)
        self.assertIn(("playback", "playing"), ev)
        self.assertIn(("input", "file"), ev)
        self.assertNotIn("aspect", dict(ev))  # not held long enough yet
        self.clock.t += 1
        self.assertEqual(self.room.observe(status()), [])
        self.clock.t += 1.5
        self.assertEqual(self.room.observe(status()), [("aspect", "narrow")])
        # A short wide moment does not count; a lasting one does.
        self.clock.t += 0.5
        self.room.observe(status(ratio=2.39))
        self.clock.t += 0.5
        self.room.observe(status(ratio=1.78))
        self.clock.t += 3
        self.assertEqual(self.room.observe(status(ratio=1.78)), [])
        self.room.observe(status(ratio=2.39))
        self.clock.t += 2.1
        self.assertEqual(self.room.observe(status(ratio=2.39, hdr=True)), [("hdr", "hdr"), ("aspect", "wide")])

    def test_aspect_hold_setting(self):
        self.assertEqual(rm.validate({})["aspect_hold"], 2.0)  # a file from before the setting
        for bad in (-1, 11, "2", True):
            with self.assertRaises(ValueError):
                rm.validate({"aspect_hold": bad})
        self.room.set_config({"aspect_hold": 5, "triggers": []})
        self.room.observe(status(ratio=2.39))
        self.clock.t += 4.5
        self.assertEqual(self.room.observe(status(ratio=2.39)), [])
        self.clock.t += 1
        self.assertEqual(self.room.observe(status(ratio=2.39)), [("aspect", "wide")])

    def test_locked_ratio_reaches_number_triggers_only(self):
        self.room.set_config({"triggers": [
            {"on": "aspect", "is": "narrow", "action": {"type": "tcp", "host": "h", "port": 1, "data": "FLAT"}},
            {"on": "aspect", "action": {"type": "tcp", "host": "h", "port": 1, "data": "MASK {ratio}"}},
        ]})

        def locked(ratio, lock="ratio"):
            st = status(ratio=ratio)
            st["aspect"]["lock"] = lock
            return st
        self.room.observe(status())
        self.clock.t += 3
        self.room.observe(status())
        self.wait_sent(2)
        self.assertEqual(sorted(d for d, _ in self.sent), ["FLAT", "MASK 1.78"])
        # 1.78 -> locked to 1.85: the same kind of shape, another number.
        self.room.observe(locked(1.85))
        self.clock.t += 3
        self.assertEqual(self.room.observe(locked(1.85)), [("aspect", "narrow")])
        self.assertEqual(self.room.observe(locked(1.85)), [])  # once
        self.wait_sent(3)
        # Let go again.
        self.room.observe(locked(1.78, "auto"))
        self.clock.t += 3
        self.room.observe(locked(1.78, "auto"))
        self.wait_sent(4)
        time.sleep(0.05)
        self.assertEqual([d for d, _ in self.sent][2:], ["MASK 1.85", "MASK 1.78"])

    def test_triggers_fire_on_their_value_with_fields(self):
        self.room.set_config({"triggers": [
            {"on": "aspect", "is": "wide", "action": {"type": "tcp", "host": "h", "port": 1, "data": "SCOPE {ratio}"}},
            {"on": "hdr", "action": {"type": "tcp", "host": "h", "port": 1, "data": "any {hdr}"}},
            {"on": "hdr", "is": "hdr", "enabled": False, "action": {"type": "tcp", "host": "h", "port": 1, "data": "off"}},
        ]})
        self.room.observe(status(ratio=2.39))
        self.clock.t += 2.5
        self.room.observe(status(ratio=2.39))
        self.wait_sent(2)
        got = sorted(d for d, _ in self.sent)
        self.assertEqual(got, ["SCOPE 2.39", "any sdr"])  # fields filled when sent
        self.assertEqual(self.room.test(1), "")
        with self.assertRaises(ValueError):
            self.room.test(9)

    def test_config_survives_a_restart(self):
        self.room.set_config({"automation": {"enabled": False, "port": 45000}, "triggers": []})
        again = rm.Room(self.room.path, FakeEngine())
        self.assertEqual(again.config()["automation"], {"enabled": False, "port": 45000})


class ActionsTest(unittest.TestCase):
    def test_tcp_udp_http(self):
        got = {}
        # TCP
        srv = socket.socket()
        srv.bind(("127.0.0.1", 0))
        srv.listen(1)

        def tcp():
            c, _ = srv.accept()
            got["tcp"] = c.recv(100)
            c.close()
        th = threading.Thread(target=tcp)
        th.start()
        err = rm.run_action({"type": "tcp", "host": "127.0.0.1", "port": srv.getsockname()[1],
                             "data": r"MASK {ratio}\r"}, {"ratio": "2.39"})
        th.join(2)
        srv.close()
        self.assertEqual(err, "")
        self.assertEqual(got["tcp"], b"MASK 2.39\r")
        # UDP
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        u.bind(("127.0.0.1", 0))
        u.settimeout(2)
        self.assertEqual(rm.run_action({"type": "udp", "host": "127.0.0.1", "port": u.getsockname()[1],
                                        "data": r"\x01\x02"}, {}), "")
        self.assertEqual(u.recv(10), b"\x01\x02")
        u.close()

        # HTTP
        class H(BaseHTTPRequestHandler):
            def do_POST(self):
                got["http"] = (self.path, self.rfile.read(int(self.headers["Content-Length"])))
                self.send_response(204)
                self.end_headers()

            def log_message(self, *a):
                pass
        hs = HTTPServer(("127.0.0.1", 0), H)
        threading.Thread(target=hs.handle_request).start()
        url = f"http://127.0.0.1:{hs.server_address[1]}/scene?hdr={{hdr}}"
        self.assertEqual(rm.run_action({"type": "http", "url": url, "method": "POST", "body": '{"a":"{hdr}"}'},
                                       {"hdr": "hdr"}), "")
        hs.server_close()
        self.assertEqual(got["http"], ("/scene?hdr=hdr", b'{"a":"hdr"}'))
        # Nothing listening: an error, not an exception. (A port bound and closed
        # again, not port 1: something on kestrel2 accepts connections there.)
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            free_port = probe.getsockname()[1]
        self.assertNotEqual(rm.run_action({"type": "tcp", "host": "127.0.0.1", "port": free_port, "data": "x"}, {}, 0.5), "")


class AutomationTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.engine = FakeEngine()
        prof = Profiles(os.path.join(self.tmp.name, "p"))
        prof.save("Film", {"tonemap": {"brightness": 0.4}})
        self.room = rm.Room(os.path.join(self.tmp.name, "room.json"), self.engine, prof)
        self.srv = rm.start_automation_server(self.room, "127.0.0.1", 0)
        self.c = socket.create_connection(self.srv.server_address, timeout=3)
        self.f = self.c.makefile("rw", newline="\r\n")
        self.assertEqual(self.read(), "OK Kestrel ready")

    def tearDown(self):
        self.c.close()
        self.srv.shutdown()
        self.srv.server_close()
        self.tmp.cleanup()

    def read(self):
        return self.f.readline().strip()

    def ask(self, line):
        self.f.write(line + "\r\n")
        self.f.flush()
        return self.read()

    def test_commands(self):
        self.assertTrue(self.ask("HELLO").startswith("OK Kestrel "))
        self.assertEqual(self.ask("key menu"), "OK")
        self.assertEqual(self.engine.calls[-1], {"cmd": "key", "name": "menu"})
        self.assertEqual(self.ask("KEY osd"), "OK")
        self.assertEqual(self.engine.calls[-1], {"cmd": "key", "name": "osd"})
        self.assertTrue(self.ask("KEY reboot").startswith("ERROR"))
        self.assertEqual(self.ask("SET tonemap.brightness 0.5"), "OK 0.5")
        self.assertEqual(self.ask("GET tonemap.brightness"), "OK 0.5")
        self.assertTrue(self.ask("GET nope.nothing").startswith("ERROR"))
        self.assertEqual(self.ask("PROFILE Film"), "OK")
        self.assertEqual(self.engine.settings["tonemap"]["brightness"], 0.4)
        self.assertEqual(self.ask("PATTERN framing"), "OK")
        self.assertEqual(self.engine.settings["input"], {"source": "patterns", "pattern": "framing"})
        self.assertTrue(self.ask("PATTERN nonsense").startswith("ERROR"))
        self.assertEqual(self.ask("PATTERN OFF"), "OK")
        self.assertEqual(self.engine.settings["input"]["source"], "file")  # back to what it was
        self.assertEqual(self.ask("LENS 3"), "OK")
        self.assertTrue(self.ask("LENS 30").startswith("ERROR"))
        self.assertEqual(self.ask("PICTUREMODE 0C"), "OK")
        self.assertEqual(self.engine.calls[-1], {"cmd": "projector", "picture_mode": "0C"})
        self.assertEqual(self.ask("ASPECT 2.39"), "OK ratio 2.39")
        self.assertEqual(self.engine.settings["aspect"], {"lock": "ratio", "lock_ratio": 2.39})
        self.assertEqual(self.ask("aspect 1.85:1"), "OK ratio 1.85")
        self.assertEqual(self.ask("ASPECT WIDEN"), "OK widen")
        self.assertEqual(self.ask("ASPECT AUTO"), "OK auto")
        self.assertEqual(self.ask("ASPECT"), "OK auto 2.39")
        for bad in ("9", "nan", "scope"):
            self.assertTrue(self.ask("ASPECT " + bad).startswith("ERROR"))
        self.assertEqual(self.ask("PAUSE"), "OK")
        self.assertEqual(self.engine.calls[-1], {"cmd": "pause", "on": True})
        self.assertTrue(self.ask("FLY").startswith("ERROR unknown command"))
        self.assertTrue(self.ask("STATUS").startswith("OK hdr="))

    def test_stop_and_seek_need_a_film(self):
        for cmd in ("STOP", "SEEK +30"):
            self.assertEqual(self.ask(cmd), "ERROR no film is playing")  # an HDMI source stays on
        self.assertEqual(self.ask("TITLE"), "OK -")
        self.engine.path = "/mnt/films/Some Film (2019).mkv"
        self.assertEqual(self.ask("TITLE"), "OK Some Film (2019)")
        self.assertEqual(self.ask("SEEK +30"), "OK 130.0")
        self.assertEqual(self.engine.calls[-1], {"cmd": "seek", "by": 30.0})
        self.assertEqual(self.ask("SEEK -10"), "OK 90.0")
        self.assertEqual(self.ask("SEEK 600"), "OK 600.0")
        self.assertEqual(self.engine.calls[-1], {"cmd": "seek", "to": 600.0})
        for bad in ("SEEK", "SEEK nan", "SEEK 1e9", "SEEK soon"):
            self.assertTrue(self.ask(bad).startswith("ERROR SEEK"), bad)
        self.assertEqual(self.ask("STOP"), "OK")
        self.assertEqual(self.engine.calls[-1], {"cmd": "home"})  # not "stop": that ends the engine

    def test_lasting_ratio_is_pushed(self):
        got = []
        clock = Clock()
        room = rm.Room(os.path.join(self.tmp.name, "r2.json"), self.engine, clock=clock)
        room.listeners.append(lambda name, value, state: got.append(value) if name == "ratio" else None)
        for ratio, dt in ((1.78, 0), (1.78, 2.5), (1.85, 1), (1.78, 1), (1.78, 2.5), (1.85, 1), (1.851, 2.5), (1.845, 5)):
            clock.t += dt
            room.observe(status(ratio=ratio))
        self.assertEqual(got, ["-", "1.78", "1.85"])

    def test_info(self):
        self.engine.settings.update(display={"output": "hdr10"}, interp={"enabled": True})
        info = dict(kv.split("=") for kv in self.ask("INFO")[3:].split())
        self.assertEqual(info["out_mode"], "hdr10")
        self.assertEqual(info["motion"], "on")
        self.assertEqual(info["ratio"], "2.39")
        self.assertEqual(info["max_cll"], "-")

    def test_message(self):
        self.assertEqual(self.ask("MESSAGE Front door"), "OK")
        self.assertEqual(self.engine.calls[-1], {"cmd": "message", "text": "Front door", "seconds": 5.0})
        self.assertEqual(self.ask("MESSAGE level=45 seconds=2 color=#ff8000 at=top opacity=50 Volume 45\\nDenon"), "OK")
        self.assertEqual(self.engine.calls[-1], {"cmd": "message", "text": "Volume 45\nDenon", "seconds": 2.0,
                                                 "color": "ff8000", "top": True, "opacity": 0.5, "level": 0.45})
        self.assertEqual(self.ask("MESSAGE"), "OK")  # takes it away
        self.assertEqual(self.engine.calls[-1]["text"], "")
        for bad in ("seconds=0 x", "seconds=nan x", "level=101 x", "color=red x", "at=left x", "x" * 500):
            self.assertTrue(self.ask("MESSAGE " + bad).startswith("ERROR"), bad)

    def test_adjust(self):
        v = self.engine.settings["tonemap"]["brightness"]
        self.assertEqual(self.ask("ADJUST tonemap.brightness -0.1"), f"OK {round(v - 0.1, 4)}")
        for bad in ("ADJUST", "ADJUST tonemap.brightness", "ADJUST input.source 1", "ADJUST tonemap.brightness x"):
            self.assertTrue(self.ask(bad).startswith("ERROR"), bad)

    def test_next_input(self):
        self.assertTrue(self.ask("INPUT NEXT").startswith("ERROR"))
        self.engine.settings["input"]["virtual_inputs"] = {"in01": {"name": "Apple TV"}, "in02": {"name": "Console"}}
        self.engine.settings["input"]["selected"] = "in02"
        self.assertEqual(self.ask("INPUT NEXT"), "OK Apple TV")
        self.assertEqual(self.ask("INPUT PREVIOUS"), "OK Console")

    def test_lists(self):
        self.assertEqual(self.ask("PROFILES"), "OK Film")
        self.assertEqual(self.ask("INPUTS"), "OK")
        self.engine.settings["input"]["virtual_inputs"] = {"in01": {"name": "Apple TV"}, "in02": {"name": "Console"}}
        self.assertEqual(self.ask("INPUTS"), "OK Apple TV\tConsole")

    def test_engine_restart_keeps_the_connection(self):
        self.engine.down = True
        self.assertEqual(self.ask("INPUT"), "ERROR engine not reachable")
        self.engine.down = False
        self.assertEqual(self.ask("INPUT"), "OK -")

    def test_input_name_title_and_lock_are_pushed(self):
        st = status()
        self.room.observe(st, {"input": {"source": "decklink"}})
        lines = {self.read() for _ in range(5 + len(rm.PUSHED) - 1)}
        self.assertLessEqual({"EVENT input_name -", "EVENT title -", "EVENT lock auto"}, lines)
        # Another source on the same port: no "input" event, so the name has to tell.
        st["virtual_input"] = {"id": "in01", "name": "Apple TV"}
        st["aspect"] = {"ratio": 2.39, "lock": "ratio"}
        self.room.observe(st)
        self.assertEqual({self.read(), self.read()}, {"EVENT input_name Apple TV", "EVENT lock ratio 2.39"})
        self.room.observe(st)
        self.assertEqual(self.ask("HELLO").split()[0], "OK")  # nothing pushed twice

    def test_a_client_that_stops_reading_is_dropped(self):
        t0 = time.monotonic()
        for i in range(200000):
            self.room._push("title", "x" * 200 + str(i), {})
            if not self.room.listeners:
                break
        else:
            self.fail("still connected")
        self.assertLess(time.monotonic() - t0, 30)
        t0 = time.monotonic()
        self.room._push("title", "after", {})
        self.assertLess(time.monotonic() - t0, 1)  # no longer held up

    def test_events_are_pushed(self):
        self.room.observe(status(hdr=True), {"input": {"source": "file"}})
        lines = {self.read() for _ in range(5 + len(rm.PUSHED) - 1)}
        self.assertIn("EVENT hdr hdr", lines)
        self.assertIn("EVENT playback playing", lines)
        self.assertIn("EVENT input file", lines)
        self.assertIn("EVENT game off", lines)


class InputCommand(unittest.TestCase):
    def test_choose_by_name(self):
        with tempfile.TemporaryDirectory() as d:
            e = FakeEngine()
            room = rm.Room(os.path.join(d, "room.json"), e)
            self.assertEqual(room.command("INPUT"), "OK -")
            self.assertIn("there are: none", room.command("INPUT Apple TV"))
            e.settings["input"]["virtual_inputs"] = {"in01": {"name": "Apple TV"}, "in02": {"name": "Console"}}
            self.assertEqual(room.command("INPUT apple tv"), "OK")
            self.assertEqual(e.settings["input"]["selected"], "in01")
            self.assertEqual(room.command("INPUT"), "OK Apple TV")
            self.assertEqual(room.command("INPUT in02"), "OK")
            self.assertEqual(e.settings["input"]["selected"], "in02")
            self.assertTrue(room.command("INPUT DVD").startswith("ERROR no such input; there are: Apple TV, Console"))


if __name__ == "__main__":
    unittest.main()
