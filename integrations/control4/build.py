#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Make kestrel.c4z, the file Composer takes: python3 build.py [folder]

A .c4z is a zip with driver.xml at the top. The same sources always give the
same file."""

import pathlib
import sys
import zipfile

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def files():
    yield "driver.xml", HERE / "driver.xml"
    yield "driver.lua", HERE / "driver.lua"
    yield "LICENSE", ROOT / "LICENSE"
    for folder in ("icons", "www"):
        for f in sorted((HERE / folder).iterdir()):
            if f.suffix != ".svg":
                yield f"{folder}/{f.name}", f


def build(folder):
    out = pathlib.Path(folder) / "kestrel.c4z"
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for name, path in files():
            info = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            z.writestr(info, path.read_bytes())
    return out


if __name__ == "__main__":
    print(build(sys.argv[1] if len(sys.argv) > 1 else "."))
