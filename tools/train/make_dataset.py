#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turn high-frame-rate footage into training examples for 24p interpolation.

From footage shot at a whole multiple of 24 fps (120, 240, 119.88...), each
example holds two "film" frames A and B, 1/24 s apart, and the real frames in
between at t = 1/5, 2/5, 3/5, 4/5 (what Kestrel shows at 120 Hz).

Other rates work too (59.94, 60, 1000...): B is the whole frame nearest 1/24 s
after A, at least 2 frames on (60 fps: 3 frames, 1/20 s; see film_gap()); the
targets are the real frames nearest those positions, with their true t; and
the frames are scaled down by the gap's excess over 1/24 s, so motion per
example still matches a film's. When there are fewer real frames in between
than --targets (60 fps: 2), they are repeated to keep every example the same
shape.

    input  A  (t = 0)   B  (t = 1)
    target T1..T4       the frames the network's motion must let Kestrel rebuild

Every frame is made to look like what Kestrel feeds its motion network:

  * film motion blur: a 24p shutter (180 degrees by default) is simulated by
    averaging the high-frame-rate frames it would have exposed, in linear light;
  * Kestrel's working format: PQ-encoded BT.2020 RGB, with SDR footage placed
    at a random white level (so the model sees the brightness range films use);
  * the size the network works at: frames are scaled to --flow-width (Kestrel's
    interp.flow_width), so motion in pixels matches what it will meet.

