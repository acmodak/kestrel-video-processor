# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import getpass
import os
import sys

from . import logs
from .auth import Auth
from .server import serve


def main():
    p = argparse.ArgumentParser(prog="kestrel-ui", description="Web UI for the Kestrel video processor")
    p.add_argument("--socket", default="/run/kestrel/kestreld.sock", help="kestreld control socket")
    p.add_argument("--bind", default="0.0.0.0")
    p.add_argument("--port", type=int, default=8080)
    p.add_argument("--profiles", default="/var/lib/kestrel/profiles", help="profile directory")
    p.add_argument("--luts", default="/var/lib/kestrel/luts", help="calibration LUT directory")
    p.add_argument("--state", default="/var/lib/kestrel", help="base settings, backups, room set-up, password")
    p.add_argument("--set-password", action="store_true", help="set the web UI / automation password and exit")
    p.add_argument("--log-level", default="info", choices=sorted(logs.LEVELS), help="lines to log (default info)")
    p.add_argument("--clear-password", action="store_true", help="remove the password and exit (if it is forgotten)")
    a = p.parse_args()
    if a.set_password or a.clear_password:
        auth = Auth(os.path.join(a.state, "auth.json"))
        if a.clear_password:
            auth.set_password("")
            print("Password removed: the web UI and the automation server are open again.")
            return
        pw = getpass.getpass("New password: ")
        if pw != getpass.getpass("Again: "):
            sys.exit("The two passwords differ.")
        try:
            auth.set_password(pw)
        except ValueError as e:
            sys.exit(str(e))
        print("Password set: everyone else is signed out.")
        return
    logs.setup(a.log_level)
    serve(a.socket, a.bind, a.port, a.profiles, a.luts, a.state)


if __name__ == "__main__":
    main()
