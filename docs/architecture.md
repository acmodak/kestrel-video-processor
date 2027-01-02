# Architecture

## Processes

Two programs, joined by a Unix socket (diagrams below).

- **kestreld** does everything that touches frames, in real time. C++20,
  libplacebo on Vulkan, FFmpeg, ALSA, DeckLink SDK. Optional hardware
  libraries are found at run time, so one build runs everywhere: Blackmagic's
  driver through the SDK's dispatch code, TensorRT through the RIFE plugin
  (`libkestrel-rife-trt.so`, loaded with `dlopen` only when selected).
- **kestrel-ui** serves the web page and REST API and keeps profiles. If it
  restarts, the picture keeps going.

Small helpers run beside them only when needed: `kestrel-play` (started by Kodi
for each film), `kestrel-kodi` (Kodi itself, hosted by kestreld),
`kestrel-shares` (root, mounts the network shares the web UI lists),
`kestrel-rife-engine` (rebuilds the TensorRT engine after a driver or card
change, before kestreld starts) and `kestrel-update`.

## Processes and threads

**Programs.** kestrel-ui and kestrel-play only send commands and read status;
frames never leave kestreld.

```mermaid
flowchart LR
    browser["Browser / phone"] -- HTTP --> http
    control["Control system"] -- "TCP 44077" --> auto
    kodi["Kodi"] -- starts --> play["kestrel-play"]

    subgraph ui["kestrel-ui (Python; moving to Node in server/)"]
        http["HTTP server<br/>web page + REST API"]
        auto["Automation server"]
        room["Room watcher<br/>status → events → triggers"]
        daily["Daily log files, backups"]
        room -- "EVENT lines" --> auto
    end

    http -- "JSON lines" --> sock
    auto -- "commands" --> sock
    room -- "status 4×/s" --> sock
    play -- "JSON lines" --> sock
    room -- "TCP / UDP / HTTP" --> targets["Room devices<br/>(masking, AVR, lights)"]

    sock[["/run/kestrel/kestreld.sock"]] --> engine["kestreld"]
    calsw["Calibration software"] -- "patches, TCP 20002" --> engine
    engine -- "lens memory, picture mode" --> pj["Projector (JVC / Sony)"]
    engine -- picture --> out["Display / projector"]
    engine -- "bitstream / PCM" --> avr["AVR"]
```

**Threads inside kestreld.** Solid arrows carry pictures and sound, dashed
arrows carry settings, commands and status. Priorities are the ones used on a
display output (`src/core/realtime.hpp`); with file outputs or `--no-realtime`
every thread runs at normal priority.

```mermaid
flowchart LR
    subgraph file["File input (FFmpeg)"]
        demux["Demux<br/>normal"]
        vdec["Video decode<br/>normal"]
        adec["Audio decode + ALSA writer<br/>FIFO 30"]
        demux -- "video packets" --> vdec
        demux -- "audio packets" --> adec
    end
    dl["DeckLink callback<br/>FIFO 35"]
    v4l2["V4L2 capture thread<br/>FIFO 35"]
    kodi["Kodi screen-copy thread<br/>FIFO 35"]

    main["Main thread<br/>ingest + present<br/>FIFO 40"]
    flow["Motion worker<br/>normal"]
    gpu[("GPU")]

    vdec -- "frames (bounded queue)" --> main
    dl -- "frames (queue)" --> main
    v4l2 -- "frames (queue)" --> main
    kodi -- "frames (queue)" --> main
    demux -. "subtitle events (renderer, locked)" .-> main
    adec -. "audio clock" .-> main
    adec -- "sound" --> avr["AVR"]

    main -- "frame pairs (flow_jobs_)" --> flow
    flow -- "motion (flow_done_)" --> main
    main <--> gpu
    main -- "vblank flip" --> out["Display"]

    sock["Control socket<br/>accept + one thread per client"]
    sock -. "settings → pending_, keys" .-> main
    main -. "status, scopes, preview, log ring" .-> sock
    gen["Pattern generator client"] -. "latest patch" .-> main
    main -. "lens memory, picture mode" .-> proj["Projector worker"]
```


Rules that keep this safe:

- **One thread owns the picture.** Only the main thread touches the GPU, the
  frame records, the tone and bar state and the applied settings. Other threads
  hand it data through a queue or a mutex-guarded slot and never wait on it.
