# Motion interpolation

## How it works

For film at 24 → 120 Hz each pair of source frames needs four in-between
frames (t = 0.2, 0.4, 0.6, 0.8).

1. **Motion estimation, once per pair, at reduced resolution**
   (`interp.flow_width`): forward motion A → B and backward motion B → A.
   Back ends: `cpu` (coarse-to-fine Lucas-Kanade, runs anywhere, the quality
   floor), `tensorrt` (RIFE, the quality target), `nvof` (planned).
2. **Synthesis at full resolution on the GPU** (`src/gpu/synth.cpp`): each
   output pixel finds where it was in A and in B under locally straight motion,
   both are sampled, and they are blended by time and by a forward/backward
   consistency check. Where neither side is trustworthy (occlusions, text,
   thin patterns), the nearer real frame is shown instead.
3. **Never across a cut:** the look-ahead knows where scene cuts are.

`interp.strength` below 1 keeps some of the film's cadence; `interp.confidence`
sets how readily it falls back.

## Try it offline first

`tools/interp_prototype.py` runs RIFE on your own clips and compares:

- `full` — RIFE at full resolution for every in-between frame (reference);
- `per-t` — RIFE at `--flow-width` per in-between frame, pictures at full resolution;
- `once` — RIFE once per pair at `--flow-width`, straight-line motion for the rest
  (what the engine does).

```sh
pip install torch numpy
git clone https://github.com/hzwer/Practical-RIFE   # add the model to train_log/
python3 tools/interp_prototype.py --rife-dir Practical-RIFE \
    --input film_4k_hdr.mkv --start 1000 --frames 48 --factor 5 --out out/
```

It prints the time per frame and PSNR of the fast methods against `full`, and
writes lossless files plus a side-by-side `compare.mkv` (HDR10 tags kept).
`--selftest` checks the code without a model or video.

## Known limits

- The CPU estimator struggles with areas that have no detail along the
  direction of motion (aperture problem), visible as small tears at edges.
  RIFE does not have this weakness.
- The TensorRT path currently copies frames through host memory; zero-copy
  Vulkan/CUDA sharing is planned.
