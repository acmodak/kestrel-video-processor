#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fine-tune a RIFE motion network for Kestrel on film-like examples.

The network only measures motion; Kestrel builds the in-between frames itself
(src/gpu/synth.cpp). So the loss is computed on the frames *Kestrel* would
build from the network's motion (kestrel_synth.py, checked against the
engine), compared with the real in-between frames from make_dataset.py.

    python3 tools/train/train.py --rife-dir Practical-RIFE --data data/film --out runs/film1

Start from a pretrained model (the default: the checkout's train_log), keep
the learning rate small, and watch the validation lines: "model" must end up
above both baselines ("repeat" shows the nearer real frame, "blend" mixes the
two) and above where it started. The best weights by validation are saved as
runs/<name>/flownet.pkl; export them with

    python3 tools/export_rife_onnx.py --rife-dir Practical-RIFE --weights runs/film1/flownet.pkl --check
"""

import argparse
import json
import math
import os
import random
import sys
import time

import torch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import Examples, charbonnier, load_network, rebuild, save_weights, score  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rife-dir", required=True, help="Practical-RIFE or ECCV2022-RIFE checkout with a model")
    ap.add_argument("--weights", help="start from this flownet.pkl instead of the checkout's")
    ap.add_argument("--random-weights", action="store_true", help="start from scratch (tests only; needs far more data)")
    ap.add_argument("--data", required=True, help="folder made by make_dataset.py")
    ap.add_argument("--out", required=True)
    ap.add_argument("--epochs", type=int, default=20)
    ap.add_argument("--max-steps", type=int, default=0, help="stop after this many steps (0: no limit)")
    ap.add_argument("--batch", type=int, default=8)
    ap.add_argument("--lr", type=float, default=2e-5)
    ap.add_argument("--grain", type=float, default=0.02, help="largest grain added to the inputs (PQ)")
    ap.add_argument("--confidence", type=float, default=0.5, help="Kestrel's interp.confidence")
    ap.add_argument("--val-batches", type=int, default=0, help="limit validation (0: all)")
    ap.add_argument("--device", default="cuda" if torch.cuda.is_available() else "cpu")
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()

    random.seed(a.seed)
    torch.manual_seed(a.seed)
    os.makedirs(a.out, exist_ok=True)
    dev = torch.device(a.device)
    kind, net, wrapper = load_network(a.rife_dir, a.weights, a.random_weights)
    net.to(dev).train()
    train = Examples(os.path.join(a.data, "train"), augment=True, grain=a.grain)
    val = Examples(os.path.join(a.data, "val"))
    if len(train) == 0:
        sys.exit(f"no training examples in {a.data}/train (run make_dataset.py first)")
    tl = torch.utils.data.DataLoader(train, batch_size=a.batch, shuffle=True, drop_last=len(train) > a.batch,
                                     num_workers=a.workers, pin_memory=dev.type == "cuda")
    vl = torch.utils.data.DataLoader(val if len(val) else train, batch_size=a.batch, num_workers=a.workers)
    steps_total = a.max_steps or a.epochs * max(1, len(tl))
    opt = torch.optim.AdamW(net.parameters(), lr=a.lr, weight_decay=1e-4)
    sched = torch.optim.lr_scheduler.LambdaLR(opt, lambda s: 0.5 * (1 + math.cos(math.pi * min(s / steps_total, 1.0))))
    use_amp = dev.type == "cuda"
    scaler = torch.amp.GradScaler("cuda", enabled=use_amp)
    log = open(os.path.join(a.out, "log.jsonl"), "a")

    def validate(step):
        net.eval()
        r = score(wrapper, vl, dev, a.confidence, a.val_batches or None)
        net.train()
        r["step"] = step
        log.write(json.dumps({"val": r}) + "\n")
        log.flush()
        print(f"step {step}: validation PSNR model {r['model']:.2f} dB, repeat {r['repeat']:.2f}, "
              f"blend {r['blend']:.2f}; per t {', '.join(f'{v:.2f}' for v in r.get('per_t', []))}", flush=True)
        return r["model"]

    print(f"{kind} RIFE on {dev}; {len(train)} training / {len(val)} validation examples; {steps_total} steps")
    best = validate(0)
    start_score = best
    save_weights(net, os.path.join(a.out, "flownet.pkl"))
    step, t0 = 0, time.time()
    done = False
    for epoch in range(a.epochs if not a.max_steps else 10 ** 9):
        for a_img, b_img, targets, ts, _, _ in tl:
            a_img, b_img = a_img.to(dev, non_blocking=True), b_img.to(dev, non_blocking=True)
            targets, ts = targets.to(dev, non_blocking=True), ts.to(dev, non_blocking=True)
            with torch.autocast(dev.type, enabled=use_amp):
                pred = rebuild(wrapper, a_img, b_img, ts, a.confidence)
            loss = charbonnier(pred.float() - targets)
            opt.zero_grad(set_to_none=True)
            scaler.scale(loss).backward()
            scaler.unscale_(opt)
            torch.nn.utils.clip_grad_norm_(net.parameters(), 1.0)
            scaler.step(opt)
            scaler.update()
            sched.step()
            step += 1
            if step % 20 == 0 or step == 1:
                log.write(json.dumps({"step": step, "loss": loss.item(), "lr": sched.get_last_lr()[0]}) + "\n")
                log.flush()
                print(f"step {step}/{steps_total}: loss {loss.item():.5f} ({(time.time() - t0) / step:.2f} s/step)",
                      flush=True)
            if step >= steps_total:
                done = True
                break
        v = validate(step)
        if v > best:
            best = v
            save_weights(net, os.path.join(a.out, "flownet.pkl"))
        save_weights(net, os.path.join(a.out, "last.pkl"))
        if done:
            break
    json.dump({"rife": kind, "start_psnr": start_score, "best_psnr": best, "steps": step, "args": vars(a)},
              open(os.path.join(a.out, "summary.json"), "w"), indent=2)
    print(f"done: validation {start_score:.2f} -> {best:.2f} dB; best weights in {a.out}/flownet.pkl")


if __name__ == "__main__":
    main()
