# SPDX-License-Identifier: GPL-3.0-or-later
"""Put the shares of the web UI (Set-up > Network shares) into Kodi: as sources,
with their category (films, TV shows, ...) set, so Kodi can scan them.

kestrel-kodi.service runs this before Kodi starts. Kodi keeps its sources in
memory and writes them back, and offers no command to set a category, so both
files are changed while it is not running:

  userdata/sources.xml              the sources themselves
  userdata/Database/MyVideosN.db    table "path": the category ("content") and
                                    the scraper that looks the films up

Only what came from the web UI is ever changed or removed. Sources made in Kodi
stay, and so does a category set in Kodi, until it is changed in the web UI.
Never keeps Kodi from starting: a problem is written down for the web UI.
"""

import argparse
import glob
import os
import re
import shutil
import sqlite3
import sys
import time
import xml.etree.ElementTree as ET
from contextlib import closing

from . import shares as sh

SECTIONS = ("programs", "video", "music", "pictures", "files", "games")
COLUMNS = {"idPath", "strPath", "strContent", "strScraper", "strHash", "scanRecursive", "useFolderNames",
           "strSettings", "noUpdate", "exclude", "idParentPath"}
ALL_LEVELS = 2147483647  # Kodi's "scan recursively"


class NoLibrary(Exception):
    """Kodi has not made its video library yet (it never ran)."""


# ---- sources.xml -----------------------------------------------------------------------
def load_sources(path):
    if not os.path.exists(path):
        root = ET.Element("sources")
        for s in SECTIONS:
            ET.SubElement(ET.SubElement(root, s), "default", pathversion="1")
        return ET.ElementTree(root)
    tree = ET.parse(path)
    if tree.getroot().tag != "sources":
        raise ValueError("sources.xml is not a list of Kodi's sources")
    return tree


def _find(root, section, path):
    sec = root.find(section)
    for src in sec.findall("source") if sec is not None else []:
        if any((p.text or "").rstrip("/") == path.rstrip("/") for p in src.findall("path")):
            return sec, src
    return sec, None


def add_source(root, section, name, path):
    """True when it was not there yet."""
    sec, src = _find(root, section, path)
    if src is not None:
        return False
    if sec is None:
        sec = ET.SubElement(root, section)
        ET.SubElement(sec, "default", pathversion="1")
    src = ET.SubElement(sec, "source")
    ET.SubElement(src, "name").text = name
    ET.SubElement(src, "path", pathversion="1").text = path
    ET.SubElement(src, "allowsharing").text = "true"
    return True


def remove_source(root, section, path):
    sec, src = _find(root, section, path)
    if src is not None and len(src.findall("path")) == 1:  # several folders in one: made in Kodi
        sec.remove(src)


# ---- the video library -------------------------------------------------------------------
def video_db(userdata):
    found = [(int(m.group(1)), f) for f in glob.glob(os.path.join(userdata, "Database", "MyVideos*.db"))
             if (m := re.search(r"MyVideos(\d+)\.db$", f))]
    if not found:
        raise NoLibrary()
    return max(found)[1]


class VideoPaths:
    """Kodi's table of folders, as its "Set content" window writes it."""

    def __init__(self, userdata):
        self.file = video_db(userdata)
        self.db = sqlite3.connect(self.file, timeout=10)
        cols = {r[1] for r in self.db.execute("PRAGMA table_info(path)")}
        if not cols:
            raise NoLibrary()
        if not COLUMNS <= cols:
            raise ValueError("this version of Kodi keeps its categories in another way: set them in Kodi")
        self.saved = False

    def close(self):
        self.db.close()

    def _before_change(self):
        if not self.saved:
            with closing(sqlite3.connect(self.file + ".before-kestrel")) as to:
                self.db.backup(to)
            self.saved = True

    def get(self, path):
        return self.db.execute("SELECT strContent, strScraper, useFolderNames FROM path WHERE strPath=?",
                               (path,)).fetchone()

    def set(self, path, content, scraper, folder_names):
        """content "": no category. True when something was changed."""
        row = self.get(path)
        if (row[0] or "" if row else "") == content and (not content or bool(row[2]) == folder_names):
            return False  # as it is, with the scraper and its settings chosen in Kodi
        self._before_change()
        if not row:
            parent = self.db.execute("SELECT idPath FROM path WHERE strPath=?",
                                     (os.path.dirname(path.rstrip("/")).rstrip("/") + "/",)).fetchone()
            self.db.execute("INSERT INTO path (strPath, idParentPath) VALUES (?, ?)", (path, parent and parent[0]))
        if row and content and (row[0] or "") == content:
            self.db.execute("UPDATE path SET useFolderNames=?, strHash=NULL WHERE strPath=?", (int(folder_names), path))
        else:
            deep = ALL_LEVELS if content in ("movies", "musicvideos") else 0
            self.db.execute("UPDATE path SET strContent=?, strScraper=?, scanRecursive=?, useFolderNames=?, "
                            "strSettings='', noUpdate=0, exclude=0, strHash=NULL WHERE strPath=?",
                            (content, scraper, deep, int(folder_names), path))
        return True


