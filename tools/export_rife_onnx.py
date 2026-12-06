#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Export Practical-RIFE's IFNet as the ONNX model Kestrel's TensorRT back end expects.

    inputs  img0, img1   [1,3,H,W]  float32, 0..1 (Kestrel feeds PQ-encoded RGB)
    outputs flow         [1,4,H,W]  pixels; 0:2 = midpoint -> img0, 2:4 = midpoint -> img1
            mask         [1,1,H,W]  0..1, weight of img0

Then build an engine for your GPU at the flow resolution Kestrel uses, e.g.
interp.flow_width = 1920 with 16:9 frames (padding to RIFE's multiples of 64
happens inside the model):

    python3 tools/export_rife_onnx.py --rife-dir Practical-RIFE --out rife.onnx
    trtexec --onnx=rife.onnx --fp16 --saveEngine=rife_1920x1080.engine \\
            --shapes=img0:1x3x1080x1920,img1:1x3x1080x1920

and set interp.flow_backend = "tensorrt", interp.model_path = that .engine file.
"""

import argparse
import os
import sys

import torch


class FlowOnly(torch.nn.Module):
    def __init__(self, ifnet):
        super().__init__()
        self.ifnet = ifnet

    def forward(self, img0, img1):
        # RIFE works on multiples of 64: pad here so callers can send 1920x1080.
        h, w = img0.shape[-2], img0.shape[-1]
        ph, pw = (64 - h % 64) % 64, (64 - w % 64) % 64
        x = torch.nn.functional.pad(torch.cat([img0, img1], 1), (0, pw, 0, ph), mode="replicate")
        out = self.ifnet(x, 0.5, [8, 4, 2, 1])
        flow, mask = out[0][-1][..., :h, :w], out[1][..., :h, :w]
        return flow, torch.sigmoid(mask) if mask.min() < 0 else mask


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rife-dir", required=True)
    ap.add_argument("--out", default="rife.onnx")
    ap.add_argument("--height", type=int, default=1080)
    ap.add_argument("--width", type=int, default=1920)
    a = ap.parse_args()
    sys.path.insert(0, os.path.abspath(a.rife_dir))
    from train_log.RIFE_HDv3 import Model  # noqa: E402

    m = Model()
    m.load_model(os.path.join(a.rife_dir, "train_log"), -1)
    m.eval()
    net = FlowOnly(m.flownet).eval()
    x = torch.rand(1, 3, a.height, a.width)
    torch.onnx.export(net, (x, x.clone()), a.out, input_names=["img0", "img1"], output_names=["flow", "mask"],
                      opset_version=17,
                      dynamic_axes={n: {2: "h", 3: "w"} for n in ("img0", "img1", "flow", "mask")})
    print(f"wrote {a.out}")


if __name__ == "__main__":
    main()
