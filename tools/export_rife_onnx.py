#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Export a RIFE motion network as the ONNX model Kestrel's TensorRT back end expects.

    inputs  img0, img1   [1,3,H,W]  float32, 0..1 (Kestrel feeds PQ-encoded RGB)
    outputs flow         [1,4,H,W]  pixels; 0:2 = midpoint -> img0, 2:4 = midpoint -> img1
            mask         [1,1,H,W]  0..1, weight of img0

Only the motion part of RIFE is used: Kestrel builds the in-between frame
itself, at full resolution, from this flow (src/gpu/synth.cpp).

Two kinds of RIFE checkout work (both MIT-licensed, by hzwer):

  * Practical-RIFE (github.com/hzwer/Practical-RIFE), the v4.x models, the
    quality target. Download a model (4.25 is the authors' default) and put
    its *.py files and flownet.pkl in Practical-RIFE/train_log/.
  * ECCV2022-RIFE (github.com/hzwer/ECCV2022-RIFE), the paper's code and
    models; its training code is the base for fine-tuning on film. Put
    flownet.pkl in ECCV2022-RIFE/train_log/.

The number of refinement stages differs between models (v4.25 added one), so
the scale list is taken from the network's own forward() defaults unless
--scale-list is given.

The export has a fixed size (RIFE's warp layer bakes the sampling grid in),
which is what a TensorRT engine needs anyway: export at the motion resolution
Kestrel uses (interp.flow_width and the matching height), then build:

    python3 tools/export_rife_onnx.py --rife-dir Practical-RIFE --out rife.onnx --check
    trtexec --onnx=rife.onnx --fp16 --saveEngine=rife_1920x1080.engine

and set interp.flow_backend = "tensorrt", interp.model_path = that .engine file.
Build it 16:9 (e.g. 960x540 for flow_width 960): films with a wider shape
(1.85, 2.40) come out shorter at that width and are padded up to the engine's
size, so one engine covers them all. TensorRT 10.8+ / 11 builds TF32 by
default and has no --fp16 switch any more.
Padding to RIFE's multiples of 64 happens inside the model.

A model fine-tuned with tools/train/train.py is exported the same way, with
--weights pointing at its flownet.pkl (the code still comes from --rife-dir).

--check runs the ONNX model with onnxruntime (pip install onnxruntime) and
compares it with PyTorch on a moving test picture.
"""

import argparse
import inspect
import math
import os
import sys

import torch


def detect(rife_dir):
    """Return ("practical" | "eccv", flownet module)."""
    sys.path.insert(0, os.path.abspath(rife_dir))
    tl = os.path.join(rife_dir, "train_log")
    if os.path.isfile(os.path.join(tl, "RIFE_HDv3.py")):
        from train_log.RIFE_HDv3 import Model  # noqa: E402  (ships with the v4 weights)

        m = Model()
        return "practical", m, m.flownet
    if os.path.isfile(os.path.join(rife_dir, "model", "IFNet.py")):
        # Loaded directly: model/RIFE.py imports training-only modules.
        from model.IFNet import IFNet  # noqa: E402

        return "eccv", None, IFNet()
    sys.exit(f"{rife_dir}: neither Practical-RIFE (train_log/RIFE_HDv3.py) nor ECCV2022-RIFE (model/IFNet.py)")


def load_weights(kind, model, net, rife_dir, weights=None):
    tl = os.path.join(rife_dir, "train_log")
    if kind == "practical" and not weights:
        model.load_model(tl, -1)
        return
    path = weights or os.path.join(tl, "flownet.pkl")
    if not os.path.isfile(path):
        sys.exit(f"no {path}: download the model and put flownet.pkl there (or use --random-weights to test)")
    state = torch.load(path, map_location="cpu")
    # Weights saved from multi-GPU training carry a "module." prefix.
    state = {k[7:] if k.startswith("module.") else k: v for k, v in state.items()}
    res = net.load_state_dict(state, strict=False)
    if res.missing_keys:
        sys.exit(f"{path} does not fit this network (missing {res.missing_keys[:3]}...): wrong model for this checkout?")


def call_spec(net, scale_list):
    """Keyword arguments for net.forward at t = 0.5, with its own scale list."""
    params = inspect.signature(net.forward).parameters
    kw = {}
    for name in ("scale_list", "scale"):
        if name in params:
            default = params[name].default
            sl = scale_list or (list(default) if isinstance(default, (list, tuple)) else None)
            if sl is None:
                # No default: one stage per block, halving towards 1.
                n = sum(1 for k in net._modules if k.startswith("block") and k[5:].isdigit())
                sl = [2 ** (n - 1 - i) for i in range(n)]
            kw[name] = sl
            break
    if "timestep" in params:
        kw["timestep"] = 0.5
    return kw


class FlowOnly(torch.nn.Module):
    def __init__(self, net, kw):
        super().__init__()
        self.net = net
        self.kw = kw

    def forward(self, img0, img1):
        h, w = img0.shape[-2], img0.shape[-1]
        ph, pw = (64 - h % 64) % 64, (64 - w % 64) % 64
        x = torch.nn.functional.pad(torch.cat([img0, img1], 1), (0, pw, 0, ph), mode="replicate")
        out = self.net(x, **self.kw)
        flow, mask = out[0][-1][..., :h, :w], out[1][..., :h, :w]
        return flow, mask


def test_pair(h, w, dx=6.0, dy=-3.0):
    """A smooth picture and the same picture moved by (dx, dy) pixels."""
    ys = torch.arange(h).view(h, 1).float()
    xs = torch.arange(w).view(1, w).float()

    def pic(ox, oy):
        x, y = xs - ox, ys - oy
        r = 0.5 + 0.4 * torch.sin(x / 23.0) * torch.cos(y / 17.0)
        g = 0.5 + 0.4 * torch.sin((x + y) / 31.0)
        b = 0.5 + 0.4 * torch.cos(x / 41.0 - y / 29.0)
        return torch.stack([r, g, b]).unsqueeze(0)

    return pic(0, 0), pic(dx, dy)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rife-dir", required=True)
    ap.add_argument("--out", default="rife.onnx")
    ap.add_argument("--height", type=int, default=1080)
    ap.add_argument("--width", type=int, default=1920)
    ap.add_argument("--scale-list", type=float, nargs="+", help="override the model's own scale list")
    ap.add_argument("--weights", help="flownet.pkl to use instead of the checkout's (e.g. from tools/train/train.py)")
    ap.add_argument("--random-weights", action="store_true", help="skip loading weights (tests the export only)")
    ap.add_argument("--check", action="store_true", help="compare the ONNX model with PyTorch (needs onnxruntime)")
    a = ap.parse_args()

    kind, model, net = detect(a.rife_dir)
    if not a.random_weights:
        load_weights(kind, model, net, a.rife_dir, a.weights)
    net = net.float().eval().cpu()
    kw = call_spec(net, a.scale_list)
    print(f"{kind} RIFE, forward({', '.join(f'{k}={v}' for k, v in kw.items())})")
    wrapper = FlowOnly(net, kw).eval()

    img0, img1 = test_pair(a.height, a.width)
    with torch.no_grad():
        flow, mask = wrapper(img0, img1)
        torch.onnx.export(wrapper, (img0, img1), a.out, input_names=["img0", "img1"],
                          output_names=["flow", "mask"], opset_version=17, dynamo=False)
    print(f"wrote {a.out} ({a.width}x{a.height}); flow {tuple(flow.shape)}, mask {tuple(mask.shape)}")
    if not a.random_weights:
        # Midpoint flows point half-way back and forward: their difference is the motion.
        motion = (flow[:, 2:4] - flow[:, 0:2]).mean(dim=(2, 3)).squeeze().tolist()
        print(f"test motion (moved by +6, -3 px): measured {motion[0]:+.2f}, {motion[1]:+.2f} px")

    if a.check:
        import numpy as np
        import onnxruntime as ort

        sess = ort.InferenceSession(a.out, providers=["CPUExecutionProvider"])
        of, om = sess.run(None, {"img0": img0.numpy(), "img1": img1.numpy()})
        df = float(np.abs(of - flow.numpy()).max())
        dm = float(np.abs(om - mask.numpy()).max())
        scale = max(1.0, float(np.abs(flow.numpy()).max()))
        print(f"check: ONNX vs PyTorch, max difference flow {df:.2e} px, mask {dm:.2e}")
        if not (math.isfinite(df) and df <= 1e-3 * scale and dm <= 1e-3):
            sys.exit("check failed: the ONNX model does not match PyTorch")
        print("check passed")


if __name__ == "__main__":
    main()
