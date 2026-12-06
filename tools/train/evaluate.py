#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare motion models on held-out examples, scored as Kestrel would use them.

    python3 tools/train/evaluate.py --rife-dir Practical-RIFE --data data/film \\
            --weights runs/film1/flownet.pkl

Prints mean PSNR (dB, on PQ values) of the in-between frames Kestrel builds
with each model ("checkout" is the model in --rife-dir, then each --weights),
and two baselines: "repeat" (show the nearer real frame, what Kestrel does
without interpolation) and "blend" (cross-fade). Per-t columns are the four
in-between positions.
"""

import argparse
import os
import sys

import torch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import Examples, load_network, score  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rife-dir", required=True)
    ap.add_argument("--data", required=True)
    ap.add_argument("--split", default="val")
    ap.add_argument("--weights", nargs="*", default=[])
    ap.add_argument("--no-checkout", action="store_true", help="skip the checkout's own model")
    ap.add_argument("--random-weights", action="store_true", help="tests only")
    ap.add_argument("--confidence", type=float, default=0.5)
    ap.add_argument("--batch", type=int, default=8)
    ap.add_argument("--device", default="cuda" if torch.cuda.is_available() else "cpu")
    a = ap.parse_args()
    dev = torch.device(a.device)
    data = Examples(os.path.join(a.data, a.split))
    if not len(data):
        sys.exit(f"no examples in {a.data}/{a.split}")
    loader = torch.utils.data.DataLoader(data, batch_size=a.batch)
    rows = []
    models = ([] if a.no_checkout else [("checkout", None)]) + [(w, w) for w in a.weights]
    base = None
    for name, w in models:
        _, net, wrapper = load_network(a.rife_dir, w, a.random_weights and w is None)
        net.to(dev).eval()
        r = score(wrapper, loader, dev, a.confidence)
        base = base or r
        rows.append((name, r["model"], r.get("per_t", [])))
    if base is None:
        base = score(None, loader, dev, a.confidence)
    print(f"{len(data)} examples ({a.split}); PSNR in dB, higher is better")
    print(f"{'model':40s} {'all':>7s}  per t")
    for name, v, pt in rows:
        print(f"{os.path.basename(os.path.dirname(name)) + '/' + os.path.basename(name) if os.sep in name else name:40s} "
              f"{v:7.2f}  {'  '.join(f'{x:.2f}' for x in pt)}")
    print(f"{'repeat (no interpolation)':40s} {base['repeat']:7.2f}")
    print(f"{'blend (cross-fade)':40s} {base['blend']:7.2f}")


if __name__ == "__main__":
    main()
