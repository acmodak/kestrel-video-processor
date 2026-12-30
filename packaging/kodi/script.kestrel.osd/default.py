# SPDX-License-Identifier: GPL-3.0-or-later
"""Kodi's "Kestrel" item: open Kestrel's on-screen menu over Kodi's menus.

While Kodi's menus are shown, every remote key goes to Kodi, Menu included.
This sends Kestrel the "osd" key over its control socket, which opens
Kestrel's own menu whatever is on screen; the remote then works that menu
until Back (at its first page) or Menu closes it.

    RunScript(script.kestrel.osd)
"""
import json
import socket

import xbmc
import xbmcaddon
import xbmcgui

SOCKET = "/run/kestrel/kestreld.sock"


def send(req, path=SOCKET, timeout=3.0):
    """One request, one reply: newline-delimited JSON (control_socket.hpp)."""
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(timeout)
    try:
        s.connect(path)
        s.sendall((json.dumps(req) + "\n").encode())
        buf = b""
        while not buf.endswith(b"\n"):
            chunk = s.recv(4096)
            if not chunk:
                break
            buf += chunk
    finally:
        s.close()
    return json.loads(buf.decode() or "{}")


def main():
    name = xbmcaddon.Addon().getAddonInfo("name")
    try:
        reply = send({"cmd": "key", "name": "osd"})
    except (OSError, ValueError) as err:
        xbmc.log("[script.kestrel.osd] %s: %s" % (SOCKET, err), xbmc.LOGERROR)
        msg = "Kestrel isn't running" if isinstance(err, (FileNotFoundError, ConnectionRefusedError)) \
            else "No access to Kestrel" if isinstance(err, PermissionError) else "Kestrel didn't answer"
        xbmcgui.Dialog().notification(name, msg, xbmcgui.NOTIFICATION_ERROR, 4000)
        return
    if not reply.get("ok"):
        xbmcgui.Dialog().notification(name, str(reply.get("error", "refused")),
                                      xbmcgui.NOTIFICATION_ERROR, 4000)


if __name__ == "__main__":
    main()
