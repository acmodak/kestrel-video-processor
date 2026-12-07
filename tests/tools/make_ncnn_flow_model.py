#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write a tiny ncnn model shaped like Kestrel's RIFE export, for testing the
RIFE/ncnn plugin without PyTorch or RIFE weights.

    python3 tests/tools/make_ncnn_flow_model.py OUT     # OUT.ncnn.param, OUT.ncnn.bin

Same inputs and output as tools/export_rife_ncnn.py (in0, in1 -> out0, 4
channels), but the "motion" is a constant: midpoint flows (-1, +0.5) and
(+1, -0.5), so the plugin must report a motion of (+2, -1) pixels everywhere.
It runs a real Concat and Convolution through ncnn, on Vulkan where there is a
GPU (lavapipe on CI).
"""
import struct
import sys


def main():
    out = sys.argv[1]
    with open(out + ".ncnn.param", "w") as f:
        f.write("7767517\n4 4\n")
        f.write("Input in0 0 1 in0\n")
        f.write("Input in1 0 1 in1\n")
        f.write("Concat cat 2 1 in0 in1 pair 0=0\n")
        # 1x1 convolution, 6 -> 4 channels, zero weights: the output is the bias.
        f.write("Convolution flow 1 1 pair out0 0=4 1=1 5=1 6=24\n")
    with open(out + ".ncnn.bin", "wb") as f:
        f.write(struct.pack("<I", 0))  # weights stored as float32
        f.write(struct.pack("<24f", *([0.0] * 24)))
        f.write(struct.pack("<4f", -1.0, 0.5, 1.0, -0.5))  # bias, raw
    print(out + ".ncnn.param")


if __name__ == "__main__":
    main()
