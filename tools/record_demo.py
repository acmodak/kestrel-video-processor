#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Record frames from a running kestreld for the web demo (demo/).

For each frame it keeps what the web UI shows: the preview picture, the tone
curve, the live state, and the measured source picture (PQ) so the demo can
draw every waveform view itself. Run kestreld with a control socket, playing
the material to record, then:

    tools/record_demo.py --socket /tmp/k.sock --frames 48 --every 0.12 demo/data/clip.json

The output is one JSON file per recording (see demo/mock.js for the format).
"""

import argparse
import base64
import json
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "ui"))

from kestrel_ui.engine_client import EngineClient  # noqa: E402
from kestrel_ui.png import encode_rgb  # noqa: E402

KEEP_STATUS = ("source", "output", "tone", "aspect", "clock", "playback", "game_mode")


def png_rgb(w, h, data):
    return "data:image/png;base64," + base64.b64encode(encode_rgb(w, h, list(data))).decode()


def preview_url(w, h, data):
    """The preview as JPEG when Pillow is there (much smaller), else PNG."""
    try:
        import io
        from PIL import Image
    except ImportError:
        return png_rgb(w, h, data)
    buf = io.BytesIO()
    Image.frombytes("RGB", (w, h), bytes(data)).save(buf, "JPEG", quality=85, optimize=True, progressive=True)
    return "data:image/jpeg;base64," + base64.b64encode(buf.getvalue()).decode()


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("out")
    p.add_argument("--socket", required=True)
    p.add_argument("--frames", type=int, default=48)
    p.add_argument("--every", type=float, default=0.12, help="seconds between frames")
    p.add_argument("--analysis-width", type=int, default=192)  # one pixel per waveform column
    p.add_argument("--preview-width", type=int, default=960)
    p.add_argument("--title", default="")
    a = p.parse_args()

    eng = EngineClient(a.socket)
    frames, last = [], None
    while len(frames) < a.frames:
        st = eng.call("status")["status"]
        sc = eng.call("scopes", preview_width=a.preview_width, preview_every_ms=0, analysis_width=a.analysis_width)
        if (not sc.get("ok") or "analysis" not in sc or "preview" not in sc
                or sc["preview"].get("source_width", 0) < a.preview_width):
            time.sleep(a.every)
            continue
        if st["counters"]["presented"] == last:  # no new frame yet
            time.sleep(a.every / 4)
            continue
        last = st["counters"]["presented"]
        pv, an = sc["preview"], sc["analysis"]
        frames.append({
            "status": {k: st[k] for k in KEEP_STATUS if k in st},
            "curve": sc["curve"],
            "preview": preview_url(pv["width"], pv["height"], base64.b64decode(pv["rgb_b64"])),
            # PQ code values as an 8-bit PNG (lossless, smaller than base64 bytes).
            "analysis": {"width": an["width"], "height": an["height"],
                         "png": png_rgb(an["width"], an["height"], base64.b64decode(an["pq_rgb"]))},
        })
        print(f"\r{len(frames)}/{a.frames}", end="", flush=True)
        time.sleep(a.every)
    print()
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, "w") as f:
        json.dump({"title": a.title, "every": a.every, "frames": frames}, f, separators=(",", ":"))
    print(f"{a.out}: {os.path.getsize(a.out) / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
