#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Stands in for calibration software in tests: listens like Calman /
ColourSpace / HCFR / DisplayCAL do for a "Resolve" pattern generator and sends
one patch (4-byte big-endian length + XML), then keeps the connection open.

usage: fake_resolve_server.py PORT R G B BITS [X Y CX CY] [--hold SECONDS]
"""
import socket
import struct
import sys
import time


def main():
    args = sys.argv[1:]
    hold = 15.0
    if "--hold" in args:
        i = args.index("--hold")
        hold = float(args[i + 1])
        del args[i:i + 2]
    port, r, g, b, bits = (int(a) for a in args[:5])
    geo = args[5:9] or ["0", "0", "1", "1"]
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port))
    s.listen(1)
    s.settimeout(30)
    c, _ = s.accept()
    xml = ('<?xml version="1.0" encoding="utf-8"?><calibration>'
           f'<color red="{r}" green="{g}" blue="{b}" bits="{bits}"/>'
           f'<background red="0" green="0" blue="0" bits="{bits}"/>'
           f'<geometry x="{geo[0]}" y="{geo[1]}" cx="{geo[2]}" cy="{geo[3]}"/></calibration>').encode()
    c.sendall(struct.pack(">I", len(xml)) + xml)
    time.sleep(hold)


if __name__ == "__main__":
    main()
