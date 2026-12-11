# Training a motion model for Kestrel

Kestrel uses a neural network for one job in motion interpolation: measuring
how things move between two frames. It then builds the in-between frames
itself, at full resolution (`src/gpu/synth.cpp`). The stock RIFE models were
trained on ordinary web video for their own way of building frames; these
tools fine-tune one for what Kestrel actually does:

- **film**: 24p frames with a film shutter's motion blur and grain;
- **Kestrel's input**: PQ-encoded BT.2020 pictures at the motion size
  (`interp.flow_width`), not 8-bit SDR;
- **Kestrel's frames**: the loss is measured on the frames Kestrel builds
  from the network's motion, at every position it shows (t = 0.2, 0.4, 0.6,
  0.8 for 24 → 120 Hz), not at the midpoint only.

```
high-frame-rate clips ──make_dataset.py──▶ examples ──train.py──▶ flownet.pkl
                                                         │
                     evaluate.py ◀──────────────────────┘
                                                         │
          export_rife_onnx.py --weights ──▶ rife.onnx ──trtexec──▶ engine ──▶ Kestrel
```

Everything here is in `tools/train/` (Python, separate from the engine) and
needs `pip install torch numpy onnx onnxruntime` and FFmpeg.

## 1. Footage

Training needs real in-between frames, so it learns from high-frame-rate
footage. **120 fps** (or 119.88) is ideal: four real frames between two film
frames, exactly where Kestrel shows them at 120 Hz. 240 fps works too. Many
phones and cameras shoot it. Public high-frame-rate research datasets also
exist; check each one's licence before training on it.

Other rates are used as well, with some loss:

| Footage | A to B | Real frames in between (t) |
|---|---|---|
| 120 / 119.88, 240 | 1/24 s | 4 at 0.2, 0.4, 0.6, 0.8 |
| 1000 | 42 frames (1/23.8 s) | 4 at 0.19, 0.40, 0.60, 0.81 |
| 60 / 59.94 | 3 frames (1/20 s) | 2 at 1/3, 2/3 (each used twice) |
| below 36 fps | not used | |

When A and B are further apart than 1/24 s, the frames are scaled down by
the excess (60 fps: to 83 %) so motion per example still matches a film's.
60 fps footage never shows the network the hardest positions (0.4 and 0.6),
so treat it as extra material next to 120 fps footage, not instead of it.

What helps most is variety that looks like films: camera pans and dolly
moves, people walking past each other (occlusion), fast hands, foliage,
water, rain, credits rolling, dark scenes, very bright highlights. An hour
of varied footage is a reasonable start. Keep footage you will judge the
result on (on your projector) out of training.

## 2. Examples: `make_dataset.py`

```sh
python3 tools/train/make_dataset.py --out data/film clips/*.mp4
```

For each window it takes two frames 1/24 s apart (A and B; the nearest whole
frame for other rates, see above) and the real frames in between, then:

- **film motion blur:** averages the frames a 24p shutter would have exposed
  (`--shutter 180` degrees), in linear light; the in-between targets get the
  same blur;
- **Kestrel's working format:** SDR footage is placed at a random white level
  (`--white 100 200` nits) and converted to PQ / BT.2020; HDR (PQ) footage is
  used as it is;
- **the size the network sees:** frames are scaled so motion in pixels
  matches what Kestrel meets: a `--source-width 3840` film measured at
  `--flow-width 1920` (the defaults, Kestrel's default motion width) is seen
  at half size, so 4K footage is halved too;
- random `--crop 256` crops, skipping still ones; the last `--val-fraction`
  (10 %) of each clip is kept for validation only.

Grain, flips and playing backwards are added during training, different each
time.

## 3. Fine-tuning: `train.py`

```sh
python3 tools/train/train.py --rife-dir Practical-RIFE --data data/film --out runs/film1
```

It starts from the model in the checkout (`train_log/`, e.g. RIFE 4.25; see
`docs/build.md`), adds grain to the inputs (`--grain`), measures the network's
motion, rebuilds the in-between frames with a PyTorch copy of Kestrel's
synthesis (`kestrel_synth.py`), and compares them with the real ones.

Each epoch prints validation PSNR (dB, on PQ values):

```
step 1200: validation PSNR model 36.10 dB, repeat 32.88, blend 34.79; per t 37.9, 35.0, 35.1, 37.8
```

- **model** must end above **repeat** (what Kestrel shows without
  interpolation) and **blend** (a cross-fade), and above its own step-0 value
  (the model you started from). Otherwise the run has not helped.
- **per t** is the four targets in order (0.2 … 0.8 for 120 fps footage);
  the middle two are the hardest. With 60 fps footage in the mix, the columns
  average examples whose targets sit at slightly different t.

The best weights by validation are saved as `runs/film1/flownet.pkl`
(`last.pkl` is the latest), with `log.jsonl` and `summary.json`.

Settings worth knowing: `--lr` (2e-5; fine-tuning wants it small),
`--batch` (8), `--epochs` or `--max-steps`, `--confidence` (match
Kestrel's `interp.confidence`).

**Hardware.** An Nvidia GPU. 256-pixel crops at batch 8 should fit in 12 GB
(an estimate: lower `--batch` if it runs out of memory). On an RTX 3060 a
useful fine-tune takes hours to a day or two depending on the amount of
footage (also an estimate). A rented cloud GPU is faster; only the
`runs/` folder needs to come back. Training on a CPU works but only for
testing the tools.

## 4. Judging it: `evaluate.py`

```sh
python3 tools/train/evaluate.py --rife-dir Practical-RIFE --data data/film --weights runs/film1/flownet.pkl
```

Prints the starting model ("checkout"), each `--weights` file, and the two
baselines on the validation examples, all scored as Kestrel would use them.
Numbers are a guide; the real test is watching it.

## 5. Into Kestrel

Export, check and build exactly as for a downloaded model (`docs/build.md`),
with `--weights`:

```sh
python3 tools/export_rife_onnx.py --rife-dir Practical-RIFE --weights runs/film1/flownet.pkl \
        --out film1.onnx --width 1920 --height 1080 --check
trtexec --onnx=film1.onnx --fp16 --saveEngine=/var/lib/kestrel/film1_1920x1080.engine
```

and point `interp.model_path` at the engine. Compare it with the stock model
on your projector on the same scenes (the debug tab's freeze and step help).

## How the pieces are checked

- **The synthesis copy matches the engine.** `kestreld --tap
  synthset:/tmp/ss@20` saves both frames, both motion fields, t and the
  frame the engine built; `tools/train/check_synth.py /tmp/ss` rebuilds it in
  PyTorch and compares. On a clip moving 14.6 px per frame they agree to
  2.4e-5 on average (within one 16-bit float step); with the motion zeroed
  the difference is 500 times larger, so the check does tell a wrong copy
  from a right one.
- **Example timing and shutter** (`tests/tools/test_train_tools.py`): frames
  numbered by their index come out exactly where they should, with the right
  shutter weights, at 120, 119.88 and 240 fps.
- **The whole chain** was run on small synthetic 120 fps clips on a CPU:
  examples, 150 training steps (validation rose from 33.4 to 34.5 dB from
  random weights), evaluation, and export of the trained weights with the
  ONNX check passing. Real fine-tuning, from a pretrained model on real
  footage, has not been run yet.

## Publishing

Kestrel's policy is that trained models are published openly, with the
training data sources and scripts needed to reproduce them where their
licences allow (`CONTRIBUTING.md`). RIFE's code and models are MIT-licensed;
check the footage's licences before sharing weights trained on it.