Grain, flips and time reversal are added while training (fresh each time).

    python3 tools/train/make_dataset.py --out data/film clips/*.mp4

Examples are random crops saved as .npz (uint16 PQ). The last --val-fraction
of each clip goes to data/film/val, so validation never sees training frames.
"""

import argparse
import json
import os
import random
import subprocess
import sys

import numpy as np

# ---- colour -------------------------------------------------------------------------

M1, M2 = 2610 / 16384, 2523 / 4096 * 128
C1, C2, C3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
BT709_TO_2020 = np.array([[0.6274, 0.3293, 0.0433],
                          [0.0691, 0.9195, 0.0114],
                          [0.0164, 0.0880, 0.8956]], dtype=np.float32)


def pq_to_nits(v):
    p = np.power(np.clip(v, 0, 1), 1 / M2)
    return 10000 * np.power(np.maximum(p - C1, 0) / (C2 - C3 * p), 1 / M1)


def nits_to_pq(n):
    y = np.power(np.clip(n, 0, 10000) / 10000, M1)
    return np.power((C1 + C2 * y) / (1 + C3 * y), M2)


def to_linear(rgb, hdr, white):
    """Code values (H,W,3, 0..1) -> linear BT.2020 light in nits."""
    if hdr:
        return pq_to_nits(rgb)
    lin = np.power(np.clip(rgb, 0, 1), 2.4) * white  # BT.1886 on a perfect display
    return lin @ BT709_TO_2020.T


# ---- video ---------------------------------------------------------------------------

def probe(path):
    out = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                          "stream=width,height,avg_frame_rate,r_frame_rate,color_transfer,color_space",
                          "-of", "json", path], capture_output=True, text=True, check=True)
    s = json.loads(out.stdout)["streams"][0]
    num, den = (int(x) for x in (s.get("r_frame_rate") or s["avg_frame_rate"]).split("/"))
    return {"w": s["width"], "h": s["height"], "fps": num / den,
            "hdr": s.get("color_transfer") == "smpte2084", "bt2020": "2020" in (s.get("color_space") or "")}


def frames(path, info, width):
    """Yield frames as float32 (H,W,3) code values 0..1, scaled to `width`."""
    height = int(round(info["h"] * width / info["w"] / 2)) * 2
    matrix = "bt2020" if info["bt2020"] else "bt709"
    cmd = ["ffmpeg", "-v", "error", "-i", path, "-vf",
           f"scale={width}:{height}:flags=lanczos:in_color_matrix={matrix}:in_range=tv:out_range=pc",
           "-pix_fmt", "rgb48le", "-f", "rawvideo", "-"]
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE)
    n = width * height * 3
    try:
        while True:
            buf = p.stdout.read(n * 2)
            if len(buf) < n * 2:
                break
            yield np.frombuffer(buf, dtype="<u2").reshape(height, width, 3).astype(np.float32) / 65535.0
    finally:
        p.stdout.close()
        p.wait()


# ---- examples ------------------------------------------------------------------------

def shutter_weights(centre, width):
    """Frame indices and weights of a box exposure `width` frames long centred on `centre`."""
    lo, hi = centre - width / 2, centre + width / 2
    out = []
    for j in range(int(np.floor(lo + 0.5)), int(np.ceil(hi - 0.5)) + 1):
        w = max(0.0, min(hi, j + 0.5) - max(lo, j - 0.5))
        if w > 1e-6:
            out.append((j, w))
    s = sum(w for _, w in out)
    return [(j, w / s) for j, w in out]


def film_gap(fps, film_fps=24.0):
    """Source frames between A and B, and how much to scale the picture.

    The gap is the whole number of frames nearest one film frame (at least 2),
    or the next one up when the nearest is more than 5 % short of it (so the
    picture is never enlarged by more than that). A gap longer than 1/film_fps
    carries more motion than a film frame does, so the picture is scaled by
    1/excess to keep motion per example the same (1 for whole multiples).
    """
    k_exact = fps / film_fps
    k = max(2, int(np.floor(k_exact + 0.5)))
    if k_exact / k > 1.05:
        k += 1
    if k_exact < 1.5:
        raise ValueError(f"{fps:.3f} fps is too slow: needs at least {1.5 * film_fps:.0f} fps")
    scale = 1.0 if abs(k_exact / k - 1) <= 0.002 else k_exact / k  # 119.88 counts as 120
    return k, scale


def windows(frame_iter, fps, *, film_fps=24.0, targets=4, shutter=180.0, stride_s=0.25):
    """Yield (frames_needed -> exposure) plans and the exposed frames for each example.

    Yields dicts {"start": index of A, "ts": [...], "exposures": [linear frames...]}
    where exposures[0] is A, exposures[-1] is B and the rest are the targets.
    `frame_iter` yields linear frames (H,W,3) in display order. See film_gap()
    for rates that are not whole multiples of film_fps.
    """
    k, _ = film_gap(fps, film_fps)
    width = max(fps * (shutter / 360.0) / film_fps, 1.0)  # exposure, in source frames
    stride = max(1, int(round(stride_s * fps)))
    # Each target is the real frame nearest its ideal position; its t is where it really is.
    ideal = [(i + 1) / (targets + 1) for i in range(targets)]
    picks = [min(max(int(round(t * k)), 1), k - 1) for t in ideal]
    ts = [j / k for j in picks]
    positions = [0.0] + [float(j) for j in picks] + [float(k)]
    plans = [shutter_weights(p, width) for p in positions]
    lo = min(j for pl in plans for j, _ in pl)
    hi = max(j for pl in plans for j, _ in pl)
    buf = {}
    start = -lo  # first A whose exposure starts at frame 0
    for idx, f in enumerate(frame_iter):
        buf[idx] = f
        while start + hi <= idx:
            exps = []
            for pl in plans:
                acc = None
                for j, w in pl:
                    acc = buf[start + j] * w if acc is None else acc + buf[start + j] * w
                exps.append(acc)
            yield {"start": start, "ts": ts, "exposures": exps}
            start += stride
        for old in [i for i in buf if i < start + lo]:
            del buf[old]


def crops(exposures, size, count, rng, min_motion):
    """Random crops (count) of the stacked exposures; skip ones without motion."""
    h, w = exposures[0].shape[:2]
    if h < size or w < size:
        return []
    stack = np.stack(exposures)  # (F,H,W,3)
    out = []
    for _ in range(count * 4):
        if len(out) == count:
            break
        y, x = rng.randrange(0, h - size + 1), rng.randrange(0, w - size + 1)
        c = stack[:, y:y + size, x:x + size]
        if np.abs(c[0] - c[-1]).mean() < min_motion:
            continue
        out.append(c)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("videos", nargs="+")
    ap.add_argument("--out", required=True)
    ap.add_argument("--flow-width", type=int, default=1920, help="Kestrel's interp.flow_width (default 1920)")
    ap.add_argument("--source-width", type=int, default=3840,
                    help="width of the films this is for (motion scales by flow-width / source-width)")
    ap.add_argument("--shutter", type=float, default=180.0, help="film shutter angle in degrees")
    ap.add_argument("--targets", type=int, default=4, help="in-between frames (4 for 120 Hz)")
    ap.add_argument("--crop", type=int, default=256)
    ap.add_argument("--crops", type=int, default=4, help="crops per example window")
    ap.add_argument("--stride", type=float, default=0.25, help="seconds between example windows")
    ap.add_argument("--white", type=float, nargs=2, default=[100, 200],
                    help="SDR footage: white level range in nits")
    ap.add_argument("--min-motion", type=float, default=0.003, help="skip crops whose A and B barely differ (PQ)")
    ap.add_argument("--val-fraction", type=float, default=0.1)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()

    rng = random.Random(a.seed)
    os.makedirs(os.path.join(a.out, "train"), exist_ok=True)
    os.makedirs(os.path.join(a.out, "val"), exist_ok=True)
    counts = {"train": 0, "val": 0}
    for path in a.videos:
        info = probe(path)
        try:
            gap, gap_scale = film_gap(info["fps"])
        except ValueError as e:
            print(f"{path}: skipped: {e}", file=sys.stderr)
            continue
        # Footage scaled so its motion in pixels matches a film of --source-width
        # seen at --flow-width: the same field of view spans flow-width pixels.
        # gap_scale < 1 when A and B are further apart than one film frame.
        width = int(round(a.flow_width * gap_scale * info["w"] / max(a.source_width, info["w"]) / 2)) * 2
        width = min(max(width, a.crop), info["w"])
        white = rng.uniform(*a.white)
        n_frames = None
        try:
            out = subprocess.run(["ffprobe", "-v", "error", "-count_packets", "-select_streams", "v:0",
                                  "-show_entries", "stream=nb_read_packets", "-of", "csv=p=0", path],
                                 capture_output=True, text=True)
            n_frames = int(out.stdout.strip())
        except (ValueError, OSError):
            pass
        val_from = int(n_frames * (1 - a.val_fraction)) if n_frames else None
        lin = (to_linear(f, info["hdr"], white) for f in frames(path, info, width))
        made = 0
        try:
            for wdw in windows(lin, info["fps"], targets=a.targets, shutter=a.shutter, stride_s=a.stride):
                split = "val" if val_from is not None and wdw["start"] >= val_from else "train"
                pq = [nits_to_pq(e).astype(np.float32) for e in wdw["exposures"]]
                for c in crops(pq, a.crop, a.crops, rng, a.min_motion):
                    name = f"{os.path.splitext(os.path.basename(path))[0]}_{wdw['start']:06d}_{made:03d}.npz"
                    np.savez(os.path.join(a.out, split, name),
                             frames=np.round(c.transpose(0, 3, 1, 2) * 65535).astype(np.uint16),
                             ts=np.array(wdw["ts"], dtype=np.float32))
                    counts[split] += 1
                    made += 1
        except ValueError as e:
            print(f"{path}: skipped: {e}", file=sys.stderr)
            continue
        print(f"{path}: {info['w']}x{info['h']} @ {info['fps']:.3f} fps {'HDR' if info['hdr'] else 'SDR'} "
              f"-> {width} px wide, A to B {gap} frames ({gap / info['fps'] * 1000:.1f} ms), {made} examples")
    json.dump({"flow_width": a.flow_width, "source_width": a.source_width, "shutter": a.shutter,
               "targets": a.targets, "crop": a.crop, "counts": counts},
              open(os.path.join(a.out, "dataset.json"), "w"), indent=2)
    print(f"{counts['train']} training and {counts['val']} validation examples in {a.out}")


if __name__ == "__main__":
    main()
