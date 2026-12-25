# SPDX-License-Identifier: GPL-3.0-or-later
"""Base settings and backups.

Settings come in three layers:

  active   what the engine is using now; changes apply at once
  saved    what the engine starts with (its config file); "Save" copies active
           to saved, "Revert" copies saved back to active
  base     a reference set kept on the box, e.g. the settings as they were
           after the projector was set up and calibrated; "Restore base"
           makes them active again (then Save to keep them)

Backups are single JSON files holding the saved settings, the base, every
profile and the room control set-up (triggers, automation server). One is made each day when something has changed (and on request),
and the newest 30 are kept. A backup can be downloaded, uploaded to another
box, and restored.
"""

import datetime
import json
import os
import re

# Live-only choices: never part of a base or a backup.
LIVE_ONLY = {
    "geometry": ("pattern", "pattern_focus"),
    "calibration": ("generator",),
    "audio": ("track",),
    "subtitles": ("track",),
    "aspect": ("lock", "lock_ratio"),  # one film's; lock_keep is a preference
    "compare": ("mode", "layout", "split", "line"),
}
# Restoring never switches what is playing.
NOT_RESTORED = ("input",)
KEEP = 30
FORMAT = 1
_NAME = re.compile(r"^kestrel-\d{8}-\d{6}(-\d+)?\.json$")


def strip_live(settings):
    out = json.loads(json.dumps(settings))
    for sec, keys in LIVE_ONLY.items():
        if isinstance(out.get(sec), dict):
            for k in keys:
                out[sec].pop(k, None)
    return out


def for_restore(settings):
    """The part of a settings object that is applied when restoring."""
    out = strip_live(settings)
    for sec in NOT_RESTORED:
        out.pop(sec, None)
    return out


def diff(a, b, prefix=""):
    """Dotted paths of the values that differ between two settings objects."""
    out = []
    for k in sorted(set(a) | set(b)):
        va, vb = a.get(k), b.get(k)
        path = prefix + k
        if isinstance(va, dict) and isinstance(vb, dict):
            out += diff(va, vb, path + ".")
        elif va != vb:
            out.append(path)
    return out


def _write_json(path, data):
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(data, f, indent=2)
    os.replace(tmp, path)


class Store:
    def __init__(self, directory, profiles, keep=KEEP, clock=None, room=None):
        self.dir = directory
        self.backups = os.path.join(directory, "backups")
        self.base_path = os.path.join(directory, "base.json")
        self.profiles = profiles
        self.room = room
        self.keep = keep
        self.clock = clock or datetime.datetime.now
        os.makedirs(self.backups, exist_ok=True)

    # ---- base ------------------------------------------------------------------

    def has_base(self):
        return os.path.isfile(self.base_path)

    def base(self):
        if not self.has_base():
            return None
        with open(self.base_path) as f:
            return json.load(f)

    def set_base(self, settings):
        _write_json(self.base_path, strip_live(settings))

    def clear_base(self):
        if self.has_base():
            os.remove(self.base_path)

    # ---- backups ---------------------------------------------------------------

    def _bundle(self, saved_settings):
        profiles = {n: self.profiles.load(n) for n in self.profiles.list()}
        out = {"format": FORMAT, "settings": strip_live(saved_settings), "base": self.base(), "profiles": profiles}
        if self.room:
            out["room"] = self.room.config()
        return out

    def list(self):
        out = []
        for f in sorted(os.listdir(self.backups), reverse=True):
            if _NAME.match(f):
                p = os.path.join(self.backups, f)
                st = os.stat(p)
                out.append({"name": f[:-5], "size": st.st_size,
                            "created": datetime.datetime.fromtimestamp(st.st_mtime).isoformat(timespec="seconds")})
        return out

    def _path(self, name):
        if not _NAME.match(name + ".json"):
            raise ValueError("unknown backup")
        return os.path.join(self.backups, name + ".json")

    def read(self, name):
        with open(self._path(name)) as f:
            return json.load(f)

    def _content(self, bundle):
        return {k: v for k, v in bundle.items() if k != "created"}

    def backup(self, saved_settings, force=False):
        """Write a backup. Unless force, skipped (None) when nothing changed
        since the newest one."""
        bundle = self._bundle(saved_settings)
        newest = self.list()
        if not force and newest:
            try:
                if self._content(self.read(newest[0]["name"])) == self._content(bundle):
                    return None
            except (OSError, ValueError):
                pass
        return self._store(bundle)

    def _store(self, bundle):
        now = self.clock()
        bundle = dict(bundle, created=now.isoformat(timespec="seconds"))
        base = "kestrel-" + now.strftime("%Y%m%d-%H%M%S")
        name, n = base, 1
        while os.path.exists(os.path.join(self.backups, name + ".json")):
            n += 1
            name = f"{base}-{n}"
        _write_json(os.path.join(self.backups, name + ".json"), bundle)
        self.prune()
        return name

    def prune(self):
        for b in self.list()[self.keep:]:
            os.remove(self._path(b["name"]))

    def delete(self, name):
        os.remove(self._path(name))

    def import_bundle(self, bundle):
        """Store an uploaded backup (e.g. from another box)."""
        validate(bundle)
        return self._store({k: bundle[k] for k in ("format", "settings", "base", "profiles", "room") if k in bundle})

    def due(self, max_age_hours=24):
        """True when the newest backup is older than max_age_hours (or there is none)."""
        b = self.list()
        if not b:
            return True
        newest = os.stat(self._path(b[0]["name"])).st_mtime
        age = self.clock().timestamp() - newest
        return age >= max_age_hours * 3600

    def restore(self, name):
        """Put the base and the profiles back. Returns the settings to make
        active (the caller sends them to the engine; Save keeps them)."""
        bundle = self.read(name)
        validate(bundle)
        if bundle.get("base"):
            self.set_base(bundle["base"])
        for pname, data in (bundle.get("profiles") or {}).items():
            self.profiles.save_raw(pname, data)
        if self.room and isinstance(bundle.get("room"), dict):
            self.room.set_config(bundle["room"])
        patch = for_restore(bundle["settings"])
        inputs = (bundle["settings"].get("input") or {}).get("virtual_inputs")
        if isinstance(inputs, dict) and inputs:
            patch["input"] = {"virtual_inputs": inputs}
        return patch


def validate(bundle):
    if not isinstance(bundle, dict) or not isinstance(bundle.get("settings"), dict):
        raise ValueError("not a Kestrel backup (no settings)")
    if bundle.get("format", FORMAT) > FORMAT:
        raise ValueError("this backup comes from a newer Kestrel")
    if bundle.get("base") is not None and not isinstance(bundle["base"], dict):
        raise ValueError("backup base is not a settings object")
    profiles = bundle.get("profiles") or {}
    if not isinstance(profiles, dict) or not all(isinstance(v, dict) for v in profiles.values()):
        raise ValueError("backup profiles are not settings objects")
