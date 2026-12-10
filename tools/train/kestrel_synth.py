# SPDX-License-Identifier: GPL-3.0-or-later
"""Kestrel's frame synthesis (src/gpu/synth.cpp) in PyTorch, differentiable.

Training scores a motion network by the frames *Kestrel* would build from its
motion, so this must match the GPU shader. tools/train/check_synth.py compares
it with a capture from the engine (kestreld --tap synthset:...).

Conventions, as in the engine:
  frames  a, b   [N,3,H,W]  PQ-encoded BT.2020 RGB, 0..1 (Kestrel's working format)
  flow    fwd    [N,2,h,w]  A -> B motion in pixels of the flow image (h x w)
          bwd    [N,2,h,w]  B -> A motion
  t       0..1 position between A and B
Textures are sampled bilinearly with clamp-to-edge, like the shader's texture().
"""

import torch
import torch.nn.functional as F


def _sample(img, uv, mode="bilinear"):
    """texture(img, uv) for uv in 0..1 (pixel centres at (i + 0.5) / size), clamp to edge."""
    grid = uv.permute(0, 2, 3, 1) * 2.0 - 1.0
    return F.grid_sample(img, grid, mode=mode, padding_mode="border", align_corners=False)


def _smoothstep(e0, e1, x):
    t = ((x - e0) / (e1 - e0)).clamp(0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def synthesize(a, b, fwd, bwd, t, confidence=0.5, flow_mode="bilinear", still=0.0):
    """The frame at time t between a and b, as Kestrel's shader builds it.

    still: Kestrel's still-area threshold in flow pixels (interp.still_px scaled
    to the flow image; the synthset capture records it). 0 turns it off.
    """
    n, _, h, w = a.shape
    fh, fw = fwd.shape[-2:]
    inv = torch.tensor([1.0 / fw, 1.0 / fh], dtype=a.dtype, device=a.device).view(1, 2, 1, 1)
    ys = (torch.arange(h, dtype=a.dtype, device=a.device) + 0.5) / h
    xs = (torch.arange(w, dtype=a.dtype, device=a.device) + 0.5) / w
    uv = torch.stack(torch.meshgrid(xs, ys, indexing="xy"), 0).unsqueeze(0).expand(n, -1, -1, -1)

    def fwd_at(p):
        return _sample(fwd, p, flow_mode) * inv

    def bwd_at(p):
        return _sample(bwd, p, flow_mode) * inv

    t = torch.as_tensor(t, dtype=a.dtype, device=a.device).view(-1, 1, 1, 1)
    near = torch.where(t < 0.5, a, b)

    # Where was this pixel in A?  x = xa + t V(xa)   (fixed point, 4 steps)
    xa = uv
    for _ in range(4):
        xa = uv - t * fwd_at(xa)
    # ...and in B?  x = xb + (1 - t) U(xb)
    xb = uv
    for _ in range(4):
        xb = uv - (1.0 - t) * bwd_at(xb)

    va = fwd_at(xa)
    ea = ((va + bwd_at(xa + va)) / inv).norm(dim=1, keepdim=True)
    ub = bwd_at(xb)
    eb = ((ub + fwd_at(xb + ub)) / inv).norm(dim=1, keepdim=True)
    ca = torch.exp(-ea * ea)
    cb = torch.exp(-eb * eb)
    inside = lambda p: ((p >= 0) & (p <= 1)).all(dim=1, keepdim=True).to(a.dtype)  # noqa: E731
    ca = ca * inside(xa)
    cb = cb * inside(xb)

    wa = (1.0 - t) * ca
    wb = t * cb
    s = wa + wb
    warped = (_sample(a, xa) * wa + _sample(b, xb) * wb) / s.clamp_min(1e-4)
    warped = torch.where(s > 1e-4, warped, near)
    conf = max(float(confidence), 1e-3)
    trust = _smoothstep(0.5 * conf, conf, torch.maximum(ca, cb))
    out = near + (warped - near) * trust
    if still > 0:
        # Largest motion here and one flow pixel around, either direction:
        # where it is below `still`, the nearer real frame is kept.
        m = None
        for ox, oy in ((0, 0), (1, 0), (-1, 0), (0, 1), (0, -1)):
            q = uv + torch.tensor([ox, oy], dtype=a.dtype, device=a.device).view(1, 2, 1, 1) * inv
            mq = torch.maximum(_sample(fwd, q, flow_mode).norm(dim=1, keepdim=True),
                               _sample(bwd, q, flow_mode).norm(dim=1, keepdim=True))
            m = mq if m is None else torch.maximum(m, mq)
        out = near + (out - near) * _smoothstep(still, 2.0 * still, m)
    return out


def synthesize_mid(a, b, mid0, mid1, mask, t, flow_mode="bilinear", still=0.0):
    """The frame at time t as Kestrel's shader builds it from RIFE's own output:
    midpoint motion (mid0: midpoint -> a, mid1: midpoint -> b, [N,2,h,w] pixels at
    flow size) scaled to t, and the occlusion mask ([N,1,h,w], 1 = from a)."""
    n, _, h, w = a.shape
    fh, fw = mid0.shape[-2:]
    inv = torch.tensor([1.0 / fw, 1.0 / fh], dtype=a.dtype, device=a.device).view(1, 2, 1, 1)
    ys = (torch.arange(h, dtype=a.dtype, device=a.device) + 0.5) / h
    xs = (torch.arange(w, dtype=a.dtype, device=a.device) + 0.5) / w
    uv = torch.stack(torch.meshgrid(xs, ys, indexing="xy"), 0).unsqueeze(0).expand(n, -1, -1, -1)
    t = torch.as_tensor(t, dtype=a.dtype, device=a.device).view(-1, 1, 1, 1)
    near = torch.where(t < 0.5, a, b)
    m0 = _sample(mid0, uv, flow_mode) * inv
    m1 = _sample(mid1, uv, flow_mode) * inv
    mk = _sample(mask, uv, flow_mode)
    xa = uv + 2.0 * t * m0
    xb = uv + 2.0 * (1.0 - t) * m1
    inside = lambda p: ((p >= 0) & (p <= 1)).all(dim=1, keepdim=True).to(a.dtype)  # noqa: E731
    wa = (1.0 - t) * mk * inside(xa)
    wb = t * (1.0 - mk) * inside(xb)
    s = wa + wb
    out = (_sample(a, xa) * wa + _sample(b, xb) * wb) / s.clamp_min(1e-4)
    out = torch.where(s > 1e-4, out, near)
    if still > 0:
        m = (_sample(mid1, uv, flow_mode) - _sample(mid0, uv, flow_mode)).norm(dim=1, keepdim=True)
        out = near + (out - near) * _smoothstep(still, 2.0 * still, m)
    return out


def midpoint_to_motion(flow):
    """RIFE's two midpoint flows [N,4,h,w] -> (fwd, bwd) as Kestrel's TensorRT back end makes them."""
    v = flow[:, 2:4] - flow[:, 0:2]
    return v, -v


def read_pfm(path):
    """PFM (rows bottom to top) -> [1,3,H,W] float tensor."""
    import numpy as np

    with open(path, "rb") as f:
        kind = f.readline().strip()
        w, h = (int(x) for x in f.readline().split())
        scale = float(f.readline())
        data = np.fromfile(f, dtype="<f4" if scale < 0 else ">f4")
    ch = 3 if kind == b"PF" else 1
    img = data.reshape(h, w, ch)[::-1].copy()
    return torch.from_numpy(img).permute(2, 0, 1).unsqueeze(0)
