# SPDX-License-Identifier: GPL-3.0-or-later
"""The Control4 driver in LuaJIT, with a stand-in for Director, connected to
Kestrel's real automation server (only the picture engine is a stand-in)."""

import json
import os
import pathlib
import re
import socket
import sys
import tempfile
import time
import unittest
import xml.etree.ElementTree as ET
import zipfile

from lupa.luajit21 import LuaRuntime

HERE = pathlib.Path(__file__).resolve().parents[1]
ROOT = HERE.parents[1]
sys.path[:0] = [str(HERE), str(ROOT / "ui"), str(ROOT / "integrations/home_assistant/tests")]

from build import build  # noqa: E402
from fake_box import Box  # noqa: E402

XML = ET.parse(HERE / "driver.xml").getroot()


class Director:
    """The parts of C4: that the driver uses. It raises on names the driver's
    XML does not declare, which a real controller would silently ignore."""

    def __init__(self, port, password=""):
        self.port = port
        self.sock = None
        self.timers, self.events, self.notes, self.sent = [], [], [], []
        self.vars, self.printed = {}, []
        self.known_events = {e.findtext("name") for e in XML.iter("event")}
        self.props = {p.findtext("name"): p.findtext("default") or "" for p in XML.iter("property")}
        self.props["Password"] = password
        self.lua = LuaRuntime(unpack_returned_tuples=True, encoding="latin-1")
        g = self.lua.globals()
        g.Properties = self.lua.table_from(self.props)
        g.Variables = self.lua.table()
        self.lists, self.listening, self.room, self.switch = {}, set(), {1011: "30", 1018: "0"}, []
        self.writable = set()
        g.print = lambda *a: self.printed.append(" ".join(map(str, a)))
        g.py = self
        self.lua.execute("""
            C4 = {}
            for _, n in ipairs({"AddVariable", "SetVariable", "FireEvent", "UpdateProperty", "SendToProxy",
                                "UpdatePropertyList", "RoomGetId",
                                "RegisterVariableListener", "UnregisterVariableListener",
                                "SendToNetwork", "NetConnect", "NetDisconnect", "SetTimer"}) do
              C4[n] = function(self, ...) return py[n](...) end
            end""")
        self.lua.execute((HERE / "driver.lua").read_text())
        self.g = g
        g.OnDriverInit()
        g.OnDriverLateInit()

    # what the driver calls
    def AddVariable(self, name, value, kind, readonly, hidden):
        assert name not in self.vars
        assert kind in ("BOOL", "STRING", "NUMBER", "FLOAT")
        self.vars[name] = self.g_vars()[name] = value
        if not readonly:
            self.writable.add(name)

    def SetVariable(self, name, value):
        assert name in self.vars, name
        assert isinstance(value, str)
        if self.kinds_checked(name, value):
            self.vars[name] = self.g_vars()[name] = value

    def g_vars(self):
        return self.lua.globals().Variables

    def kinds_checked(self, name, value):
        if name in ("CONNECTED", "GAME_MODE", "SMOOTH_MOTION", "UNSAVED_CHANGES"):
            assert value in ("0", "1"), (name, value)
        return True

    def FireEvent(self, name):
        assert name in self.known_events, name
        self.events.append(name)

    def UpdateProperty(self, name, value):
        assert name in self.props, name
        self.props[name] = value
        self.g and self.g.Properties.__setitem__(name, value)

    g = None

    def SendToProxy(self, binding, name, params, kind):
        if binding == 5002:
            self.switch.append((name, params["INPUT"], params["OUTPUT"]))
        else:
            self.notes.append(name)

    def UpdatePropertyList(self, name, choices, value):
        assert name in self.props and value in choices.split(",")
        self.lists[name] = choices.split(",")
        self.UpdateProperty(name, value)

    def RoomGetId(self):
        return 7

    def RegisterVariableListener(self, device, variable):
        assert device == 7
        self.listening.add(variable)
        self.g.OnWatchedVariableChanged(7, variable, self.room[variable])

    def UnregisterVariableListener(self, device, variable):
        self.listening.discard(variable)

    def SendToNetwork(self, binding, port, data):
        assert (binding, port) == (6001, 44077)
        self.sent.append(data.strip())
        self.sock.sendall(data.encode("latin-1"))

    def NetConnect(self, binding, port):
        self.sock = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        self.sock.settimeout(0.05)
        self.g.OnConnectionStatusChanged(6001, 44077, "ONLINE")

    def NetDisconnect(self, binding, port):
        if self.sock:
            self.sock.close()
            self.sock = None
            self.g.OnConnectionStatusChanged(6001, 44077, "OFFLINE")

    def SetTimer(self, ms, fn, again):
        t = Timer(ms, fn, again)
        self.timers.append(t)
        return self.lua.table_from({"Cancel": lambda _self: setattr(t, "on", False)})

    # what the test does
    def pump(self, chunk=7):
        """Hand over what arrived, in pieces that do not end with the lines."""
        quiet = 0
        while self.sock and quiet < 3:
            try:
                data = self.sock.recv(chunk)
            except TimeoutError:
                quiet += 1
                continue
            if not data:
                self.sock = None
                self.g.OnConnectionStatusChanged(6001, 44077, "OFFLINE")
                return
            quiet = 0
            self.g.ReceivedFromNetwork(6001, 44077, data.decode("latin-1"))

    def fire(self, ms):
        for t in [t for t in self.timers if t.on and t.ms == ms]:
            t.on = t.again
            t.fn()

    def set_room(self, variable, value):
        self.room[variable] = value
        if variable in self.listening:
            self.g.OnWatchedVariableChanged(7, variable, value)

    def write(self, name, value):
        """Programming writes to one of the driver's variables."""
        assert name in self.writable, name
        if self.vars[name] != value:
            self.vars[name] = self.g_vars()[name] = value
            self.g.OnVariableChanged(name)

    def set_property(self, name, value):
        assert name in self.props, name
        self.props[name] = value
        self.g.Properties[name] = value
        self.g.OnPropertyChanged(name)

    def press(self, name):
        self.g.ReceivedFromProxy(5001, name, self.lua.table())

    def run(self, name, **params):
        self.g.ExecuteCommand(name, self.lua.table_from(params))
        self.pump()


