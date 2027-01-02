#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Make the small Blu-ray folder the tests play (tests/data/disc). Needs ffmpeg
with libx264.

The film is 120 frames at 24 fps whose grey level is 40 + frame number, cut in
two like a disc with two versions of a film:

  00800.mpls  the film: clip 00001 (frames 0-47), then clip 00002 from one
              second in (frames 48-119; the second before it is white)
  00801.mpls  clip 00002 only, all of it (shorter)

The clips' own clocks are unrelated (10 s and 600 s), as on real discs.
"""
import os
import struct
import subprocess
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "../tests/data/disc")
B = os.path.join(OUT, "BDMV")
FPS = 24
TYPES = {"video": (0x1011, 0x1B), "audio": [(0x1100, 0x81, b"eng"), (0x1101, 0x81, b"fra")]}


def u8(v): return struct.pack(">B", v)
def u16(v): return struct.pack(">H", v)
def u32(v): return struct.pack(">I", v)


def write(path, data):
    path = os.path.join(B, path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def clip(name, grey, frames, clock):
    """An .m2ts with two sound tracks; its first picture is at `clock` seconds."""
    path = os.path.join(B, "STREAM", name + ".m2ts")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    d = frames / FPS
    subprocess.run(
        ["ffmpeg", "-loglevel", "error", "-y",
         "-f", "lavfi", "-i", f"color=black:s=320x180:r={FPS}:d={d},format=yuv420p,geq=lum='{grey}':cb=128:cr=128",
         "-f", "lavfi", "-i", f"sine=440:r=48000:d={d}", "-f", "lavfi", "-i", f"sine=880:r=48000:d={d}",
         "-map", "0:v", "-map", "1:a", "-map", "2:a",
         "-c:v", "libx264", "-preset", "veryslow", "-g", "24", "-bf", "2", "-qp", "18",
         "-c:a", "ac3", "-b:a", "96k", "-streamid", "0:4113", "-streamid", "1:4352", "-streamid", "2:4353",
         "-output_ts_offset", str(clock), "-muxdelay", "0", "-muxpreload", "0",
         "-mpegts_m2ts_mode", "1", "-f", "mpegts", path], check=True)
    packets = os.path.getsize(path) // 192
    t0, t1 = int(clock * 45000), int((clock + d) * 45000)
    info = u16(0) + u8(1) + u8(1) + u32(0) + u32(6000000) + u32(packets) + bytes(128) + u16(0)
    seq = u8(0) + u8(1) + u32(0) + u8(1) + u8(0) + u16(0x1001) + u32(0) + u32(t0) + u32(t1)
    streams = u16(0x1011) + u8(5) + u8(0x1B) + u8(0x62) + bytes(3)
    for pid, kind, lang in TYPES["audio"]:
        streams += u16(pid) + u8(5) + u8(kind) + u8(0x11) + lang
    prog = u8(0) + u8(1) + u32(0) + u16(0x100) + u8(3) + u8(0) + streams
    body, starts = b"", []
    for part in (seq, prog, b"", b""):
        starts.append(40 + 4 + len(info) + len(body))
        body += u32(len(part)) + part
    write(f"CLIPINF/{name}.clpi",
          b"HDMV0200" + b"".join(map(u32, starts)) + u32(0) + bytes(12) + u32(len(info)) + info + body)


def playlist(name, items):
    """items: (clip, in seconds, out seconds)"""
    stn = u16(0) + u8(1) + u8(2) + bytes(10)
    stn += u8(9) + u8(1) + u16(0x1011) + bytes(6) + u8(5) + u8(0x1B) + u8(0x62) + bytes(3)
    for pid, kind, lang in TYPES["audio"]:
        stn += u8(9) + u8(1) + u16(pid) + bytes(6) + u8(5) + u8(kind) + u8(0x11) + lang
    pl = u16(0) + u16(len(items)) + u16(0)
    for c, t0, t1 in items:
        it = c.encode() + b"M2TS" + u16(1) + u8(0) + u32(int(t0 * 45000)) + u32(int(t1 * 45000))
        it += bytes(8) + u8(0) + u8(0) + u16(0) + u16(len(stn)) + stn
        pl += u16(len(it)) + it
    marks = u16(1) + u8(0) + u8(1) + u16(0) + u32(int(items[0][1] * 45000)) + u16(0xFFFF) + u32(0)
    app = u8(0) + u8(1) + u16(0) + bytes(8) + u16(0)
    head = 40 + 4 + len(app)
    write(f"PLAYLIST/{name}.mpls", b"MPLS0200" + u32(head) + u32(head + 4 + len(pl)) + u32(0) + bytes(20) +
          u32(len(app)) + app + u32(len(pl)) + pl + u32(len(marks)) + marks)


clip("00001", "40+N", 48, 10)
clip("00002", "if(lt(N\\,24)\\,235\\,64+N)", 96, 600)
playlist("00800", [("00001", 10, 12), ("00002", 601, 604)])
playlist("00801", [("00002", 600, 604)])
entry = u32(1 << 30) + u16(0) + u16(0) + u32(0)
idx = entry + entry + u16(0)
write("index.bdmv", b"INDX0200" + u32(40 + 38) + u32(0) + bytes(24) + u32(34) + bytes(34) + u32(len(idx)) + idx)
obj = u32(0) + u16(0)
write("MovieObject.bdmv", b"MOBJ0200" + u32(0) + bytes(28) + u32(len(obj)) + obj)
