# SPDX-License-Identifier: GPL-3.0-or-later
"""Calibration 3D LUTs (.cube) uploaded through the web UI."""

import os
import re

_NAME = re.compile(r"^[A-Za-z0-9 _\-.()]{1,80}$")
MAX_BYTES = 64 << 20  # a 65-point cube is about 7 MB


def _check(text):
    """Return the cube size, or raise ValueError when this is not a usable 3D .cube."""
    size = None
    count = 0
    for line in text.splitlines():
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        if s.upper().startswith("LUT_3D_SIZE"):
            parts = s.split()
            if len(parts) != 2 or not parts[1].isdigit():
                raise ValueError("bad LUT_3D_SIZE line")
            size = int(parts[1])
        elif s.upper().startswith("LUT_1D_SIZE"):
            raise ValueError("this is a 1D LUT; Kestrel needs a 3D .cube")
        elif s[0] in "-.0123456789":
            count += 1
    if not size or not 2 <= size <= 256:
        raise ValueError("not a 3D .cube file (no LUT_3D_SIZE)")
    if count != size ** 3:
        raise ValueError(f"the file has {count} entries; a {size}-point cube needs {size ** 3}")
    return size


class Luts:
    def __init__(self, directory):
        self.dir = os.path.realpath(directory)
        os.makedirs(self.dir, exist_ok=True)

    def path(self, name):
        if not name.lower().endswith(".cube"):
            name += ".cube"
        if not _NAME.match(name) or name.startswith("."):
            raise ValueError("LUT names may use letters, digits, space, _ - . ( ) (max 80)")
        return os.path.join(self.dir, name)

    def list(self):
        out = []
        for f in sorted(os.listdir(self.dir)):
            if f.lower().endswith(".cube"):
                full = os.path.join(self.dir, f)
                size = None
                try:
                    with open(full, errors="replace") as fh:
                        for line in fh:
                            if line.strip().upper().startswith("LUT_3D_SIZE"):
                                size = int(line.split()[1])
                                break
                except (OSError, ValueError, IndexError):
                    pass
                out.append({"name": f, "path": full, "points": size, "bytes": os.path.getsize(full)})
        return out

    def save(self, name, data):
        if len(data) > MAX_BYTES:
            raise ValueError("LUT too large")
        text = data.decode("utf-8", errors="replace")
        size = _check(text)
        path = self.path(name)
        tmp = path + ".tmp"
        with open(tmp, "w") as f:
            f.write(text)
        os.replace(tmp, path)
        return {"name": os.path.basename(path), "path": path, "points": size}

    def delete(self, name):
        os.remove(self.path(name))
