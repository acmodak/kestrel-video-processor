# SPDX-License-Identifier: GPL-3.0-or-later
"""Minimal PNG encoder (RGB8), so the preview needs no imaging library."""

import struct
import zlib


def _chunk(tag, data):
    return (struct.pack(">I", len(data)) + tag + data +
            struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))


def encode_rgb(width, height, rgb):
    """rgb: flat sequence of width*height*3 ints (0..255). Returns PNG bytes."""
    if len(rgb) != width * height * 3:
        raise ValueError("pixel count does not match the size")
    raw = bytearray()
    row = width * 3
    data = bytes(rgb)
    for y in range(height):
        raw.append(0)  # filter: none
        raw += data[y * row:(y + 1) * row]
    return (b"\x89PNG\r\n\x1a\n" +
            _chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
            _chunk(b"IDAT", zlib.compress(bytes(raw), 6)) +
            _chunk(b"IEND", b""))
