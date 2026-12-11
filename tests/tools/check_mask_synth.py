#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the engine's masked synthesis (RIFE's midpoint motion + occlusion
mask) against a NumPy copy of the same maths, from a synthset capture:

    kestreld ... --tap synthset:/tmp/ss@20      # with an estimator that has a mask
    python3 tests/tools/check_mask_synth.py /tmp/ss

No PyTorch needed (tools/train/check_synth.py does the same with the training
tools' copy). Exits non-zero unless they agree to within --tolerance.
"""
import argparse
import json
import sys

import numpy as np


def read_pfm(path):
    with open(path, "rb") as f:
        if f.readline().strip() != b"PF":
            raise ValueError(f"{path}: not a colour PFM")
        w, h = map(int, f.readline().split())
        scale = float(f.readline())
        d = np.frombuffer(f.read(), dtype="<f4" if scale < 0 else ">f4").reshape(h, w, 3)
    return d[::-1].astype(np.float64)  # rows are stored bottom to top


def sample(img, x, y):
    """texture(img, uv): bilinear, pixel centres at (i + 0.5) / size, clamp to edge."""
    h, w = img.shape[:2]
    px, py = x * w - 0.5, y * h - 0.5
    x0, y0 = np.floor(px).astype(int), np.floor(py).astype(int)
    fx, fy = (px - x0)[..., None], (py - y0)[..., None]

    def g(yy, xx):
        return img[np.clip(yy, 0, h - 1), np.clip(xx, 0, w - 1)]

    return (g(y0, x0) * (1 - fx) * (1 - fy) + g(y0, x0 + 1) * fx * (1 - fy)
            + g(y0 + 1, x0) * (1 - fx) * fy + g(y0 + 1, x0 + 1) * fx * fy)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("base", help="path given to --tap synthset:")
    ap.add_argument("--tolerance", type=float, default=2e-3, help="largest allowed mean difference")
    ap.add_argument("--expect-fallback", action="store_true",
                    help="fail unless the per-pixel fallback changed some of the picture")
    a = ap.parse_args()
    meta = json.load(open(a.base + ".json"))
    if not meta.get("mid"):
        sys.exit("this capture didn't use a mask (meta mid = false)")
    t = meta["t"]
    A, B, out = (read_pfm(f"{a.base}.{n}.pfm") for n in ("a", "b", "out"))
    m0, m1, mk = (read_pfm(f"{a.base}.{n}.pfm") for n in ("mid0", "mid1", "mask"))
    h, w = A.shape[:2]
    fh, fw = m0.shape[:2]
    ys, xs = np.meshgrid((np.arange(h) + 0.5) / h, (np.arange(w) + 0.5) / w, indexing="ij")

    def flow_at(img, x=None, y=None):
        x = xs if x is None else x
        y = ys if y is None else y
        if meta.get("flow_linear", True):
            return sample(img, x, y)
        return img[np.clip((y * fh).astype(int), 0, fh - 1), np.clip((x * fw).astype(int), 0, fw - 1)]

    M0, M1, K = flow_at(m0), flow_at(m1), flow_at(mk)[..., 0]
    near = A if t < 0.5 else B

    def smoothstep(e0, e1, x):
        u = np.clip((x - e0) / (e1 - e0), 0, 1)
        return u * u * (3 - 2 * u)

    conf = meta.get("mid_confidence", 0.0)
    fell = 0.0
    if conf > 0:
        # Where the motion A -> B differs at the two ends of the pixel's path,
        # follow the neighbourhood's motion (5x5 taps over 8 flow pixels).
        v = (M1 - M0)[..., :2]
        pax, pay = xs + M0[..., 0] / fw, ys + M0[..., 1] / fh
        pbx, pby = xs + M1[..., 0] / fw, ys + M1[..., 1] / fh
        va = (flow_at(m1, pax, pay) - flow_at(m0, pax, pay))[..., :2]
        vb = (flow_at(m1, pbx, pby) - flow_at(m0, pbx, pby))[..., :2]
        e = np.linalg.norm(va - vb, axis=-1) / (1 + 0.1 * np.linalg.norm(v, axis=-1))
        e *= 0.3 + 0.7 * (1 - np.abs(2 * K - 1))
        trust = smoothstep(0.5 * conf, conf, np.exp(-e * e))
        trust = np.where(trust < 0.999, trust, 1.0)
        S0, S1, SK = np.zeros_like(M0), np.zeros_like(M1), np.zeros_like(K)
        for j in range(-2, 3):
            for i in range(-2, 3):
                ox, oy = xs + i * 4.0 / fw, ys + j * 4.0 / fh
                S0 += flow_at(m0, ox, oy)
                S1 += flow_at(m1, ox, oy)
                SK += flow_at(mk, ox, oy)[..., 0]
        tr = trust[..., None]
        M0 = S0 / 25 + (M0 - S0 / 25) * tr
        M1 = S1 / 25 + (M1 - S1 / 25) * tr
        K = SK / 25 + (K - SK / 25) * trust
        fell = float((trust < 0.99).mean())

    xa, ya = xs + 2 * t * M0[..., 0] / fw, ys + 2 * t * M0[..., 1] / fh
    xb, yb = xs + 2 * (1 - t) * M1[..., 0] / fw, ys + 2 * (1 - t) * M1[..., 1] / fh

    def inside(x, y):
        return ((x >= 0) & (x <= 1) & (y >= 0) & (y <= 1)).astype(float)

    wa = (1 - t) * K * inside(xa, ya)
    wb = t * (1 - K) * inside(xb, yb)
    s = wa + wb
    ours = (sample(A, xa, ya) * wa[..., None] + sample(B, xb, yb) * wb[..., None]) / np.maximum(s, 1e-4)[..., None]
    ours = np.where((s > 1e-4)[..., None], ours, near)
    M0, M1 = flow_at(m0), flow_at(m1)  # the still check uses the pixel's own motion
    still = meta.get("still", 0.0)
    if still > 0:
        m = np.linalg.norm((M1 - M0)[..., :2], axis=-1)
        e = np.clip((m - still) / still, 0, 1)
        ours = near + (ours - near) * (e * e * (3 - 2 * e))[..., None]
    d = np.abs(ours - out)
    print(f"t={t:.3f}: |numpy - engine| mean {d.mean():.2e}, 99th pct {np.quantile(d, 0.99):.2e}, "
          f"max {d.max():.2e}; fallback on {100 * fell:.1f}% of the picture")
    if a.expect_fallback and fell == 0:
        sys.exit("the per-pixel fallback never acted")
    if d.mean() > a.tolerance:
        sys.exit("the engine's masked synthesis does not match")
    print("match")


if __name__ == "__main__":
    main()
