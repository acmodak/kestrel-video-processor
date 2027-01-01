# SPDX-License-Identifier: GPL-3.0-or-later
"""Kestrel's real automation server with a stand-in for the picture engine,
for the Home Assistant and Control4 tests."""

import os
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "ui"))

from kestrel_ui import room as rm  # noqa: E402
from kestrel_ui.auth import Auth  # noqa: E402
from kestrel_ui.engine_client import EngineError  # noqa: E402
from kestrel_ui.profiles import Profiles  # noqa: E402


class Engine:
    """Answers like kestreld, as far as the automation server asks."""

    def __init__(self):
        self.down = False
        self.calls = []
        self.settings = {
            "tonemap": {"brightness": 0.0},
            "display": {"output": "hdr10"},
            "interp": {"enabled": False},
            "aspect": {"lock": "auto", "lock_ratio": 2.39},
            "input": {
                "source": "file",
                "selected": "in01",
                "virtual_inputs": {"in01": {"name": "Kodi"}, "in02": {"name": "Apple TV"}},
            },
        }
        self.status = {
            "source": {"hdr": True, "width": 3840, "height": 2160, "fps": 23.976, "signal": "",
                       "mastering_nits": 1000.0, "max_cll": 1200.0, "max_fall": 300.0},
            "output": {"width": 3840, "height": 2160, "refresh": 59.94},
            "delay": {"total_ms": 84.2},
            "aspect": {"ratio": 2.39, "detected": 2.39, "lock": "auto"},
            "playback": {"state": "playing", "position": 61.0, "duration": 7200.0,
                         "path": "/mnt/films/Some Film.mkv"},
            "game_mode": False,
            "virtual_input": {"id": "in01", "name": "Kodi"},
        }

    def call(self, cmd, **kw):
        if self.down:
            raise EngineError("engine not reachable")
        self.calls.append((cmd, kw))
        if cmd == "set_settings":
            for section, values in kw["patch"].items():
                self.settings.setdefault(section, {}).update(values)
            self.status["aspect"]["lock"] = self.settings["aspect"]["lock"]
            sel = self.settings["input"]["selected"]
            self.status["virtual_input"] = {
                "id": sel, "name": self.settings["input"]["virtual_inputs"][sel]["name"]}
        elif cmd == "pause":
            self.status["playback"]["state"] = "paused" if kw["on"] else "playing"
        elif cmd == "seek":
            pb = self.status["playback"]
            pb["position"] = kw["to"] if "to" in kw else max(0.0, pb["position"] + kw["by"])
            return {"ok": True, "to": pb["position"]}
        return {"ok": True, "settings": self.settings, "status": self.status, "error": ""}


class Box:
    def __init__(self, folder):
        self.engine = Engine()
        profiles = Profiles(os.path.join(folder, "profiles"))
        profiles.save("Film", {"tonemap": {"brightness": 0.4}})
        profiles.save("Bright room", {"tonemap": {"brightness": 1.0}})
        self.auth = Auth(os.path.join(folder, "auth.json"))
        self.room = rm.Room(os.path.join(folder, "room.json"), self.engine, profiles)
        self.room.set_config({"aspect_hold": 0})
        self.port = 0
        self.srv = None
        self.start()
        self.observe()

    def start(self):
        self.srv = rm.start_automation_server(self.room, "127.0.0.1", self.port, self.auth)
        self.port = self.srv.server_address[1]

    def observe(self):
        """What the server's own watching thread does four times a second."""
        self.room.observe(self.engine.status, self.engine.settings)

    def stop(self):
        self.srv.shutdown()
        self.srv.server_close()
