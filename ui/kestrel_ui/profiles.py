# SPDX-License-Identifier: GPL-3.0-or-later
"""Profiles: named sets of settings, stored as JSON files."""

import json
import os
import re

_NAME = re.compile(r"^[A-Za-z0-9 _\-.]{1,64}$")


class Profiles:
    def __init__(self, directory):
        self.dir = directory
        os.makedirs(self.dir, exist_ok=True)

    def _path(self, name):
        if not _NAME.match(name) or name.startswith("."):
            raise ValueError("profile names may use letters, digits, space, _ - . (max 64)")
        return os.path.join(self.dir, name + ".json")

    def list(self):
        out = []
        for f in sorted(os.listdir(self.dir)):
            if f.endswith(".json"):
                out.append(f[:-5])
        return out

    def save(self, name, settings):
        # Input/output/server choices belong to the box, not to a picture profile.
        # A split-screen comparison is a live look, never part of a profile.
        data = {k: v for k, v in settings.items() if k not in ("input", "output", "server", "log_level", "compare")}
        # Track numbers belong to one film.
        for sec in ("audio", "subtitles"):
            if isinstance(data.get(sec), dict):
                data[sec] = {k: v for k, v in data[sec].items() if k != "track"}
        # Alignment patterns are a live aid, never part of a profile.
        if isinstance(data.get("geometry"), dict):
            data["geometry"] = {k: v for k, v in data["geometry"].items() if k not in ("pattern", "pattern_focus")}
        # An aspect lock belongs to the film being watched.
        if isinstance(data.get("aspect"), dict):
            data["aspect"] = {k: v for k, v in data["aspect"].items() if k not in ("lock", "lock_ratio")}
        path = self._path(name)
        tmp = path + ".tmp"
        with open(tmp, "w") as f:
            json.dump(data, f, indent=2)
        os.replace(tmp, path)

    def save_raw(self, name, data):
        """Write a profile exactly as given (restoring a backup)."""
        path = self._path(name)
        tmp = path + ".tmp"
        with open(tmp, "w") as f:
            json.dump(data, f, indent=2)
        os.replace(tmp, path)

    def load(self, name):
        with open(self._path(name)) as f:
            return json.load(f)

    def delete(self, name):
        os.remove(self._path(name))
