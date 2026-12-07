# SPDX-License-Identifier: GPL-3.0-or-later
import argparse

from .server import serve


def main():
    p = argparse.ArgumentParser(prog="kestrel-ui", description="Web UI for the Kestrel video processor")
    p.add_argument("--socket", default="/run/kestrel/kestreld.sock", help="kestreld control socket")
    p.add_argument("--bind", default="0.0.0.0")
    p.add_argument("--port", type=int, default=8080)
    p.add_argument("--profiles", default="/var/lib/kestrel/profiles", help="profile directory")
    p.add_argument("--luts", default="/var/lib/kestrel/luts", help="calibration LUT directory")
    p.add_argument("--state", default="/var/lib/kestrel", help="base settings and backups (in backups/)")
    a = p.parse_args()
    serve(a.socket, a.bind, a.port, a.profiles, a.luts, a.state)


if __name__ == "__main__":
    main()
