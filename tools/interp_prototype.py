#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline motion-interpolation prototype: is "motion at low resolution,
pictures at full resolution" good enough at 4K?

Runs RIFE on a few seconds of a film and writes the interpolated result with
three methods, so they can be compared on a real display and by numbers:

  full      RIFE at full resolution for every in-between frame (reference, slow)
  per-t     RIFE at --flow-width for every in-between frame; flow and occlusion
            mask scaled up, warping/blending done at full resolution
  once      RIFE at --flow-width once per frame pair (t = 0.5); the other
            in-between frames assume straight-line motion. This is what the
            Kestrel engine does in real time.

Usage (on the PC with the Nvidia card):
  git clone https://github.com/hzwer/Practical-RIFE   # then put the model in train_log/
  python3 tools/interp_prototype.py --rife-dir Practical-RIFE \\
      --input film_4k_hdr.mkv --start 600 --frames 48 --factor 5 --out out/

Outputs lossless FFV1 files (HDR10 tags kept), a side-by-side comparison and
per-frame PSNR of each fast method against the full-resolution reference.

  python3 tools/interp_prototype.py --selftest     # no model or video needed
"""

import argparse
import json
import os
import subprocess
import sys
import time

import torch
import torch.nn.functional as F

DEV = torch.device("cuda" if torch.cuda.is_available() else "cpu")


# ---- models -------------------------------------------------------------------------

class RifeModel:
    """Adapter over Practical-RIFE's IFNet (v4.x): returns flows and mask at time t.

    flow: [B,4,H,W] in pixels; channels 0:2 = motion from t to frame 0, 2:4 = t to frame 1
    mask: [B,1,H,W] in 0..1, weight of the frame-0 warp (occlusion reasoning)
    """

    def __init__(self, rife_dir):
        sys.path.insert(0, os.path.abspath(rife_dir))
        from train_log.RIFE_HDv3 import Model  # noqa: E402  (from the Practical-RIFE checkout)
        m = Model()
        m.load_model(os.path.join(rife_dir, "train_log"), -1)
        m.eval()
        m.device()
        self.net = m.flownet
        self.name = "rife"

    @torch.no_grad()
    def estimate(self, img0, img1, t):
        h, w = img0.shape[-2:]
        ph, pw = (64 - h % 64) % 64, (64 - w % 64) % 64  # IFNet wants multiples of 64
        x = torch.cat([F.pad(img0, (0, pw, 0, ph)), F.pad(img1, (0, pw, 0, ph))], 1)
        out = self.net(x, t, [8, 4, 2, 1])
        flow_list, mask = out[0], out[1]
        flow = flow_list[-1][..., :h, :w]
        mask = mask[..., :h, :w]
        if mask.min() < 0 or mask.max() > 1:
            mask = torch.sigmoid(mask)
        return flow, mask


class StubModel:
    """Exact flow for a known constant motion (self-test only)."""

    name = "stub"

    def __init__(self, motion_px_at_full, full_width):
        self.motion = motion_px_at_full  # (dx, dy) from frame 0 to 1, at full resolution
        self.full_w = full_width

    def estimate(self, img0, img1, t):
        b, _, h, w = img0.shape
        s = w / self.full_w
        dx, dy = self.motion[0] * s, self.motion[1] * s
        flow = torch.zeros(b, 4, h, w, device=img0.device)
        flow[:, 0], flow[:, 1] = -t * dx, -t * dy                # t -> 0
        flow[:, 2], flow[:, 3] = (1 - t) * dx, (1 - t) * dy      # t -> 1
        return flow, torch.full((b, 1, h, w), 1.0 - t, device=img0.device)


# ---- warping & synthesis --------------------------------------------------------------

_grids = {}


def backwarp(img, flow):
    """Sample img at (x + flow(x)); flow in pixels."""
    b, _, h, w = flow.shape
    key = (h, w, flow.device)
    if key not in _grids:
        ys, xs = torch.meshgrid(torch.arange(h, device=flow.device), torch.arange(w, device=flow.device), indexing="ij")
        _grids[key] = torch.stack([xs, ys], 0).float()[None]
    g = _grids[key] + flow
    gx = g[:, 0] / max(w - 1, 1) * 2 - 1
    gy = g[:, 1] / max(h - 1, 1) * 2 - 1
    return F.grid_sample(img, torch.stack([gx, gy], -1), mode="bilinear", padding_mode="border", align_corners=True)


def synthesize(img0, img1, flow, mask):
    return mask * backwarp(img0, flow[:, 0:2]) + (1 - mask) * backwarp(img1, flow[:, 2:4])


def upscale_flow(flow, mask, h, w):
    sy, sx = h / flow.shape[-2], w / flow.shape[-1]
    f = F.interpolate(flow, size=(h, w), mode="bilinear", align_corners=False)
    f[:, 0::2] *= sx
    f[:, 1::2] *= sy
    m = F.interpolate(mask, size=(h, w), mode="bilinear", align_corners=False)
    return f, m


def downscale(img, width):
    h, w = img.shape[-2:]
    if w <= width:
        return img
    return F.interpolate(img, size=(round(h * width / w / 2) * 2, width), mode="area")


def interpolate_pair(model, img0, img1, ts, method, flow_width):
    h, w = img0.shape[-2:]
    if method == "full":
        return [synthesize(img0, img1, *model.estimate(img0, img1, t)) for t in ts]
    s0, s1 = downscale(img0, flow_width), downscale(img1, flow_width)
    if method == "per-t":
        out = []
        for t in ts:
            f, m = upscale_flow(*model.estimate(s0, s1, t), h, w)
            out.append(synthesize(img0, img1, f, m))
        return out
    if method == "once":
        f05, m05 = upscale_flow(*model.estimate(s0, s1, 0.5), h, w)
        motion = f05[:, 2:4] - f05[:, 0:2]  # frame 0 -> 1, at the midpoint's grid
        out = []
        for t in ts:
            f = torch.cat([-t * motion, (1 - t) * motion], 1)
            # Keep RIFE's occlusion reasoning, re-weighted for this t.
            a, b = (1 - t) * m05, t * (1 - m05)
            out.append(synthesize(img0, img1, f, a / (a + b + 1e-6)))
        return out
    raise ValueError(method)


# ---- video I/O ------------------------------------------------------------------------

def probe(path):
    out = subprocess.check_output(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                                   "stream=width,height,r_frame_rate,color_transfer,color_primaries",
                                   "-of", "json", path])
    s = json.loads(out)["streams"][0]
    num, den = (int(x) for x in s["r_frame_rate"].split("/"))
    return s["width"], s["height"], num / den, s.get("color_transfer", ""), s.get("color_primaries", "")


def read_frames(path, start, count, w, h):
    cmd = ["ffmpeg", "-v", "error", "-i", path, "-vf", f"select=gte(n\\,{start})", "-vsync", "0",
           "-frames:v", str(count), "-f", "rawvideo", "-pix_fmt", "rgb48le", "-"]
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE)
    size = w * h * 6
    while True:
        buf = p.stdout.read(size)
        if len(buf) < size:
            break
        t = torch.frombuffer(bytearray(buf), dtype=torch.int16).view(h, w, 3).to(torch.int32) & 0xFFFF
        yield (t.float() / 65535.0).permute(2, 0, 1)[None].to(DEV)
    p.wait()


class Writer:
    def __init__(self, path, w, h, fps, hdr):
        tags = ["-color_primaries", "bt2020", "-color_trc", "smpte2084", "-colorspace", "bt2020nc"] if hdr else []
        self.p = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb48le",
                                   "-s", f"{w}x{h}", "-r", f"{fps:.6f}", "-i", "-", "-c:v", "ffv1",
                                   "-pix_fmt", "yuv444p12le", *tags, path], stdin=subprocess.PIPE)

    def write(self, img):
        a = (img[0].clamp(0, 1) * 65535 + 0.5).to(torch.int32).permute(1, 2, 0).cpu()
        self.p.stdin.write(a.to(torch.int16).numpy().tobytes() if hasattr(a, "numpy") else bytes(a))

    def close(self):
        self.p.stdin.close()
        self.p.wait()


def psnr(a, b):
    mse = F.mse_loss(a, b).item()
    return 99.0 if mse <= 1e-12 else 10 * torch.log10(torch.tensor(1.0 / mse)).item()


def sync():
    if DEV.type == "cuda":
        torch.cuda.synchronize()


# ---- runs -----------------------------------------------------------------------------

def run(args):
    w, h, fps, trc, prim = probe(args.input)
    hdr = trc == "smpte2084"
    print(f"{args.input}: {w}x{h} @ {fps:.3f} fps, {'HDR10' if hdr else 'SDR'} -> x{args.factor} "
          f"({fps * args.factor:.3f} fps), motion at {args.flow_width} px, device {DEV}")
    model = RifeModel(args.rife_dir)
    ts = [k / args.factor for k in range(1, args.factor)]
    methods = args.methods.split(",")
    os.makedirs(args.out, exist_ok=True)
    writers = {m: Writer(os.path.join(args.out, f"{m}.mkv"), w, h, fps * args.factor, hdr) for m in methods}
    stats = {m: {"ms": [], "psnr": []} for m in methods}

    prev = None
    for cur in read_frames(args.input, args.start, args.frames, w, h):
        if prev is not None:
            results = {}
            for m in methods:
                sync()
                t0 = time.perf_counter()
                results[m] = interpolate_pair(model, prev, cur, ts, m, args.flow_width)
                sync()
                stats[m]["ms"].append((time.perf_counter() - t0) * 1000 / len(ts))
                writers[m].write(prev)
                for img in results[m]:
                    writers[m].write(img)
            if "full" in results:
                for m in methods:
                    if m != "full":
                        stats[m]["psnr"] += [psnr(a, b) for a, b in zip(results[m], results["full"])]
        prev = cur
    for wr in writers.values():
        wr.close()

    print("\nmethod   ms / in-between frame   PSNR vs full (dB, mean / worst)")
    for m in methods:
        ms = sum(stats[m]["ms"]) / max(len(stats[m]["ms"]), 1)
        p = stats[m]["psnr"]
        ps = f"{sum(p) / len(p):6.2f} / {min(p):6.2f}" if p else "   (reference)"
        print(f"{m:8} {ms:12.1f}            {ps}")
    budget = 1000.0 / (fps * args.factor)
    print(f"\nReal-time budget at {fps * args.factor:.2f} Hz: {budget:.1f} ms per output frame "
          f"(motion estimation runs once per source frame in 'once': {1000 / fps:.1f} ms).")
    if len(methods) > 1:
        cmp = os.path.join(args.out, "compare.mkv")
        inputs = sum((["-i", os.path.join(args.out, f"{m}.mkv")] for m in methods), [])
        subprocess.run(["ffmpeg", "-v", "error", "-y", *inputs, "-filter_complex",
                        f"hstack=inputs={len(methods)}", "-c:v", "ffv1", cmp], check=False)
        print(f"Side by side ({', '.join(methods)}): {cmp}")


def selftest():
    """Checks the warping and both fast methods against a known motion (no model needed)."""
    torch.manual_seed(0)
    h, w = 144, 256
    motion = (6.0, -2.0)
    ys, xs = torch.meshgrid(torch.arange(h).float(), torch.arange(w).float(), indexing="ij")

    def scene(shift):
        x, y = xs - shift[0], ys - shift[1]
        img = 0.5 + 0.2 * torch.sin(x * 0.45) * torch.cos(y * 0.37) + 0.1 * torch.sin((x + y) * 0.21)
        return img.expand(3, h, w)[None].clone().to(DEV)

    img0, img1 = scene((0, 0)), scene(motion)
    model = StubModel(motion, w)
    ts = [0.2, 0.4, 0.6, 0.8]
    truth = [scene((t * motion[0], t * motion[1])) for t in ts]
    ok = True
    for method in ("full", "per-t", "once"):
        outs = interpolate_pair(model, img0, img1, ts, method, flow_width=128)
        # Ignore the border, where content enters from outside the frame.
        b = 12
        worst = min(psnr(o[..., b:-b, b:-b], t[..., b:-b, b:-b]) for o, t in zip(outs, truth))
        good = worst > 35
        ok &= good
        print(f"selftest {method:6}: worst PSNR {worst:5.1f} dB {'ok' if good else 'FAIL'}")
    # And the naive cross-fade must be clearly worse (the test can tell the difference).
    fade = psnr(((1 - 0.4) * img0 + 0.4 * img1)[..., 12:-12, 12:-12], truth[1][..., 12:-12, 12:-12])
    print(f"selftest cross-fade: {fade:5.1f} dB (expected much lower)")
    ok &= fade < 30
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rife-dir", help="Practical-RIFE checkout with the model in train_log/")
    ap.add_argument("--input", help="video file (4K HDR10 recommended)")
    ap.add_argument("--start", type=int, default=0, help="first frame")
    ap.add_argument("--frames", type=int, default=48, help="source frames to process")
    ap.add_argument("--factor", type=int, default=5, help="output frames per source frame (5: 24 -> 120)")
    ap.add_argument("--flow-width", type=int, default=1920, help="motion estimation width for per-t / once")
    ap.add_argument("--methods", default="full,per-t,once")
    ap.add_argument("--out", default="interp_out")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.rife_dir or not a.input:
        ap.error("--rife-dir and --input are required (or use --selftest)")
    run(a)
    return 0


if __name__ == "__main__":
    sys.exit(main())