- **Settings arrive between frames.** Control clients write `pending_` under
  `settings_m_`; the main thread applies it at the top of its loop
  (`apply_settings_if_changed`), so a frame is never half old, half new.
- **The motion worker owns its estimator.** It creates, uses and destroys it;
  a backend or model change only sets `flow_rebuild_` (`src/interp/flow.hpp`).
- **Only deadlines get real-time priority:** present (40), capture (35) and the
  audio writer (30), all below the kernel's IRQ threads (50). Threads they start
  are normal (`SCHED_RESET_ON_FORK`). See `docs/realtime.md`.
- **The motion worker is never waited for in real time.** Motion that is not
  ready by its refresh is replaced by the nearest real frame (`flow_late`).
- **The picture survives the UI.** If kestrel-ui restarts, kestreld keeps
  playing; the UI reconnects to the socket.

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

The main thread runs two lanes in one loop; motion estimation runs beside them
on the motion worker. One pass of the loop:

```mermaid
flowchart TB
    start(["Loop: apply settings, handle keys,<br/>open / reopen the input"])
    start --> clock["Clock: refresh time → source time<br/>(audio, live capture, wall or virtual)"]

    subgraph ingest["INGEST — per source frame, until frames are decided ahead of the clock"]
        direction TB
        read["source.read"] --> working["make_working<br/>→ RGBA16F, BT.2020, PQ"]
        working --> small["small copies:<br/>384 px for measurement,<br/>flow_width for motion"]
        small --> bars["measure_frame → BarDetector<br/>(picture shape)"]
        bars --> pic["measure_picture<br/>(bars and subtitles left out)"]
        pic --> peak["PeakTracker<br/>(look-ahead, cuts, shot memory)"]
        peak --> rec[("Frame records<br/>look-ahead queue")]
    end

    small -- "pair (A, B)" --> fw["Motion worker:<br/>CPU LK / RIFE on TensorRT / RIFE on ncnn"]
    fw -- "forward + backward flow,<br/>consistency, speed" --> rec

    clock --> read
    rec --> cad

    subgraph present["PRESENT — per display refresh"]
        direction TB
        cad["Cadence: frames A, B and phase t"] --> decide{"Interpolate?"}
        decide -- "cut, flow failed,<br/>motion late, still area" --> real["nearest real frame"]
        decide -- yes --> synth["synthesis on the GPU<br/>(full resolution)"]
        real --> render
        synth --> render["render: tone map (this frame's curve),<br/>gamut map, scale, deband, 3D LUT"]
        render --> warp["warp pass: NLS / keystone / grid / lens,<br/>convergence, masks, subtitles, menu"]
        warp --> flip["present (vblank flip on a display;<br/>y4m / null for offline runs)"]
    end

    flip --> start
```

The small copies come back from the GPU without blocking (`src/gpu/analyzer.hpp`):
ingest queues the downscale and a download into a buffer and moves on; the
measurements run once the copy has arrived, oldest frame first. A blocking
download would make the present lane wait for everything already queued on the
GPU, including the frames rendered for the display. Offline runs collect every
copy straight away, so their output does not depend on timing.

Algorithms only exchange data through `FrameRecord` (`src/app/engine.hpp`). The
present lane never waits in real-time mode: late motion falls back to the
nearest real frame and is counted (`flow_late`); with file outputs it waits, so
offline runs are deterministic.

**Rendering ahead.** The display queue (swapchain, `output.queue_frames`,
default 3) holds finished frames, so each frame is rendered a few refreshes
before it is shown and a slow frame is absorbed. Each frame gets the source time
of its own refresh (`RefreshClock`, `src/interp/clock_sync.hpp`): one refresh
after the previous frame, steered gently toward the wall, audio or capture
clock, so the loop's wake-up jitter never reaches the interpolation phase. With
the sound as master, frames are timed for the moment they will be on screen.

On a display, only the threads with a deadline get real-time priority
(`src/core/realtime.hpp`): the present loop, the capture thread (DeckLink
callback or V4L2) and the audio writer. Decoding, motion estimation and everything else stay at normal
priority. Kestrel runs on the normal kernel; see `docs/realtime.md`.

## Working format

Every frame is converted once to RGBA16F, BT.2020 primaries, PQ. Measurements,
motion estimation and synthesis all happen in this perceptual space; tone
mapping to the display happens last, so each synthesised frame gets the curve
of its moment.

