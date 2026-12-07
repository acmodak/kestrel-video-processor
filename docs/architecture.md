# Architecture

## Processes

```
browser / phone ──HTTP──► kestrel-ui (Python) ──Unix socket, JSON lines──► kestreld (C++)
                                                                            │
                         capture card / file ──► GPU pipeline ──► display ◄─┘
```

- **kestreld** does everything that touches frames, in real time. C++20,
  libplacebo on Vulkan, FFmpeg, ALSA, DeckLink SDK. Optional hardware
  libraries are found at run time, so one build runs everywhere: Blackmagic's
  driver through the SDK's dispatch code, TensorRT through the RIFE plugin
  (`libkestrel-rife-trt.so`, loaded with `dlopen` only when selected).
- **kestrel-ui** serves the web page and REST API and keeps profiles. If it
  restarts, the picture keeps going.

## Work split by rate

At 24 → 120 Hz only 24 frames per second arrive but 120 must be shown, so work
is split by how often it must run:

| Per source frame (24/s, 41.7 ms) | Per output frame (120/s, 8.3 ms) |
|---|---|
| decode / capture, convert to the working format | synthesise the in-between frame |
| measurements: histogram, bars, subtitles | tone map, gamut map |
| look-ahead tone decisions, scene cuts | scale, deband |
| motion estimation (once per pair) | NLS / keystone warp, masks, 3D LUT, dither, present |

Heavy models (RIFE, future ML grading) belong in the left column.

## Lanes

```
INGEST  (per source frame)       ANALYSIS (worker thread)
source.read → make_working ─────► motion estimation per frame pair
 → small copies → measure          (CPU LK | RIFE/TensorRT | Nvidia OF)
 → bar detector, peak tracker        results attach to the frame record
        ▼                                   │
FRAME RECORDS (look-ahead queue) ◄──────────┘
        ▼  frames with their tone decision are "ready"
PRESENT (per display refresh)
clock → cadence (A, B, t) → synthesis → render (tone map, scale, LUT)
      → warp (NLS / keystone, masks) → present
```

Algorithms only exchange data through `FrameRecord` (`src/app/engine.hpp`). The
present lane never waits in real-time mode: late motion falls back to the
nearest real frame and is counted (`flow_late`); with file outputs it waits, so
offline runs are deterministic.

On a display, only the threads with a deadline get real-time priority
(`src/core/realtime.hpp`): the present loop, the capture thread (DeckLink
callback or V4L2) and the audio writer. Decoding, motion estimation and everything else stay at normal
priority. Kestrel runs on the normal kernel; see `docs/realtime.md`.

## Working format

Every frame is converted once to RGBA16F, BT.2020 primaries, PQ. Measurements,
motion estimation and synthesis all happen in this perceptual space; tone
mapping to the display happens last, so each synthesised frame gets the curve
of its moment.

## Tone mapping

`PeakTracker` (`src/analysis/peak_tracker.cpp`) sees `lookahead` frames ahead:

- scene changes are detected on the incoming side and the state resets on the
  cut's first frame;
- within a scene, the target ramps up before a brighter frame arrives (instant
  attack, slow release), so highlights are never clipped while the curve catches up;