class Timer:
    def __init__(self, ms, fn, again):
        self.ms, self.fn, self.again, self.on = ms, fn, again, True


class DriverTest(unittest.TestCase):
    password = ""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.box = Box(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)
        self.addCleanup(self.box.stop)

    def connect(self, password=""):
        d = Director(self.box.port, password)
        d.NetConnect(6001, 44077)
        d.pump()
        self.addCleanup(lambda: d.sock and d.sock.close())
        return d

    def keys(self):
        return [kw["name"] for cmd, kw in self.box.engine.calls if cmd == "key"]

    def test_state_after_connecting(self):
        d = self.connect()
        self.assertEqual(d.props["Connection"], "Connected")
        self.assertRegex(d.props["Kestrel Version"], r"^\d+\.\d+")
        self.assertEqual({k: v for k, v in d.vars.items() if k in list(d.vars)[:10]}, {
            "CONNECTED": "1", "PLAYBACK": "playing", "CONTENT": "hdr", "FILM_SHAPE": "wide",
            "FILM_RATIO": "2.39", "INPUT_NAME": "Kodi", "INPUT_TYPE": "file", "GAME_MODE": "0",
            "TITLE": "Some Film", "SHAPE_LOCK": "auto"})
        self.assertEqual(d.events, ["Connected"])  # finding out is no reason to run programming
        self.assertEqual(d.notes, ["PLAY"])
        self.assertEqual(list(d.g.GetCommandParamList("Select Input", "Input").values()), ["Kodi", "Apple TV"])
        self.assertEqual(list(d.g.GetCommandParamList("Load Profile", "Profile").values()), ["Bright room", "Film"])

    def test_signal_details(self):
        d = self.connect()
        v = d.vars
        self.assertEqual((v["SOURCE_RESOLUTION"], v["SOURCE_RATE"], v["HDR_MAX_CLL"], v["HDR_MASTERING_NITS"]),
                         ("3840x2160", "23.976", "1200", "1000"))
        self.assertEqual((v["OUTPUT_RESOLUTION"], v["OUTPUT_RATE"], v["OUTPUT_MODE"]), ("3840x2160", "59.940", "hdr10"))
        self.assertEqual((v["FILM_RATIO_X100"], v["DETECTED_RATIO"], v["PICTURE_DELAY_MS"]), ("239", "2.39", "84"))
        self.assertEqual((v["SMOOTH_MOTION"], v["MINUTES_LEFT"]), ("0", "119"))
        d.events.clear()
        st, cfg = self.box.engine.status, self.box.engine.settings
        st["source"].update(width=1920, height=1080, fps=59.94, signal="locked")
        st["output"]["refresh"] = 60.0
        cfg["interp"]["enabled"] = True
        self.box.observe()
        d.pump()
        self.assertLessEqual({"Source Format Changed", "Output Format Changed"}, set(d.events))
        self.assertEqual(d.events.count("Source Format Changed"), 1)  # size and rate together
        self.assertEqual((v["SOURCE_RESOLUTION"], v["OUTPUT_RATE"], v["SMOOTH_MOTION"]), ("1920x1080", "60.000", "1"))
        st["source"]["signal"] = "none"
        self.box.observe()
        d.pump()
        self.assertEqual(d.events[-1], "Signal Lost")

    def test_exact_ratio(self):
        d = self.connect()
        st = self.box.engine.status
        seen = []
        for ratio in (1.78, 1.85, 1.86, 2.40, 2.35, 2.0):
            d.events.clear()
            st["aspect"]["ratio"] = ratio
            self.box.observe()  # aspect_hold is 0 here: seen once, counted the next time
            self.box.observe()
            d.pump()
            seen.append([e for e in d.events if e.startswith("Ratio")])
        self.assertEqual(seen, [["Ratio 1.78"], ["Ratio 1.85"], [], ["Ratio 2.35 to 2.40"], [], ["Ratio 2.00"]])

    def test_film_nearly_over(self):
        d = self.connect()
        pb = self.box.engine.status["playback"]
        for position, expected in ((6000, 0), (6950, 1), (6980, 1), (3000, 1), (6950, 2)):
            pb["position"] = position
            d.fire(30000)
            d.pump()
            self.assertEqual(d.events.count("Film Nearly Over"), expected, position)
        self.assertEqual(self.connect().events.count("Film Nearly Over"), 0)  # a restart near the end

    def messages(self):
        return [kw for cmd, kw in self.box.engine.calls if cmd == "message"]

    def test_messages(self):
        d = self.connect()
        d.run("Show Message", Text="Front door")
        self.assertEqual(self.messages()[-1], {"text": "Front door", "seconds": 5.0, "top": False, "opacity": 0.88,
                                               "color": "FFFFFF"})
        d.run("Show Message With Options", Text="Dinner", Color="Orange", Seconds="12", Position="Top")
        self.assertEqual(self.messages()[-1], {"text": "Dinner", "seconds": 12.0, "top": True, "opacity": 0.88,
                                               "color": "FF9040"})
        d.run("Show Two Lines", **{"Line 1": "Front door", "Line 2": "14:05"})
        self.assertEqual(self.messages()[-1]["text"], "Front door\n14:05")
        d.set_property("Message Color", "Custom")
        d.set_property("Custom Message Color", "#12ab34")
        d.run("Show Message", Text=("é" * 400).encode().decode("latin-1"))
        self.assertEqual(self.messages()[-1]["color"], "12ab34")
        self.assertEqual(set(self.messages()[-1]["text"]), {"é"})  # cut, but not inside a letter
        # As variables, the same text twice too.
        for _ in range(2):
            d.write("QUICK_MESSAGE", "Alarm")
        d.write("MESSAGE1", "one")
        d.write("MESSAGE2", "two")
        d.write("VOLUME_DISPLAY", "42")
        d.pump()
        self.assertEqual([m["text"] for m in self.messages()[-4:]], ["Alarm", "Alarm", "one\ntwo", "Volume 42"])
        d.run("Clear Message")
        self.assertEqual(self.messages()[-1]["text"], "")
        self.assertEqual(d.writable, {"QUICK_MESSAGE", "MESSAGE1", "MESSAGE2", "VOLUME_DISPLAY"})

    def test_room_volume_and_mute(self):
        d = self.connect()
        self.assertEqual(d.listening, set())  # off until wanted
        d.set_property("Show Room Volume", "On")
        d.set_property("Show Room Mute", "On")
        d.pump()
        self.assertEqual(self.messages(), [])  # nothing changed yet
        for v in range(31, 41):  # a held button
            d.set_room(1011, str(v))
        d.fire(150)
        d.pump()
        self.assertEqual([(m["text"], m["level"]) for m in self.messages()], [("Volume 40", 0.4)])
        d.set_room(1018, "1")
        d.fire(30000)  # still there as long as it is muted
        d.pump()
        self.assertEqual([m["text"] for m in self.messages()[1:]], ["Mute", "Mute"])
        d.set_room(1018, "0")
        d.fire(30000)
        d.pump()
        self.assertEqual([m["text"] for m in self.messages()[3:]], [""])
        d.set_property("Show Room Volume", "Off")
        d.set_room(1011, "50")
        d.fire(150)
        self.assertEqual(len(self.messages()), 4)

    def switch_to(self, d, binding):
        d.g.ReceivedFromProxy(5002, "SET_INPUT", d.lua.table_from({"INPUT": str(binding), "OUTPUT": "2001"}))
        d.pump()
        self.box.observe()
        d.pump()

    def test_hdmi_inputs(self):
        d = self.connect()
        self.assertEqual(d.props["Kestrel Inputs"], "1 Kodi; 2 Apple TV")
        self.assertEqual(d.switch, [("INPUT_OUTPUT_CHANGED", 1000, 2001), ("INPUT_OUTPUT_CHANGED", 3000, 4001)])
        self.switch_to(d, 1001)
        self.assertEqual(self.box.engine.settings["input"]["selected"], "in02")
        self.assertEqual(d.switch[-2][1], 1001)
        # Chosen by name: another socket for the same input.
        d.set_property("HDMI In 5", "Kodi")
        self.switch_to(d, 1004)
        self.assertEqual(self.box.engine.settings["input"]["selected"], "in01")
        n = len(d.sent)
        self.switch_to(d, 1006)  # nothing there
        self.assertEqual(len(d.sent), n)
        self.assertIn("no input 7", d.printed[-1])
        self.assertEqual(d.lists["HDMI In 1"][1:], ["Kodi", "Apple TV"])

    def test_input_chosen_before_kestrel_answers(self):
        d = Director(self.box.port)
        d.g.ReceivedFromProxy(5002, "SET_INPUT", d.lua.table_from({"INPUT": 1001}))
        d.NetConnect(6001, 44077)
        d.pump()
        self.addCleanup(lambda: d.sock and d.sock.close())
        self.assertEqual(self.box.engine.settings["input"]["selected"], "in02")

    def test_events(self):
        d = self.connect()
        d.events.clear()
        st = self.box.engine.status
        st["playback"]["state"] = "paused"
        st["source"]["hdr"] = False
        st["aspect"]["ratio"] = 1.78
        st["virtual_input"] = {"id": "in02", "name": "Apple TV"}
        self.box.engine.settings["input"]["selected"] = "in02"
        self.box.observe()
        d.pump()
        self.assertEqual(sorted(d.events), sorted(
            ["Paused", "SDR Content", "Shape Narrow", "Shape Or Ratio Changed", "Input Changed", "Ratio 1.78"]))
        self.assertEqual(d.vars["FILM_RATIO"], "1.78")
        self.assertEqual(d.notes[-1], "PAUSE")
        self.box.observe()
        d.fire(30000)  # the regular look finds nothing new
        n = len(d.events)
        d.pump()
        self.assertEqual(d.events[n:], [])

    def test_remote(self):
        d = self.connect()
        for b in ("UP", "ENTER", "CANCEL", "RECALL", "MENU", "INFO", "GUIDE"):
            d.press(b)
        d.pump()
        self.assertEqual(self.keys(), ["up", "ok", "back", "back", "menu", "info", "osd"])
        # Held: once at once, then again and again until let go.
        d.press("START_DOWN")
        d.fire(250)
        d.fire(250)
        d.press("STOP_DOWN")
        d.fire(250)
        d.pump()
        self.assertEqual(self.keys()[7:], ["down"] * 3)
        # A release that got lost ends by itself.
        d.press("START_LEFT")
        for _ in range(200):
            d.fire(250)
        d.pump()
        self.assertEqual(self.keys()[10:], ["left"] * 60)
        d.press("SKIP_FWD")
        d.press("PAUSE")
        d.pump()
        self.assertEqual(d.sent[-2:], ["SEEK +30", "PAUSE"])
        d.press("OFF")
        d.pump()
        self.assertEqual(self.box.engine.calls[-1], ("home", {}))

    def test_an_hdmi_source_is_left_alone(self):
        self.box.engine.settings["input"]["source"] = "decklink"
        self.box.observe()
        d = self.connect()
        n = len(d.sent)
        for b in ("PAUSE", "STOP", "OFF", "SKIP_FWD", "PLAY"):
            d.press(b)
        self.assertEqual(len(d.sent), n)

    def test_every_command_does_something(self):
        d = self.connect()
        args = {"Input": "Apple TV", "Profile": "Film", "Shape": "2.39", "State": "On", "Stops": "-0.5",
                "Memory": "3", "Code": "0C", "Command": "GET tonemap.brightness", "Setting": "tonemap.knee",
                "Value": "0.5"}
        first = ("Lock Shape", "Smooth Motion", "Tone Mapping Brightness", "Change Input", "Select Input")
        schema = json.loads((ROOT / "demo/data/schema.json").read_text())
        for c in XML.iter("command"):
            name = c.findtext("name")
            if not name:
                continue  # an action's <command>
            n = len(d.sent)
            # Every choice of a list, and both ends of a range.
            runs = [{}]
            for p in c.iter("param"):
                pn = p.findtext("name")
                items = [i.text for i in p.iter("item")]
                if p.findtext("minimum"):
                    items = [p.findtext("minimum"), p.findtext("maximum")]
                if name in first or not items:
                    items = [args.get(pn, "x")]
                runs = [dict(r, **{pn: i}) for r in runs for i in items]
            for params in runs:
                d.run(name, **params)
            self.assertEqual(len(d.sent), n + len(runs), name)
        # Only settings Kestrel has, with values it takes.
        for line in d.sent:
            if line.startswith("SET "):
                _, path, value = line.split(" ", 2)
                spec = schema[path]
                if spec["type"] == "choice":
                    self.assertIn(value, spec["options"], line)
                elif spec["type"] == "bool":
                    self.assertIn(value, ("true", "false"), line)
                else:
                    self.assertTrue(spec["min"] - 1e-6 <= float(value) <= spec["max"] + 1e-6, line)
            if line.startswith("PATTERN ") and line != "PATTERN off":
                self.assertIn(line.split()[1], schema["input.pattern"]["options"])
        self.assertEqual(self.box.engine.settings["interp"]["enabled"], True)
        self.assertEqual(self.box.engine.settings["aspect"]["lock_ratio"], 2.39)
        self.assertEqual(d.vars["SHAPE_LOCK"], "ratio 2.39")
        self.assertEqual([p for p in d.printed if "refused" in p], [])
        d.run("Lock Shape", Shape="Follow the film")
        self.assertEqual(d.vars["SHAPE_LOCK"], "auto")
        n = len(d.sent)
        d.run("Send Command", Command="HELLO\nREVERT")
        self.assertEqual(len(d.sent), n)
        names = {c.findtext("name") for c in XML.iter("command")} - {None}
        self.assertEqual(names, set(d.g.COMMANDS.keys()))
        self.assertEqual({a.findtext("command") for a in XML.iter("action")}, set(d.g.ACTIONS.keys()))

    def test_password(self):
        self.box.auth.set_password("right-one")
        d = self.connect()
        self.assertEqual(d.props["Connection"], "Kestrel asks for a password")
        d.fire(30000)
        d.press("UP")
        self.assertEqual(d.sent, ["STATUS"])
        d.g.Properties["Password"] = "wrong-one"
        d.g.OnPropertyChanged("Password")
        d.fire(1000)
        d.pump()
        self.assertIn("Not signed in", d.props["Connection"])
        d.fire(30000)
        self.assertEqual(d.sent.count("AUTH wrong-one"), 1)  # never again by itself
        d.g.Properties["Password"] = "right-one"
        d.g.OnPropertyChanged("Password")
        d.fire(1000)
        d.pump()
        self.assertEqual(d.props["Connection"], "Connected")
        self.assertFalse([p for p in d.printed if "-one" in p])
        # Changed on the box meanwhile.
        self.box.auth.set_password("newer-one")
        d.fire(30000)
        d.pump()
        self.assertEqual(d.props["Connection"], "Kestrel asks for a password")

    def test_connection_lost_and_back(self):
        d = self.connect()
        d.events.clear()
        d.NetDisconnect(6001, 44077)
        self.assertEqual((d.events, d.vars["CONNECTED"]), (["Connection Lost"], "0"))
        d.press("UP")  # nowhere to send it; not kept for later either
        self.box.engine.status["playback"]["state"] = "ended"
        self.box.observe()
        d.NetConnect(6001, 44077)
        d.pump()
        # Only what really changed meanwhile.
        self.assertEqual(d.events, ["Connection Lost", "Connected", "Film Ended"])
        self.assertEqual(self.keys(), [])

    def test_silent_connection_is_renewed(self):
        d = self.connect()
        for _ in range(3):  # no answer to any of these
            d.fire(30000)
        self.assertIsNone(d.sock)
        d.fire(1000)
        d.pump()
        self.assertEqual(d.props["Connection"], "Connected")

    def test_engine_restart(self):
        d = self.connect()
        self.box.engine.down = True
        d.fire(30000)
        d.pump()
        self.assertIn("picture engine", d.props["Connection"])
        self.box.engine.down = False
        d.fire(30000)
        d.pump()
        self.assertEqual(d.props["Connection"], "Connected")


class PackageTest(unittest.TestCase):
    def test_package(self):
        lua = (HERE / "driver.lua").read_text()
        self.assertEqual(re.search(r'DRIVER_VERSION = "(\d+)"', lua).group(1), XML.findtext("version"))
        with tempfile.TemporaryDirectory() as d:
            first = build(d).read_bytes()
            time.sleep(0.01)
            self.assertEqual(build(d).read_bytes(), first)
            with zipfile.ZipFile(os.path.join(d, "kestrel.c4z")) as z:
                names = set(z.namelist())
        named = {XML.findtext("small"), XML.findtext("large"),
                 XML.find("config/script").get("file"), XML.find("config/documentation").get("file")}
        for p in XML.iter("proxy"):
            named |= {p.get("small_image"), p.get("large_image")}
        self.assertLessEqual(named | {"driver.xml"}, names)
        ids = [c.findtext("id") for c in XML.iter("connection")]
        self.assertEqual(len(ids), len(set(ids)))


if __name__ == "__main__":
    unittest.main()