Nothing is tone mapped in this conversion: a PQ film's mastering range is left
out of it, or libplacebo would bend the levels to fit (and crush the shadows of
a film that puts black at 0.005 nits). BT.2020 is only the container: each frame
remembers which colours the film can hold (`WorkingFrame::gamut`: its own colour
space, or P3 when the metadata says it was mastered on P3), so colours the
display can show are not pulled in by the gamut mapping.

**AI upscaling** (`scaling.ai_upscaler`, `src/gpu/ai_upscaler.cpp`) happens in
this conversion, because the network works on the film's own luma plane and must
run once per film frame, not on every refresh. The working picture is then
twice the size (`WorkingFrame::scale` = 2), and motion and synthesis use it like
a larger film. Placement, subtitles and motion thresholds keep counting in film
pixels; only `Pipeline::draw` turns them into texture pixels. When it goes on,
off or gives up during a film, the frames already waiting are resized, so no
pair of frames mixes two sizes. It has a libplacebo renderer of its own: off, the
picture path is untouched, and an error in a shader stays there. The rules (when
it is used, when it is too slow) are in `src/core/ai_upscale.cpp`. A comparison
whose right half needs another upscaler keeps each film frame in both versions
(`FrameRecord::alt`) while it is on.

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
  cut to a shot that is not recognised. Shots of less than 12 frames in between
  are left out: a flash of lightning is cut out as a shot of its own, and would
  otherwise hold the scene dark after it. So are shots whose scene brightness
  target is more than 1 stop above the returning shot's: a dark room intercut
  with daylight outside is not two sides of one scene, and would come back at a
  fraction of its brightness. (Only the Kestrel curve has such a target.)

Frames are measured on a 384-pixel-wide copy (`src/analysis/frame_stats.cpp`),
1024 PQ bins. The bar detector uses whole-frame rows and columns; the
histogram, average and fingerprint are then measured again over the picture
alone (bars plus one row / column of their edge left out), so subtitles in a
bar never move the curve. The per-frame trace (the `trace` command) records
`shot_return` and `scene_floor` next to the peak and target.

The chosen peak is handed to libplacebo as the frame's HDR metadata; libplacebo
applies the selected curve, contrast recovery and gamut mapping.

### Kestrel curve and scene brightness

The default curve (`tonemap.curve = "kestrel"`, `src/analysis/tone_curve.cpp`)
makes two separate decisions:

1. **Scene brightness** (`tonemap.scene_target`, 0 = off). Each frame asks for
   a target: `display peak + 2 × (strength / 50) × √(display / 100) × average`
   (nits), where the average is the frame's mean light over the picture. A
   large flat bright area (a sky) is limited first: histogram bins above
   100 nits count at most `tonemap.bright_area_limit` × the average height of
   the lit bins. The target never goes above twice the mean of the pixels above
   100 nits, so a dark scene with one lamp is not darkened, and never above the
   content peak (no point making room that is not needed). The curve then
   scales the picture by display / target: bright scenes are shown darker, with
   room for their highlights; dark scenes are left at full brightness.
   In the tracker the target uses the same look-ahead and shot memory as the
   peak, jumps at cuts and otherwise moves at most `tonemap.target_speed` stops
   per second.
   `tonemap.target_hold` (stops, 0 = off) keeps the background steady: within a
   shot the target stays while the wanted one is closer than this, and moves
   only by what is beyond it, so a dark car crossing a street does not brighten
   the street. A jump in the average while at least half of the 4 × 4 zones
   stay as they were is an object, not a cut.
2. **Highlight roll-off.** Below the knee (`tonemap.knee` × display peak, after
   the scaling) the picture is untouched. Above it, the rest of the content
   range is compressed into the rest of the display range in PQ, starting with
   slope 1 (no visible corner) and reaching the display peak exactly at the
   content peak. `tonemap.steepness` blends a log-shaped shoulder (0: keeps a
   slope up to the peak, so detail inside fire or lightning keeps its
   gradation) with a power-shaped one (1: brighter just above the knee, the top
   pressed flat).

libplacebo still does the gamut mapping and the rest of the colour pipeline;
the curve reaches it as a custom tone-map function whose parameters travel in
tone constants it does not otherwise use (libplacebo keys its cached curve on
the constants). The other curves ignore `scene_target`, `knee` and
`steepness`. Contrast recovery is off by default: it changes the graded
contrast and is not repeatable on lavapipe (see `docs/debugging.md`).

