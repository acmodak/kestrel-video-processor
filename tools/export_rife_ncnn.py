#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Export a RIFE motion network for Kestrel's ncnn (Vulkan) back end.

    python3 tools/export_rife_ncnn.py --rife-dir Practical-RIFE --width 480 --height 272 \\
        --out rife_480 --check

writes rife_480.ncnn.param and rife_480.ncnn.bin. Set interp.flow_backend =
"ncnn" and interp.model_path = .../rife_480.ncnn.param (the .bin is found next
to it).

The ncnn back end runs on any GPU with a Vulkan driver, including NVIDIA cards
older than TensorRT supports (Maxwell, Pascal: GTX 9xx / 10xx), AMD and Intel.
It is slower than TensorRT on the same card, so use it where TensorRT is not
available.

The network is the same as the ONNX export (tools/export_rife_onnx.py: the same
RIFE checkouts and models, --weights for a fine-tuned model):

    inputs  in0, in1   [3,Hp,Wp]  float, 0..1 (Kestrel feeds PQ-encoded RGB)
    output  out0       [4,Hp,Wp]  pixels; 0:2 = midpoint -> in0, 2:4 = midpoint -> in1
            out1       [1,Hp,Wp]  occlusion mask, 0..1 (1 = from in0); Kestrel uses it to pick each made pixel from the frame where it is visible

Hp, Wp are the motion size rounded up to RIFE's multiples of 64; the plugin
pads the pictures by repeating their edges and crops the motion (ncnn cannot
take the padding inside the model as the ONNX export does). Give the size
Kestrel estimates motion at: interp.flow_width and the matching height for
your sources (480 x 270 for 16:9 is exported as 512 x 320). Kestrel says in
the log if the model does not fit.

Needs PyTorch and pnnx (pip install pnnx). --check also needs the ncnn Python
module (pip install ncnn) and compares ncnn's result with PyTorch on a moving
test picture.
"""

import argparse
import math
import os
import shutil
import sys
import tempfile

import torch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from export_rife_onnx import call_spec, detect, load_weights, test_pair  # noqa: E402


def padded(n):
    """RIFE works on multiples of 64; Kestrel's plugin pads (replicating the edges)."""
    return (n + 63) // 64 * 64


class FlowNoPad(torch.nn.Module):
    """The motion part of RIFE on an already padded pair (ncnn cannot convert the pad)."""

    def __init__(self, net, kw):
        super().__init__()
        self.net = net
        self.kw = kw

    def forward(self, img0, img1):
        out = self.net(torch.cat([img0, img1], 1), **self.kw)
        return out[0][-1], out[1]


def pad_pair(img0, img1, h, w):
    pad = (0, padded(w) - w, 0, padded(h) - h)
    return (torch.nn.functional.pad(img0, pad, mode="replicate"),
            torch.nn.functional.pad(img1, pad, mode="replicate"))


def run_ncnn(param, binf, img0, img1, use_vulkan=False):
    """flow [4,H,W] from the exported model, as numpy."""
    import ncnn
    import numpy as np

    net = ncnn.Net()
    net.opt.use_vulkan_compute = use_vulkan
    net.opt.use_fp16_packed = False
    net.opt.use_fp16_storage = False
    net.opt.use_fp16_arithmetic = False
    if net.load_param(param) != 0 or net.load_model(binf) != 0:
        sys.exit(f"ncnn cannot load {param}")
    ex = net.create_extractor()
    ex.input("in0", ncnn.Mat(np.ascontiguousarray(img0[0].numpy())))
    ex.input("in1", ncnn.Mat(np.ascontiguousarray(img1[0].numpy())))
    ret, out = ex.extract("out0")
    if ret != 0:
        sys.exit("ncnn could not run the model")
    return np.array(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rife-dir", required=True)
    ap.add_argument("--out", default="rife", help="output name: writes OUT.ncnn.param and OUT.ncnn.bin")
    ap.add_argument("--width", type=int, default=480)
    ap.add_argument("--height", type=int, default=270)
    ap.add_argument("--scale-list", type=float, nargs="+", help="override the model's own scale list")
    ap.add_argument("--weights", help="flownet.pkl to use instead of the checkout's (e.g. from tools/train/train.py)")
    ap.add_argument("--random-weights", action="store_true", help="skip loading weights (tests the export only)")
    ap.add_argument("--check", action="store_true", help="compare ncnn with PyTorch (needs pip install ncnn)")
    a = ap.parse_args()

    import pnnx

    kind, model, net = detect(a.rife_dir)
    if not a.random_weights:
        load_weights(kind, model, net, a.rife_dir, a.weights)
    net = net.float().eval().cpu()
    kw = call_spec(net, a.scale_list)
    print(f"{kind} RIFE, forward({', '.join(f'{k}={v}' for k, v in kw.items())})")
    wrapper = FlowNoPad(net, kw).eval()

    img0, img1 = pad_pair(*test_pair(a.height, a.width), a.height, a.width)
    with torch.no_grad():
        flow, _ = wrapper(img0, img1)
    out = os.path.abspath(a.out)
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    # pnnx writes several files next to its input; keep only the two ncnn needs.
    with tempfile.TemporaryDirectory() as tmp:
        pt = os.path.join(tmp, "rife.pt")
        with torch.no_grad():
            pnnx.export(wrapper, pt, (img0, img1), fp16=False)
        for ext in ("param", "bin"):
            shutil.copyfile(os.path.join(tmp, f"rife.ncnn.{ext}"), f"{out}.ncnn.{ext}")
    print(f"wrote {out}.ncnn.param / .bin ({a.width}x{a.height}, run at {padded(a.width)}x{padded(a.height)})")
    if not a.random_weights:
        motion = (flow[:, 2:4] - flow[:, 0:2])[..., :a.height, :a.width].mean(dim=(2, 3)).squeeze().tolist()
        print(f"test motion (moved by +6, -3 px): measured {motion[0]:+.2f}, {motion[1]:+.2f} px")

    if a.check:
        import numpy as np

        ours = run_ncnn(f"{out}.ncnn.param", f"{out}.ncnn.bin", img0, img1)
        ref = flow[0].numpy()
        if ours.shape != ref.shape:
            sys.exit(f"check failed: ncnn output {ours.shape}, PyTorch {ref.shape}")
        d = float(np.abs(ours - ref).max())
        scale = max(1.0, float(np.abs(ref).max()))
        print(f"check: ncnn vs PyTorch, max difference {d:.2e} px")
        if not (math.isfinite(d) and d <= 1e-3 * scale):
            sys.exit("check failed: the ncnn model does not match PyTorch")
        print("check passed")


if __name__ == "__main__":
    main()
