# SPDX-License-Identifier: GPL-3.0-or-later
"""Move Kodi's web server off port 8080, where Kestrel's web UI is.

kestrel-kodi.service runs this before Kodi starts (Kodi writes its settings
back when it stops). Only the port is changed, and only from Kodi's own 8080:
another port chosen in Kodi stays, and the web server stays on or off.
Never keeps Kodi from starting.
"""

import argparse
import os
import shutil
import sys
import xml.etree.ElementTree as ET

SETTING = "services.webserverport"
TAKEN, PORT = "8080", "8081"


def move_port(userdata):
    """True when the port was changed."""
    path = os.path.join(userdata, "guisettings.xml")
    there = os.path.exists(path)
    if there:
        tree = ET.parse(path)
        root = tree.getroot()
        if root.tag != "settings":
            raise ValueError("guisettings.xml does not hold Kodi's settings")
    else:
        root = ET.Element("settings", version="2")
        tree = ET.ElementTree(root)
    s = next((e for e in root.findall("setting") if e.get("id") == SETTING), None)
    if s is None:
        s = ET.SubElement(root, "setting", id=SETTING)
    elif (s.text or "").strip() not in ("", TAKEN):
        return False
    s.attrib.pop("default", None)  # marked so, Kodi would use its own value
    s.text = PORT
    os.makedirs(userdata, exist_ok=True)
    if there:
        shutil.copy2(path, path + ".before-kestrel")
    tree.write(path + ".tmp", encoding="utf-8", xml_declaration=not there)
    if there:
        shutil.copymode(path, path + ".tmp")
    os.replace(path + ".tmp", path)
    return True


def main():
    ap = argparse.ArgumentParser(prog="kodi_web_port", description=__doc__.split("\n")[0])
    ap.add_argument("--userdata", default=os.path.expanduser("~/.kodi/userdata"))
    a = ap.parse_args()
    try:
        if move_port(a.userdata):
            print(f"Kodi's web server moved to port {PORT}: Kestrel's web UI has {TAKEN}", flush=True)
    except (OSError, ValueError, ET.ParseError) as e:
        print(f"Kodi's web port could not be changed: {e}", file=sys.stderr, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
