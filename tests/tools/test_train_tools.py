#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks for tools/train: example timing and shutter (numpy only), and the
PyTorch synthesis twin's basic behaviour (skipped without torch).

The twin is checked against the engine itself with
    kestreld ... --tap synthset:/tmp/ss@20  then  tools/train/check_synth.py /tmp/ss
"""
import os
import sys
import unittest

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools", "train"))
from make_dataset import film_gap, nits_to_pq, pq_to_nits, shutter_weights, windows  # noqa: E402

try:
    import torch
    HAVE_TORCH = True
except ImportError:
    HAVE_TORCH = False


def counting(n):
    return (np.full((2, 2, 3), float(i), np.float32) for i in range(n))


class Timing(unittest.TestCase):
    def test_120fps_targets_and_blur(self):
        w = next(windows(counting(40), 120.0, shutter=180))
        self.assertEqual([round(float(e[0, 0, 0]), 4) for e in w["exposures"]],
                         [w["start"] + d for d in range(6)])
        self.assertEqual([round(t, 2) for t in w["ts"]], [0.2, 0.4, 0.6, 0.8])
        self.assertEqual([(j, round(x, 3)) for j, x in shutter_weights(0, 2.5)], [(-1, 0.3), (0, 0.4), (1, 0.3)])

    def test_240fps_and_119_88(self):
        w = next(windows(counting(60), 240.0))
        self.assertEqual([round(float(e[0, 0, 0])) - w["start"] for e in w["exposures"]], [0, 2, 4, 6, 8, 10])
        w = next(windows(counting(40), 120000 / 1001, film_fps=24000 / 1001))
        self.assertEqual(len(w["exposures"]), 6)

    def test_whole_multiples_are_unchanged(self):
        self.assertEqual(film_gap(120.0), (5, 1.0))
        self.assertEqual(film_gap(240.0), (10, 1.0))
        self.assertEqual(film_gap(120000 / 1001), (5, 1.0))

    def test_59_94_and_60fps(self):
        for fps in (60.0, 60000 / 1001):
            k, scale = film_gap(fps)
            self.assertEqual(k, 3)  # 1/20 s: 2 would be 25 % short of 1/24 s
            self.assertAlmostEqual(scale, fps / 24 / 3, places=6)
            w = next(windows(counting(30), fps))
            # Only frames 1 and 2 lie between A and B: each used twice, at their true t.
            self.assertEqual([round(float(e[0, 0, 0]) - w["start"], 4) for e in w["exposures"]],
                             [0, 1, 1, 2, 2, 3])
            self.assertEqual([round(t, 4) for t in w["ts"]], [0.3333, 0.3333, 0.6667, 0.6667])

    def test_1000fps(self):
        k, scale = film_gap(1000.0)
        self.assertEqual(k, 42)
        self.assertAlmostEqual(scale, 1000 / 24 / 42, places=6)
        w = next(windows(counting(120), 1000.0, shutter=0.1))  # shutter ~1 frame: exposures are plain frames
        self.assertEqual([round(float(e[0, 0, 0])) - w["start"] for e in w["exposures"]], [0, 8, 17, 25, 34, 42])
        self.assertEqual([round(t, 3) for t in w["ts"]], [0.19, 0.405, 0.595, 0.81])

    def test_50_and_100fps_stay_near_film_timing(self):
        self.assertEqual(film_gap(50.0)[0], 2)   # 4 % short: kept, picture enlarged 4 %
        self.assertEqual(film_gap(100.0)[0], 4)

    def test_too_slow(self):
        with self.assertRaises(ValueError):
            film_gap(30.0)
        with self.assertRaises(ValueError):
            next(windows(counting(10), 25.0))

    def test_pq_round_trip(self):
        n = np.array([0.01, 1, 100, 1000, 10000], np.float32)
        self.assertTrue(np.allclose(pq_to_nits(nits_to_pq(n)), n, rtol=1e-3))


@unittest.skipUnless(HAVE_TORCH, "needs torch")
class Synthesis(unittest.TestCase):
    def test_zero_motion_and_true_motion(self):
        from kestrel_synth import synthesize
        torch.manual_seed(0)
        x = torch.rand(1, 3, 32, 64)
        a = x
        b = torch.roll(x, 4, dims=-1)  # moved 4 px right
        z = torch.zeros(1, 2, 32, 64)
        # No motion: a plain mix towards the nearer frame where the warp is trusted.
        self.assertTrue(torch.allclose(synthesize(a, b, z, z, 0.0), a, atol=1e-5))
        # The true motion rebuilds the midpoint (away from the borders).
        fwd = torch.zeros(1, 2, 32, 64)
        fwd[:, 0] = 4.0
        mid = synthesize(a, b, fwd, -fwd, 0.5)
        truth = torch.roll(x, 2, dims=-1)
        err = (mid - truth)[..., 8:-8].abs().mean().item()
        self.assertLess(err, 0.02)
        wrong = synthesize(a, b, z, z, 0.5)
        self.assertGreater((wrong - truth)[..., 8:-8].abs().mean().item(), 5 * err)

    def test_still_areas_keep_the_real_frame(self):
        from kestrel_synth import synthesize
        torch.manual_seed(1)
        a, b = torch.rand(1, 3, 32, 64), torch.rand(1, 3, 32, 64)
        z = torch.zeros(1, 2, 32, 64)
        # No motion anywhere: off, the two frames are mixed; on, the nearer one is shown.
        self.assertFalse(torch.allclose(synthesize(a, b, z, z, 0.4), a, atol=1e-3))
        self.assertTrue(torch.allclose(synthesize(a, b, z, z, 0.4, still=0.25), a, atol=1e-6))
        self.assertTrue(torch.allclose(synthesize(a, b, z, z, 0.6, still=0.25), b, atol=1e-6))
        # Moving areas are untouched.
        fwd = torch.zeros(1, 2, 32, 64)
        fwd[:, 0] = 4.0
        self.assertTrue(torch.allclose(synthesize(a, b, fwd, -fwd, 0.4),
                                       synthesize(a, b, fwd, -fwd, 0.4, still=0.25), atol=1e-6))


if __name__ == "__main__":
    unittest.main()
