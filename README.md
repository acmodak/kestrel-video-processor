# Kestrel

[![CI](https://github.com/acmodak/kestrel-video-processor/actions/workflows/ci.yml/badge.svg)](https://github.com/acmodak/kestrel-video-processor/actions/workflows/ci.yml)

An open-source, real-time HDR video processor and player for Linux x86 with an
Nvidia GPU (64-bit ARM boards such as RK3588 also build and run, without
motion interpolation; `docs/build.md`). Two inputs: films played on the box (launched from Kodi or the web
UI), and HDMI sources through a Blackmagic DeckLink capture card or any
Video4Linux2 capture device (such as the HDMI input of RK3588 boards). Everything is
processed on the GPU and sent straight to the projector or TV.

- **Dynamic tone mapping**, frame by frame, with look-ahead: the curve resets on a
  scene cut's first frame and makes room for highlights before they appear.
- **Shape:** black-bar and IMAX detection, fit / fill / crop, non-linear
  stretch, anamorphic lenses, constant-height and CIW layouts, masks, subtitles in
  the bars kept in view.
- **Geometry:** 8-point keystone, a fine warp grid (up to 17 × 17 points),
  curved-screen and off-centre lens correction, red / blue panel convergence
  for the whole picture and by zones, and alignment patterns drawn through the
  correction, with a visual editor in the web UI.
- **Set-up patterns** built in: black and white clipping, grey steps and
  ramps, colour bars and saturation, sharpness, framing, windows, full fields
  and HDR highlight clipping, in SDR or HDR10, through the whole chain.
- **Motion interpolation** up to 4K120: motion is estimated once per frame pair at
  reduced resolution (CPU reference, or RIFE on TensorRT), in-between frames are
  built at full resolution on the GPU, with scene-cut and confidence fallbacks.
- **Calibration:** network pattern generator for Calman, ColourSpace, HCFR
  and DisplayCAL (Resolve protocol, exact code values), 3D LUTs (.cube)
  uploaded in the web UI with separate SDR and HDR10 LUTs, display gamut
  mapping, SDR / HDR10 output.
- **Subtitles** for files: text (SRT, ASS, WebVTT) and image (PGS, DVD, DVB)
  tracks and sidecar files, chosen by language (forced-only when you understand
  the audio), kept on the visible screen, at a comfortable brightness in HDR.
  Audio tracks chosen by language too.
- **Projector control:** JVC and Sony projectors move their lens to match each
  film's shape (constant-height scope screens) and switch picture mode between
  SDR and HDR content.
- **Room control:** triggers send TCP, UDP or HTTP messages to masking,
  receivers, lights and controllers when the film's shape, HDR / SDR or
  playback changes; a **Home Assistant** integration and a **Control4** driver
  (`docs/integrations.md`); a plain text automation protocol (TCP) for
  Crestron, Savant, RTI and scripts (`docs/automation.md`).
- **Game mode:** no look-ahead or interpolation for consoles and PCs.
- **On-screen menu** on the remote's Menu key: picture, shape, motion,
  subtitles and audio, geometry patterns, information.
- **Software genlock** for capture: follows the source clock, absorbs drift.
- **Web UI** (React) **and REST API**: a signal-chain view of the picture's path, live waveform (brightest channel, luma, RGB,
  parade; source or display scale), profiles, base settings to return to,
  revert of unsaved changes, daily backups, and a debug API (stage taps,
  per-frame trace, bypass switches, freeze/step, timings). An optional
  password covers the web UI, the REST API and the automation server.

Free software: **GNU GPL v3 or later** (`LICENSE`), with an additional
permission to link with the DeckLink SDK, CUDA, TensorRT and the NVIDIA driver
(`LICENSE-EXCEPTION.md`). Anyone may use, change and share Kestrel; whoever
passes it on, changed or not, must pass on its full source under the same
licence. Contributions: see `CONTRIBUTING.md`.

![Kestrel web UI](docs/img/ui.png)

**Try the web UI in a browser** (no box needed): the demo runs the real interface on recorded frames; see [docs/demo.md](docs/demo.md) for hosting it (Vercel, or any static host).

## Status

| Part | State |
|---|---|
| Core: analysis, look-ahead tone decisions, bars/subtitles, placement, NLS, geometry (keystone, grid, curved screen, lens), cadence, clock lock, track choice, subtitle layout, lens-memory control, on-screen menu, calibration pattern generator | done, 78 unit tests |
| GPU pipeline (libplacebo / Vulkan): tone map, scale, gamut, 3D LUT, warp, frame synthesis | done, runs on a software Vulkan driver |
| AI upscaling for films below the display's resolution (ArtCNN, once per film frame) | done; runs on a software Vulkan driver, speed not yet measured on a real GPU |
| File player (FFmpeg) with ALSA audio, y4m / null outputs | done |
| Window output (X11, with Kodi), keys / remote, frame-rate matching via XRandR | done, tested on a virtual X screen |
| Direct display output (VK_KHR_display) | written, needs a real GPU + display to test |
| Player: pause, seek, resume, kestrel-play for Kodi | done, tested |
| Subtitles (libass text, PGS/DVD/DVB images, sidecar files), audio/subtitle track selection | done, tested with generated files |
| Projector lens memories (JVC, Sony) | done against fake projectors that check the bytes; not yet run on a real projector |
| On-screen menu (libass-drawn, remote / web / API keys) | done, 8 unit tests |
| Calibration: Resolve-protocol pattern generator, LUT upload, SDR/HDR10 LUTs | done; exact patch values checked end to end; not yet run against real calibration software |
| Control socket, debug API, web UI (Python) with geometry editor, profiles | done, 16 UI tests; guide in `docs/ui.md` |
| DeckLink capture | built into the packages (driver found at run time); not run on a card |
| V4L2 capture (RK3588 HDMI input, USB/PCIe capture cards) | built into the packages; formats, colour and GPU upload tested (lavapipe); not run on a device |
| RIFE on TensorRT (plugin, package `kestrel-tensorrt`; RTX 20xx–50xx) | builds against TensorRT 10 and 11 headers; plugin loading tested with a stand-in; not run on a GPU |
| RIFE on ncnn/Vulkan (plugin, package `kestrel-ncnn`; any Vulkan GPU, e.g. GTX 10xx) | done; run end to end on lavapipe (test model with known motion; RIFE graph checked against PyTorch); not run on a real GPU |
| Offline RIFE prototype (`tools/interp_prototype.py`) | done, self-tested |
| Training tools (`tools/train/`): film-like examples from high-frame-rate footage, fine-tuning scored through a PyTorch copy of Kestrel's synthesis (checked against the engine), evaluation, export | done; whole chain run on synthetic clips on CPU; no real fine-tune yet |
| Bitstream audio (DD, DD+, TrueHD/Atmos, DTS, DTS-HD MA) | done; packing verified against IEC 61937, not yet heard on a receiver |
| Hardware decoding (NVDEC / VA-API / Vulkan, CPU fallback) | done; fallback tested, NVDEC needs the real GPU |
| Packages: `.deb` for Ubuntu 24.04 and 26.04, test builds published from `main` after CI (install, update, going back and purge checked on clean systems) | done |
| Zero-copy hardware decoding, Dolby Vision beyond libplacebo's mapping | planned |

## Install

Packages for Ubuntu 24.04 and 26.04 come from Kestrel's apt repository. Only test
builds so far: they pass the automated tests, and are not tried on a real box first.

```sh
curl -fsSLO https://acmodak.github.io/kestrel-video-processor/setup-apt.sh
sudo bash setup-apt.sh --test
sudo apt install kestrel
sudo kestrel-update install     # later: update, with checks and a way back
```

Then follow [docs/install.md](docs/install.md) (NVIDIA driver, how the picture
reaches the screen, capture, RIFE).

On an RK3588 board (no packages yet): `sudo scripts/install.sh` from a checkout,
with motion switched off for the board's GPU; see
[docs/install.md, ARM boards](docs/install.md#arm-boards-rk3588).

## Build from source

```sh
sudo apt install build-essential cmake ninja-build pkg-config git meson \
     libshaderc-dev liblcms2-dev libvulkan-dev libavformat-dev libavcodec-dev libswresample-dev libasound2-dev \
     nlohmann-json3-dev libass-dev fonts-dejavu-core
scripts/build-placebo.sh deps/placebo   # once: Ubuntu's libplacebo is too old
cmake -S . -B build -G Ninja && ninja -C build
build/kestrel_tests

# Test pattern -> file, with interpolation to 120 Hz:
build/kestreld -c '' -i testpattern -o y4m:/tmp/out.y4m -n 60 \
    -s '{"interp":{"enabled":true,"target_hz":120}}'

# Play a file on the display (console, no desktop running):
build/kestreld -c config/kestrel.json -i file:/path/film.mkv -o display

# Web UI on http://<box>:8080/
cd ui && python3 -m kestrel_ui --socket /run/kestrel/kestreld.sock
```

More: [install](docs/install.md) · [web UI guide](docs/ui.md) · [calibration](docs/calibration.md) · [training](docs/training.md) · [build & install](docs/build.md) · [hardware](docs/hardware.md) ·
[architecture](docs/architecture.md) · [debugging](docs/debugging.md) ·
[interpolation](docs/interpolation.md) · [Kodi](docs/kodi.md) ·
[capture](docs/capture.md) · [Control4 & Home Assistant](docs/integrations.md) · [automation protocol](docs/automation.md) · [timing & real-time](docs/realtime.md)
