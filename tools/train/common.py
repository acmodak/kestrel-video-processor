# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared by train.py and evaluate.py: the network, the data, the score."""

import glob
import math
import os
import random
import sys

import numpy as np
import torch

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.dirname(HERE))  # tools/, for export_rife_onnx

import export_rife_onnx as rife  # noqa: E402
from kestrel_synth import midpoint_to_motion, synthesize  # noqa: E402


def load_network(rife_dir, weights=None, random_weights=False):
    """RIFE's motion network wrapped as Kestrel uses it: (A, B) -> midpoint flows, mask."""
    kind, model, net = rife.detect(rife_dir)
    if not random_weights:
        rife.load_weights(kind, model, net, rife_dir, weights)
    kw = rife.call_spec(net, None)
    return kind, net, rife.FlowOnly(net, kw)


def save_weights(net, path):
    """flownet.pkl as RIFE's own loaders expect it (keys prefixed "module.")."""
    tmp = path + ".tmp"
    torch.save({"module." + k: v for k, v in net.state_dict().items()}, tmp)
    os.replace(tmp, path)


class Examples(torch.utils.data.Dataset):
    """Examples written by make_dataset.py: frames (2 + targets, 3, S, S) uint16 PQ, ts."""

    def __init__(self, folder, augment=False, grain=0.0):
        self.files = sorted(glob.glob(os.path.join(folder, "*.npz")))
        self.augment = augment
        self.grain = grain

    def __len__(self):
        return len(self.files)

    def __getitem__(self, i):
        d = np.load(self.files[i])
        f = torch.from_numpy(d["frames"].astype(np.float32) / 65535.0)
        ts = torch.from_numpy(d["ts"])
        if self.augment:
            if random.random() < 0.5:
                f = f.flip(-1)
            if random.random() < 0.5:
                f = f.flip(-2)
            if random.random() < 0.5:  # play it backwards
                f = f.flip(0)
                ts = (1.0 - ts).flip(0)
        a, b, targets = f[0], f[-1], f[1:-1]
        clean = (a.clone(), b.clone())
        if self.augment and self.grain > 0:
            a, b = add_grain(a, self.grain), add_grain(b, self.grain)
        return a, b, targets, ts, clean[0], clean[1]


def add_grain(img, strength):
    """Film-like grain: random strength, a little blurred, strongest in mid-tones."""
    s = random.uniform(0.0, strength)
    if s <= 0:
        return img
    n = torch.randn_like(img[:1]).expand_as(img) * 0.6 + torch.randn_like(img) * 0.4
    n = torch.nn.functional.avg_pool2d(n.unsqueeze(0), 3, 1, 1, count_include_pad=False).squeeze(0) * 2.0
    mid = 4.0 * img * (1.0 - img)
    return (img + n * s * mid).clamp(0, 1)


def charbonnier(x, eps=1e-3):
    return torch.sqrt(x * x + eps * eps).mean()


def psnr(a, b):
    mse = torch.mean((a - b) ** 2).item()
    return 99.0 if mse <= 1e-12 else 10 * math.log10(1.0 / mse)


def rebuild(wrapper, a, b, ts, confidence):
    """Kestrel's in-between frames for each t, from the network's motion: [N,T,3,H,W]."""
    flow, _mask = wrapper(a, b)
    fwd, bwd = midpoint_to_motion(flow)
    return torch.stack([synthesize(a, b, fwd, bwd, ts[:, j], confidence) for j in range(ts.shape[1])], 1)


@torch.no_grad()
def score(wrapper, loader, device, confidence, limit=None):
    """Mean PSNR (dB, PQ) of Kestrel's rebuilt frames, and of two baselines."""
    tot = {"model": 0.0, "repeat": 0.0, "blend": 0.0}
    per_t = None
    n = 0
    for i, (a, b, targets, ts, _, _) in enumerate(loader):
        if limit is not None and i >= limit:
            break
        a, b, targets, ts = a.to(device), b.to(device), targets.to(device), ts.to(device)
        pred = rebuild(wrapper, a, b, ts, confidence) if wrapper is not None else None
        for k in range(a.shape[0]):
            for j in range(targets.shape[1]):
                t = ts[k, j].item()
                g = targets[k, j]
                if per_t is None:
                    per_t = [0.0] * targets.shape[1]
                if pred is not None:
                    p = psnr(pred[k, j], g)
                    tot["model"] += p
                    per_t[j] += p
                tot["repeat"] += psnr(a[k] if t < 0.5 else b[k], g)
                tot["blend"] += psnr(a[k] * (1 - t) + b[k] * t, g)
                n += 1
    if n == 0:
        return None
    out = {k: v / n for k, v in tot.items()}
    if per_t is not None and wrapper is not None:
        m = n // len(per_t)
        out["per_t"] = [v / m for v in per_t]
    return out
