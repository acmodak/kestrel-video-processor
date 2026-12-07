#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/export_rife_onnx.py and export_rife_ncnn.py against a stand-in Practical-RIFE v4 model.

Checks that the scale list comes from the model's own forward() (v4.25 has
five stages, earlier v4 models four), that the export runs, and that the
ONNX output matches PyTorch. Skipped when PyTorch / onnxruntime are missing.
"""
import os
import subprocess
import sys
import tempfile
import textwrap
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

try:
    import onnxruntime  # noqa: F401
    import torch  # noqa: F401
    HAVE = True
except ImportError:
    HAVE = False

try:
    import ncnn  # noqa: F401
    import pnnx  # noqa: F401
    import torch  # noqa: F401,F811
    HAVE_NCNN = True
except ImportError:
    HAVE_NCNN = False

FAKE_V4 = textwrap.dedent('''
    import torch, torch.nn as nn, torch.nn.functional as F

    class IFNet(nn.Module):
        """Shaped like Practical-RIFE's IFNet_HDv3: forward(x, timestep, scale_list)."""
        def __init__(self, stages):
            super().__init__()
            for i in range(stages):
                setattr(self, f"block{i}", nn.Conv2d(6, 5, 3, padding=1))
            self.stages = stages
            self.seen = None

        def forward(self, x, timestep=0.5, scale_list=DEFAULT, training=False, fastmode=True, ensemble=False):
            self.seen = list(scale_list)
            assert len(scale_list) == self.stages, scale_list
            flow_list, mask = [], None
            for i, s in enumerate(scale_list):
                y = F.interpolate(x[:, :6], scale_factor=1.0 / s, mode="bilinear", align_corners=False)
                y = getattr(self, f"block{i}")(y)
                y = F.interpolate(y, size=x.shape[-2:], mode="bilinear", align_corners=False)
                flow_list.append(y[:, :4] * s)
                mask = torch.sigmoid(y[:, 4:5])
            return flow_list, mask, None

    class Model:
        def __init__(self, local_rank=-1):
            self.flownet = IFNet(len(DEFAULT))
        def load_model(self, path, rank=0):
            pass
''')


@unittest.skipUnless(HAVE, "needs torch and onnxruntime")
class ExportTest(unittest.TestCase):
    def export(self, default):
        d = tempfile.mkdtemp()
        os.makedirs(os.path.join(d, "train_log"))
        with open(os.path.join(d, "train_log", "RIFE_HDv3.py"), "w") as f:
            f.write(FAKE_V4.replace("DEFAULT", repr(default)))
        out = os.path.join(d, "rife.onnx")
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "export_rife_onnx.py"), "--rife-dir", d,
                            "--out", out, "--width", "320", "--height", "180", "--random-weights", "--check"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertTrue(os.path.getsize(out) > 0)
        return r.stdout

    def test_v4_25_five_stages(self):
        out = self.export([16, 8, 4, 2, 1])
        self.assertIn("practical RIFE, forward(scale_list=[16, 8, 4, 2, 1], timestep=0.5)", out)
        self.assertIn("check passed", out)

    def test_earlier_v4_four_stages(self):
        out = self.export([8, 4, 2, 1])
        self.assertIn("scale_list=[8, 4, 2, 1]", out)


@unittest.skipUnless(HAVE_NCNN, "needs torch, pnnx and ncnn")
class NcnnExportTest(unittest.TestCase):
    def test_v4_exports_and_matches_pytorch(self):
        d = tempfile.mkdtemp()
        os.makedirs(os.path.join(d, "train_log"))
        with open(os.path.join(d, "train_log", "RIFE_HDv3.py"), "w") as f:
            f.write(FAKE_V4.replace("DEFAULT", repr([8, 4, 2, 1])))
        out = os.path.join(d, "rife_320")
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "export_rife_ncnn.py"), "--rife-dir", d,
                            "--out", out, "--width", "320", "--height", "180", "--random-weights", "--check"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("run at 320x192", r.stdout)
        self.assertIn("check passed", r.stdout)
        for ext in ("param", "bin"):
            self.assertTrue(os.path.getsize(f"{out}.ncnn.{ext}") > 0)


if __name__ == "__main__":
    unittest.main()