### Look controls

Taste controls on the finished, display-referred picture (`look.*`,
`src/analysis/look.cpp`). They run as one libplacebo colour hook at the
`PRE_OUTPUT` stage: after tone and gamut mapping, before the calibration 3D LUT
and dither, merged into the same shader (no extra pass). The hook is only
handed to the renderer while a control is off zero, so with all at 0 the output
is bit-identical to having no such controls (checked in `scripts/ci-smoke.sh`).

Brightness is shaped on luminance, in PQ, on `t` = the share of the range from
the display's black (`display.black_nits`) to its peak, and the colour is
scaled with it, so hue is kept:

- **Shadow detail** (`look.shadows`, −1..1): `t + s·a·t·(1 − t/mid)²` below
  mid grey (a = 2 lifting, 0.9 deepening). Slope at black 1 + s·a, so +1
  spreads the darkest steps three times apart; black and mid grey stay.
- **Contrast** (`look.contrast`, −1..1): two power curves meeting at mid grey
  with slope 2^contrast there; black, mid grey and white stay.
- **Saturation** (`look.saturation`, −1..1): colour around the pixel's own
  luminance × 0.5..1.5.
- **Highlight desaturation** (`look.highlight_desat`, 0..1): colour fades
  toward white from 80 % of the black..white range up to the peak.

Mid grey is 18 % of diffuse white, diffuse white being the display peak or
203 nits, whichever is lower. The curve graph in the UI includes the
brightness controls. **Gamut compression** (`look.gamut_compress`, 0..1) is
libplacebo's perceptual gamut-mapping strength; its default 0.8 is
libplacebo's own, so the untouched pipeline is unchanged.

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
(k1, k2 around a movable centre) and NLS are then applied as inverse maps; NLS is
one curve per axis (`NlsCurve`, `src/geometry/placement.cpp`): the axis that is
widened has a centre slope below 1, the axis that is squeezed (two-axis NLS) a
centre slope above 1 with its edge slope floored so the map stays monotonic. The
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

## Discs

`src/io/disc_path.cpp` tells a Blu-ray folder, image or playlist from a plain
file. `src/io/bluray.cpp` asks libbluray for the title's clips and their in and out
times; FFmpeg demuxes each clip on its own and the times are joined, so a film in
many clips plays as one. An `.iso` without a disc structure is read with libudfread
(`src/io/disc_video.cpp`), which plays the largest video file in it. Encrypted
discs are refused.

## Screens and sound ports

`src/io/display_choice.cpp` picks the picture's screen by name
(`output.display_name`), because port numbers move when screens come and go. An
HDMI or DisplayPort output carries sound only together with a picture, so with
`audio.light_ports` `src/io/sound_ports.cpp` shows a still card on every other
connected output, from its own thread (`kestrel-ports`, normal priority). The sound
goes to the port of the screen named in `audio.screen`.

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
| `scopes` | `preview_width`, `waveform`, `scale`, `colour` | tone curve, waveform, preview picture |
| `timings` | | stage timings and counters only |
| `log` | `after` (a `seq`), `max` | recent log lines |
| `inputs` | | capture inputs with names, signal and format |
| `get_settings` / `get_saved` / `schema` | | settings in use / saved ones / ranges and choices |
| `set_settings` | `patch` (partial settings), `shared` | applied at the next frame |
| `save` | `scope`: `input` or `all` | write the config file |
| `revert` | | back to the saved settings |
| `pause` | `on` (left out: toggle) | |
| `seek` | `to` or `by` (seconds) | |
| `home` | | back to the home input (`input.home`), as after a film |
| `key` | `name`, or `code` and `state` | a remote key |
| `projector` | `memory`, `picture_mode` | send it now; the last result |
| `compare_hold` | | hold the current settings as the right half |
| `compare_capture` / `compare_capture_status` | | the comparison as a picture |
| `bypass` | `tonemap`, `interp`, `warp`, `lut`, `ai_limit` (bools) | |
| `trace` | `path` (empty stops), `max_mb` (default 256) | one JSON line per output frame |
| `tap` | `stage`: working, flow, synth, synthset, final; `path` | PFM file |
| `freeze` / `step` | `on` / `n` | hold and step the picture |
| `stop` | | ends kestreld |
