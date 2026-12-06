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
| Per-frame log: A, B, t, synthesised?, flow used?, fallback, peak, target, timings | `{"cmd":"trace","path":"/tmp/trace.jsonl"}` (empty path stops) |
| Save a stage as a PFM image | `{"cmd":"tap","stage":"working|flow|synth|final","path":"/tmp/x.pfm"}` |
| Switch a stage off | `{"cmd":"bypass","interp":true}` (also `tonemap`, `warp`, `lut`) |
| Hold the picture / step | `{"cmd":"freeze","on":true}`, `{"cmd":"step","n":1}` |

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
