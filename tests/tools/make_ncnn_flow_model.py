#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write a tiny ncnn model shaped like Kestrel's RIFE export, for testing the
RIFE/ncnn plugin without PyTorch or RIFE weights.

    python3 tests/tools/make_ncnn_flow_model.py OUT [--no-mask]   # OUT.ncnn.param, .bin

Same inputs and outputs as tools/export_rife_ncnn.py (in0, in1 -> out0, 4
channels, and out1, the occlusion mask), but constant: midpoint flows
(-1, +0.5) and (+1, -0.5), so the plugin must report a motion of (+2, -1)
pixels everywhere, and a mask of 0.75. --no-mask: flow only, like an old export.
It runs a real Concat and Convolution through ncnn, on Vulkan where there is a
GPU (lavapipe on CI).
"""
import struct
import sys


def main():
    out = sys.argv[1]
    mask = "--no-mask" not in sys.argv[2:]
    with open(out + ".ncnn.param", "w") as f:
        if mask:
            f.write("7767517\n6 7\n")
        else:
            f.write("7767517\n4 4\n")
        f.write("Input in0 0 1 in0\n")
        f.write("Input in1 0 1 in1\n")
        f.write("Concat cat 2 1 in0 in1 pair 0=0\n")
        if mask:
            f.write("Split split 1 2 pair pair0 pair1\n")
            # 1x1 convolutions with zero weights: the outputs are the biases.
            f.write("Convolution flow 1 1 pair0 out0 0=4 1=1 5=1 6=24\n")
            f.write("Convolution mask 1 1 pair1 out1 0=1 1=1 5=1 6=6\n")
        else:
            f.write("Convolution flow 1 1 pair out0 0=4 1=1 5=1 6=24\n")
    with open(out + ".ncnn.bin", "wb") as f:
        f.write(struct.pack("<I", 0))  # weights stored as float32
        f.write(struct.pack("<24f", *([0.0] * 24)))
        f.write(struct.pack("<4f", -1.0, 0.5, 1.0, -0.5))  # bias, raw
        if mask:
            f.write(struct.pack("<I", 0))
            f.write(struct.pack("<6f", *([0.0] * 6)))
            f.write(struct.pack("<f", 0.75))
    print(out + ".ncnn.param")

if __name__ == "__main__":
    main()