- the next scene never influences the current one;
- shot memory (`tonemap.scene_memory_s`): every hard cut starts a shot, and a
  shot gets a fingerprint (mean max(R,G,B) in a 4 × 4 grid plus the mean tint,
  over its first frames). A cut that lands on a shot seen within the memory
  time joins the shots since then into one scene: the target never falls below
  the brightest of them (each shot's 90th percentile of frame peaks) until a
  cut to a shot that is not recognised.

Frames are measured on a 384-pixel-wide copy (`src/analysis/frame_stats.cpp`),
1024 PQ bins. The bar detector uses whole-frame rows and columns; the
histogram, average and fingerprint are then measured again over the picture
alone (bars plus one row / column of their edge left out), so subtitles in a
bar never move the curve. The per-frame trace (the `trace` command) records
`shot_return` and `scene_floor` next to the peak and target.

The chosen peak is handed to libplacebo as the frame's HDR metadata; libplacebo
applies the selected curve, contrast recovery and gamut mapping.

## Picture shape

`compute_placement` (`src/geometry/placement.cpp`) splits the job in two: a linear
crop → rectangle done by libplacebo's high-quality scalers, and a residual warp
applied by a bicubic compute shader (`src/gpu/warp_pass.cpp`) to the
already-scaled picture. When nothing needs warping, that pass is skipped.

The warp is stored as a map from output position to picture position on a
257 × 145 grid (`src/geometry/warp_map.cpp`), interpolated in the shader. Every
user correction is expressed as a forward displacement ("this point of the
picture moves here"): the 8-point keystone (serendipity shape functions), the
fine grid (Catmull-Rom surface through the points) and the curved-screen terms
are summed and the sum is inverted by fixed-point iteration. Lens distortion
(k1, k2 around a movable centre) and NLS are then applied as inverse maps. The
shader samples bicubically, averages 2 × 2 or 3 × 3 taps where the warp shrinks
the picture, anti-aliases the picture's edges from the map's local scale, and
for panel convergence samples red and blue at shifted positions. Alignment
patterns are generated procedurally at the picture position, so they go
through exactly the same warp as the film.

## Subtitles

The file source lists audio and subtitle tracks (plus sidecar files found next
to the film) and picks them by language (`src/subs/tracks.cpp`). Subtitle
packets are decoded on the demux thread into a `SubtitleRenderer`
(`src/subs/subtitles.cpp`): text events go to libass, image events keep their
decoded bitmaps. The present lane asks for the image at the presentation time,
laid out in output pixels inside the visible area; it is uploaded only when it
changes and composited by the warp pass after tone mapping, encoded for the
output (PQ or SDR gamma, at the chosen brightness, BT.709 → output primaries).
So subtitles never affect the measured brightness, and they follow geometry
correction.

## On-screen menu

`src/osd/menu.cpp` is pure logic: pages of items bound to settings paths; each
key returns a settings patch, applied like a web UI change. `OsdRenderer`
writes the page as a small ASS script and draws it with libass into an RGBA
image, placed inside the visible screen. The present lane redraws it only when
the menu, the settings or (information page) the status change, and the warp
pass composites it in output pixels after geometry and masks. Keys come from
the output window, or from the control socket (`key`) for outputs without a
keyboard.

## Calibration

`src/control/pattern_gen.cpp` connects to calibration software as a "Resolve"
pattern generator and keeps the latest patch. While it is on, the engine's
main loop pauses the film and draws patches instead (`Pipeline::render_patch`):
a compute pass writes the code values into a 32-bit float texture, which is
copied to the output in the same colour space, through the 3D LUT only when
asked. The 3D LUT for films is chosen per output signal (SDR or HDR10).

## Projector control

`src/control/projector.cpp` speaks JVC's LAN protocol (Installation Mode Load)
and Sony's SDCP (Picture Position) on a worker thread. `LensFollower` turns the
detected content shape into a memory, waiting for the shape to settle and, in
"film" mode, only ever widening within one film.

## Clocks

`ClockSync` (`src/interp/clock_sync.cpp`) maps each refresh to a source time:
virtual (file outputs), audio (file playback), wall, or live (capture). Live
mode follows the source's crystal (software genlock); drift becomes a slow,
continuous shift of the interpolation phase.

## Control protocol

One JSON object per line on `/run/kestrel/kestreld.sock`:

| cmd | arguments | result |
|---|---|---|
| `status` | | signal, clock, counters, tone, aspect, timings, histogram |
| `scopes` | `preview_width` | tone curve, waveform, preview picture |
| `get_settings` / `schema` | | settings / ranges and choices |
| `set_settings` | `patch` (partial settings) | applied at the next frame |
| `save` | | write the config file |
| `bypass` | `tonemap`, `interp`, `warp`, `lut` (bools) | |
| `trace` | `path` (empty stops) | one JSON line per output frame |
| `tap` | `stage`: working, flow, synth, final; `path` | PFM file |
| `freeze` / `step` | `on` / `n` | hold and step the picture |
| `stop` | | |
