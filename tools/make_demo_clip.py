#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render the web demo's film: an original HDR10 scene, made entirely here.

A sunset over a lake: a sun far brighter than anything else, lit clouds,
three mountain ridges fading into haze, and sun glints on the water. The
camera pans slowly. It exercises what the demo shows: highlights to roll
off, deep shadows, saturated colour and a scene that changes over time.

    tools/make_demo_clip.py build/demo_film.mkv

Needs numpy and ffmpeg with libx265. Output: 1920x1080, 23.976 fps, 10-bit
HEVC, BT.2020 / PQ with HDR10 metadata. Takes a minute or two.
"""

import argparse
import subprocess
import sys

import numpy as np

W, H = 1920, 1080
HORIZON = 0.56          # of the height
SUN = (0.62, 0.38)      # position on the wide canvas (x of canvas, y of frame)
PAN = 260               # pixels the camera moves over the clip


def fbm(shape, octaves, seed, base=8):
    """Smooth fractal noise in 0..1 (bilinear value noise, summed octaves)."""
    rng = np.random.default_rng(seed)
    h, w = shape
    out = np.zeros(shape, np.float32)
    amp, total = 1.0, 0.0
    for o in range(octaves):
        gy, gx = base * 2 ** o // 2 + 2, base * 2 ** o + 2
        g = rng.random((gy, gx), dtype=np.float32)
        ys = np.linspace(0, gy - 1.001, h, dtype=np.float32)
        xs = np.linspace(0, gx - 1.001, w, dtype=np.float32)
        y0, x0 = ys.astype(int), xs.astype(int)
        fy, fx = (ys - y0)[:, None], (xs - x0)[None, :]
        fy, fx = fy * fy * (3 - 2 * fy), fx * fx * (3 - 2 * fx)
        a = g[y0][:, x0]
        b = g[y0][:, x0 + 1]
        c = g[y0 + 1][:, x0]
        d = g[y0 + 1][:, x0 + 1]
        out += amp * ((a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy)
        total += amp
        amp *= 0.5
    return out / total


def ridge(width, seed, octaves=7):
    """A 1-D mountain profile in 0..1."""
    return fbm((2, width), octaves, seed, base=6)[0]


def pq(nits):
    m1, m2 = 2610 / 16384, 2523 / 4096 * 128
    c1, c2, c3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
    y = np.clip(nits / 10000.0, 0, 1) ** m1
    return ((c1 + c2 * y) / (1 + c3 * y)) ** m2


# BT.709 linear -> BT.2020 linear
M709_2020 = np.array([[0.6274, 0.3293, 0.0433],
                      [0.0691, 0.9195, 0.0114],
                      [0.0164, 0.0880, 0.8956]], np.float32)


class Scene:
    def __init__(self):
        self.cw = W + PAN + 8
        hz = int(H * HORIZON)
        self.hz = hz
        yy = np.linspace(0, 1, hz, dtype=np.float32)[:, None]
        xx = np.linspace(0, 1, self.cw, dtype=np.float32)[None, :]
        sx, sy = SUN[0] * self.cw, SUN[1] * H

        # Sky in BT.709 linear nits: deep blue above, warm towards the horizon.
        t = yy ** 1.6
        top = np.array([6, 14, 42], np.float32)
        mid = np.array([120, 70, 60], np.float32)
        low = np.array([320, 150, 50], np.float32)
        sky = np.where(t[..., None] < 0.6,
                       top + (mid - top) * (t[..., None] / 0.6),
                       mid + (low - mid) * ((t[..., None] - 0.6) / 0.4))
        sky = np.broadcast_to(sky, (hz, self.cw, 3)).copy()

        # Glow around the sun, then the disc itself (about 4000 nits).
        py, px = np.mgrid[0:hz, 0:self.cw].astype(np.float32)
        d = np.hypot(px - sx, (py - sy) * 1.05)
        glow = 900 * np.exp(-d / 55) + 260 * np.exp(-d / 220) + 60 * np.exp(-d / 700)
        sky += glow[..., None] * np.array([1.0, 0.62, 0.28], np.float32)
        disc = np.clip(1.0 - (d - 34) / 3, 0, 1)
        sky = sky * (1 - disc[..., None]) + disc[..., None] * np.array([4200, 3300, 2300], np.float32)
        self.sky_base = sky

        # Clouds: a wider sheet that drifts; dark undersides, bright rims near the sun.
        n = fbm((hz, self.cw + 400), 6, 3, base=5)
        band = np.exp(-((np.linspace(0, 1, hz)[:, None] - 0.42) / 0.2) ** 2).astype(np.float32)
        self.cloud = np.clip((n - 0.44) * 3.5, 0, 1) * band
        self.cloud_light = np.exp(-np.hypot(np.mgrid[0:hz, 0:self.cw + 400][1] - sx - 200,
                                            (np.mgrid[0:hz, 0:self.cw + 400][0] - sy) * 1.6) / 260).astype(np.float32)

        # Three ridges: far (hazy, lit), middle, near (almost black).
        self.ridges = []
        for i, (seed, height, base, colour, par) in enumerate((
                (11, 0.10, 0.02, (95, 60, 62), 0.35),
                (12, 0.15, 0.00, (22, 14, 20), 0.6),
                (13, 0.12, -0.02, (1.2, 0.9, 1.4), 1.0))):
            r = ridge(self.cw + PAN, seed)
            self.ridges.append((r * height + base, np.array(colour, np.float32), par, i))

        # Water ripples and glint noise.
        self.rng = np.random.default_rng(7)
        self.wy = np.arange(H - hz, dtype=np.float32)[:, None]

    def frame(self, k, n):
        p = k / max(n - 1, 1)
        off = int(round(PAN * p))
        hz = self.hz
        sky = self.sky_base[:, off:off + W].copy()

        # Clouds drift a little faster than the camera.
        co = int(round(off * 1.3 + 140 * p))
        c = self.cloud[:, co:co + W][..., None]
        cl = self.cloud_light[:, co:co + W][..., None]
        cloud_col = np.array([40, 28, 34], np.float32) + cl * np.array([2600, 1500, 600], np.float32)
        sky = sky * (1 - 0.85 * c) + 0.85 * c * cloud_col

        # Ridges in front of the sky; each moves with its own parallax.
        rows = np.arange(hz)[:, None]
        for prof, colour, par, i in self.ridges:
            o = int(round(PAN * p * par))
            top = hz - (prof[o:o + W] * H).astype(int)
            mask = rows >= top[None, :]
            # Peaks catch a little sky light.
            shade = np.clip(1 - (rows - top[None, :]) / 140, 0, 1)[..., None] * 0.6 + 0.4
            sky = np.where(mask[..., None], colour * shade, sky)

        img = np.zeros((H, W, 3), np.float32)
        img[:hz] = sky

        # Water: everything above mirrored and darker, broken up by ripples.
        wh = H - hz
        depth = self.wy / wh
        amp = 1.0 + 20 * depth ** 1.3
        t = k / 23.976
        shift = (amp * np.sin(self.wy * (0.9 - 0.75 * depth) + t * 3.1)
                 + 0.5 * amp * np.sin(self.wy * 0.37 + t * 1.7))
        ys = np.clip(hz - 1 - (self.wy * 0.85).astype(int), 0, hz - 1)
        xs = np.clip((np.arange(W)[None, :] + shift).astype(int), 0, W - 1)
        water = sky[ys, xs] * (0.6 - 0.3 * depth)[..., None]
        water *= np.array([0.85, 0.95, 1.05], np.float32)

        # Glints: a column of sparkles under the sun, changing every frame.
        sx = SUN[0] * self.cw - off
        col = np.exp(-((np.arange(W)[None, :] - sx) / (40 + 260 * depth)) ** 2)
        sparkle = self.rng.random((wh, W), dtype=np.float32) > 0.985 - 0.02 * col
        lit = np.clip(water.max(axis=2) / 60 - 0.5, 0, 1)  # not on the mountains' reflections
        glint = sparkle * col * lit * (2500 * np.exp(-depth * 2.5) + 200)
        water += glint[..., None] * np.array([1.0, 0.8, 0.55], np.float32)
        img[hz:] = water

        # Foreground shore: the darkest part of the picture, with a little texture.
        shore = H - 70 - (ridge(W + PAN, 21, 5)[off:off + W] * 80).astype(int)
        rows = np.arange(H)[:, None]
        img = np.where((rows >= shore[None, :])[..., None], np.array([0.25, 0.22, 0.3], np.float32), img)
        return img


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seconds", type=float, default=5.0)
    ap.add_argument("--crf", type=int, default=18)
    a = ap.parse_args()

    n = int(round(a.seconds * 24000 / 1001))
    scene = Scene()
    x265 = ("hdr-opt=1:repeat-headers=1:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:"
            "master-display=G(8500,39850)B(6550,2300)R(35400,14600)WP(15635,16450)L(40000000,50):"
            "max-cll=4200,400:log-level=error")
    ff = subprocess.Popen([
        "ffmpeg", "-y", "-loglevel", "error",
        "-f", "rawvideo", "-pix_fmt", "rgb48le", "-s", f"{W}x{H}", "-r", "24000/1001", "-i", "-",
        "-vf", "scale=out_color_matrix=bt2020:out_range=tv,format=yuv420p10le",
        "-c:v", "libx265", "-preset", "medium", "-crf", str(a.crf), "-x265-params", x265,
        "-color_primaries", "bt2020", "-color_trc", "smpte2084", "-colorspace", "bt2020nc",
        "-color_range", "tv", "-metadata:s:v", "title=Kestrel demo film", a.out], stdin=subprocess.PIPE)
    for k in range(n):
        lin709 = scene.frame(k, n)
        lin2020 = np.clip(lin709 @ M709_2020.T, 0, 10000)
        code = (pq(lin2020) * 65535 + 0.5).astype("<u2")
        ff.stdin.write(code.tobytes())
        print(f"\r{k + 1}/{n}", end="", file=sys.stderr, flush=True)
    ff.stdin.close()
    print(file=sys.stderr)
    sys.exit(ff.wait())


if __name__ == "__main__":
    main()