# ---- both ----------------------------------------------------------------------------------
def sync(want, state, userdata):
    """Bring Kodi from what was applied last to what is wanted; the new state."""
    applied = {p: a for p, a in (state.get("applied") or {}).items()
               if isinstance(a, dict) and a.get("category") in sh.CATEGORIES}
    scan = [p for p in state.get("scan") or [] if p in want]
    todo = [p for p in want if not sh._same(applied.get(p), want[p])]
    gone = [p for p in applied if p not in want]
    if not todo and not gone:
        return {"applied": applied, "scan": scan, "error": ""}

    xml = os.path.join(userdata, "sources.xml")
    tree = load_sources(xml)
    root, new = tree.getroot(), dict(applied)
    error, lib = "", None
    try:
        try:
            lib = VideoPaths(userdata)
        except NoLibrary:
            error = "Kodi has not run yet: the categories are set the next time it starts"
        except (ValueError, sqlite3.Error) as e:
            error = str(e)

        for p in gone:
            old = sh.CATEGORIES[applied[p]["category"]]
            if applied[p].get("added"):
                remove_source(root, old[0], p)
            if old[1] and lib:
                lib.set(p, "", "", False)
            new.pop(p)
        for p in todo:
            w, old = want[p], applied.get(p)
            section, content, scraper = sh.CATEGORIES[w["category"]]
            was = sh.CATEGORIES[old["category"]] if old else ("", "", "")
            added = bool(old and old.get("added"))
            if old and added and (was[0] != section or old["name"] != w["name"]):
                remove_source(root, was[0], p)
            # Not put back when it was deleted in Kodi and only the category changes here.
            if not old or was[0] != section or old["name"] != w["name"]:
                added = add_source(root, section, w["name"], p) or (added and was[0] == section)
            if content or was[1]:
                if lib is None:
                    # The source is there; the category has to wait. Keep what we
                    # added in mind, so it can be taken away again.
                    new[p] = {"name": w["name"], "category": "videos", "folder_names": False, "added": added}
                    continue
                lib.set(p, content, scraper, w["folder_names"])
            new[p] = dict(w, added=added)
            if w["category"] in sh.SCANNED and p not in scan:
                scan.append(p)
        ET.indent(tree, "    ")
        os.makedirs(userdata, exist_ok=True)
        if os.path.exists(xml):
            shutil.copy2(xml, xml + ".before-kestrel")
        tree.write(xml + ".tmp", encoding="utf-8", xml_declaration=True)
        if lib:
            lib.db.commit()
        os.replace(xml + ".tmp", xml)
    finally:
        if lib:
            lib.close()
    return {"applied": new, "scan": scan, "error": error}


def main():
    ap = argparse.ArgumentParser(prog="kodi_sources", description=__doc__.split("\n")[0])
    ap.add_argument("--state", default="/var/lib/kestrel")
    ap.add_argument("--userdata", default=os.path.expanduser("~/.kodi/userdata"))
    a = ap.parse_args()
    path = os.path.join(a.state, "kodi-sources.json")
    state = sh.read_json(path)
    want = sh.wanted_sources(sh.clean_all(sh.read_json(os.path.join(a.state, "shares.json")))[0])
    if not want and not state.get("applied"):
        return 0
    try:
        state = sync(want, state, a.userdata)
    except (OSError, ValueError, ET.ParseError, sqlite3.Error) as e:
        state["error"] = f"Kodi's sources could not be changed: {e}"
    if state.get("error"):
        print(state["error"], file=sys.stderr, flush=True)
    sh.write_json(path, dict(state, at=int(time.time())))
    return 0


if __name__ == "__main__":
    sys.exit(main())
