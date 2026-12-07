# Debugging the pipeline

Everything below is also on the web UI's Debug tab.

## Offline runs

File outputs never drop frames and wait for motion estimation, so runs are
repeatable:

```sh
kestreld -c config/kestrel.json -i file:clip.mkv -o y4m:/tmp/out.y4m -n 240 -v
mpv /tmp/out.y4m        # or: ffmpeg -i /tmp/out.y4m frame%04d.png
```

## Talking to a running engine

```sh
echo '{"cmd":"status"}' | socat - UNIX-CONNECT:/run/kestrel/kestreld.sock | jq .
curl -s http://box:8080/api/status | jq .timings_ms
```

| Need | Command |
|---|---|
| Per-stage time (ms/frame) | `{"cmd":"timings"}` |
| Per-frame log: A, B, t, synthesised?, flow used?, fallback, peak, target, cut, shot return, scene floor, timings | `{"cmd":"trace","path":"/tmp/trace.jsonl"}` (empty path stops) |
| Save a stage as a PFM image | `{"cmd":"tap","stage":"working|flow|synth|final","path":"/tmp/x.pfm"}` |
| Save one synthesis step completely (both frames, both motion fields, result, t) | `{"cmd":"tap","stage":"synthset","path":"/tmp/ss"}` → `/tmp/ss.{a,b,out,fwd,bwd}.pfm` + `/tmp/ss.json` |
| Switch a stage off | `{"cmd":"bypass","interp":true}` (also `tonemap`, `warp`, `lut`) |
| Hold the picture / step | `{"cmd":"freeze","on":true}`, `{"cmd":"step","n":1}` |

For offline runs, which finish too quickly to tap over the socket, use
`kestreld --tap STAGE:PATH@N` (taken once N frames have been shown), e.g.
`--tap synthset:/tmp/ss@20`; `tools/train/check_synth.py /tmp/ss` then checks
the training tools' copy of the synthesis against it (`docs/training.md`).

Tapped images are linear float files in the working space (BT.2020 / PQ code
values); the `flow` tap holds motion x / y (pixels at flow resolution) in red and
green and the forward/backward inconsistency in blue.

## Reading a trace

```sh
jq -r 'select(.fallback) | "\(.out) \(.fallback)"' /tmp/trace.jsonl | sort -k2 | uniq -c -f1
jq -s 'map(.ms.frame) | max' /tmp/trace.jsonl
```

- `fallback: "flow-late"` — motion estimation did not finish in time: lower
  `interp.flow_width` or use the TensorRT back end.
- `fallback: "scene-cut"` — expected: no blending across cuts.
- `ms.frame` above the refresh period — the present loop is too slow.

When reporting a problem, attach a trace and a few taps from the moment.

## Smoke tests and CI

`scripts/ci-smoke.sh build` runs the engine end to end without a screen and
prints PASS or FAIL per check: test pattern, HDR10 file with motion
interpolation (counters must show no drops and four of five frames made),
six output frames compared with `tests/data/ref_*.png` (PSNR of at least
45 dB; same driver gives identical frames), a paced real-time run, the control
socket, an X11 window under Xvfb, and Dolby Digital, DTS and DD+ bitstream
round trips. Mismatching frames are saved to `out/got_N.png`.

It runs on any Vulkan driver. On a machine without a GPU it uses Mesa's
software driver (lavapipe), which is far too slow for real time: there the
paced run is reported, not judged. GitHub Actions does exactly this on every
push.

## Known issue: contrast recovery on lavapipe

With `tonemap.contrast_recovery` above 0, libplacebo's output on lavapipe
changes from run to run, with blocky patches (plain FFmpeg with its libplacebo
filter does the same, so it is not Kestrel's code). The smoke tests turn
contrast recovery off for that reason. On a real GPU, if you see flickering
blocks in bright detail, set contrast recovery to 0 and report it with a `tap`
of the frame.

