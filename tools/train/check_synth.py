#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check kestrel_synth.py against the engine's own synthesis.

    kestreld -i file:clip.mkv -o null -n 40 --tap synthset:/tmp/ss@20 \\
             -s '{"interp":{"enabled":true}}'
    python3 tools/train/check_synth.py /tmp/ss

Exits non-zero unless the two agree to within --tolerance (PQ code values).
"""
import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from kestrel_synth import read_pfm, synthesize, synthesize_mid  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("base", help="path given to --tap synthset:")
    ap.add_argument("--tolerance", type=float, default=2e-3, help="largest allowed mean difference")
    a = ap.parse_args()
    meta = json.load(open(a.base + ".json"))
    A, B, out = (read_pfm(f"{a.base}.{n}.pfm") for n in ("a", "b", "out"))
    fwd, bwd = (read_pfm(f"{a.base}.{n}.pfm")[:, :2] for n in ("fwd", "bwd"))
    mode = "bilinear" if meta.get("flow_linear", True) else "nearest"
    if meta.get("mid"):  # RIFE's midpoint motion and occlusion mask
        mid0, mid1 = (read_pfm(f"{a.base}.{n}.pfm")[:, :2] for n in ("mid0", "mid1"))
        mask = read_pfm(f"{a.base}.mask.pfm")[:, :1]
        ours = synthesize_mid(A, B, mid0, mid1, mask, meta["t"], flow_mode=mode, still=meta.get("still", 0.0))
    else:
        ours = synthesize(A, B, fwd, bwd, meta["t"], meta["confidence"], flow_mode=mode, still=meta.get("still", 0.0))
    d = (ours - out).abs()
    mean, p99, mx = d.mean().item(), d.flatten().quantile(0.99).item(), d.max().item()
    # How different the engine's frame is from simply showing the nearer frame:
    near = (A if meta["t"] < 0.5 else B)
    moved = (out - near).abs().mean().item()
    print(f"t={meta['t']:.3f}: |twin - engine| mean {mean:.2e}, 99th pct {p99:.2e}, max {mx:.2e} "
          f"(the engine's frame differs from the nearer real frame by {moved:.2e} on average)")
    if mean > a.tolerance:
        sys.exit("the PyTorch synthesis does not match the engine")
    print("match")


if __name__ == "__main__":
    main()
