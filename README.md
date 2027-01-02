# Kestrel

[![CI](https://github.com/acmodak/kestrel-video-processor/actions/workflows/ci.yml/badge.svg)](https://github.com/acmodak/kestrel-video-processor/actions/workflows/ci.yml)

An open-source, real-time HDR video processor and player for Linux x86 with an
Nvidia GPU (64-bit ARM boards such as RK3588 also build and run, without
motion interpolation; `docs/build.md`). Two inputs: films played on the box (launched from Kodi or the web
UI), and HDMI sources through a Blackmagic DeckLink capture card or any
Video4Linux2 capture device (such as the HDMI input of RK3588 boards). Everything is
processed on the GPU and sent straight to the projector or TV.

**Picture**

- **Dynamic tone mapping**, frame by frame, with look-ahead: the curve resets on a
  scene cut's first frame and makes room for highlights before they appear.
  Kestrel's own curve leaves the picture alone below the knee; scene memory keeps
  a face equally bright as the camera cuts back and forth, and a steady
  background stops a passing object from changing the rest.
- **Look controls:** shadow detail, contrast, saturation, highlight desaturation
  and gamut compression.
- **Shape:** black-bar and IMAX detection, fit / fill / crop, non-linear
  stretch, anamorphic lenses, projectors that zoom, 17:9 panels used whole,
  constant-height and CIW layouts, masks, subtitles in the bars kept in view, and
  an aspect lock that holds picture, lens and masking to one shape.
- **Geometry:** 8-point keystone, a fine warp grid (up to 17 × 17 points),
  curved-screen and off-centre lens correction, red / blue panel convergence
  for the whole picture and by zones, and alignment patterns drawn through the
  correction, with a visual editor in the web UI.
- **AI upscaling** (ArtCNN, or your own mpv shader) for films below the
  display's resolution.
- **Motion interpolation** up to 4K120: motion is estimated once per frame pair at
  reduced resolution (RIFE on TensorRT or on any Vulkan GPU, or the CPU), in-between frames are
  built at full resolution on the GPU, with scene-cut, mismatch and confidence
  fallbacks. It can smooth only fast motion, and keeps an even rhythm at 24 → 60.
- **Compare** side by side on the real screen: against the original, earlier
  settings, film frames or the plain upscaler; saved as a picture if you like.

**Sources and sound**

- **Kodi** as the library: its menus on a desktop, or hosted inside Kestrel so they
  go through the same picture chain (`docs/kodi.md`).
- **Blu-ray and UHD Blu-ray folders and `.iso` images** (unencrypted, main film
  without menus), and video files inside an `.iso`.
- **Network shares:** NFS and SMB folders found and mounted from the web UI, and
  added to Kodi with a category.
- **HDMI capture** with software genlock, no-signal handling, the delay shown
  part by part for lip sync, and **virtual inputs**: own picture settings for each
  device behind one receiver (`docs/capture.md`).
- **Game mode:** no look-ahead or interpolation for consoles and PCs.
- **Sound:** Dolby and DTS as bitstream or PCM, to the screen or receiver you pick
  by name, also to a receiver on its own cable from the graphics card.
- **Subtitles** for files: text (SRT, ASS, WebVTT) and image (PGS, DVD, DVB)
  tracks and sidecar files, chosen by language (forced-only when you understand
  the audio), kept on the visible screen, at a comfortable brightness in HDR.
  Audio tracks chosen by language too.

**Set-up and control**

- **Set-up patterns** built in: black and white clipping, grey steps and
  ramps, colour bars and saturation, sharpness, framing, windows, full fields
  and HDR highlight clipping, in SDR or HDR10, through the whole chain.
- **Calibration:** network pattern generator for Calman, ColourSpace, HCFR
  and DisplayCAL (Resolve protocol, exact code values), 3D LUTs (.cube)
  uploaded in the web UI with separate SDR and HDR10 LUTs, display gamut
  mapping, SDR / HDR10 output.
- **Projector control:** JVC and Sony projectors move their lens to match each
  film's shape (constant-height scope screens) and switch picture mode between
  SDR and HDR content.
- **Room control:** triggers send TCP, UDP or HTTP messages to masking,
  receivers, lights and controllers when the film's shape, HDR / SDR or
  playback changes; a plain text automation protocol (TCP) for Control4,
  Crestron, Savant, RTI and Home Assistant (`docs/automation.md`).
- **On-screen menu** on the remote's Menu key: picture, shape, motion,
  display, subtitles and audio, compare, information; over films and Kodi's menus.
- **Web UI** (React) **and REST API**: a Watch page for everyday use, a
  signal-chain view of the picture's path, live waveform (brightest channel, luma, RGB,
  parade; source or display scale), profiles, base settings to return to,
  revert of unsaved changes, daily backups, logs, and a status page with load,
  temperatures, fans and delay. A debug API (stage taps, per-frame trace, bypass
  switches, freeze/step, timings). An optional
  password covers the web UI, the REST API and the automation server.
- **Updates** with `kestrel-update`: checks that everything still works
  afterwards, and goes back by itself if it doesn't.

Free software: **GNU GPL v3 or later** (`LICENSE`), with an additional
permission to link with the DeckLink SDK, CUDA, TensorRT and the NVIDIA driver
(`LICENSE-EXCEPTION.md`). Anyone may use, change and share Kestrel; whoever
passes it on, changed or not, must pass on its full source under the same
licence. Contributions: see `CONTRIBUTING.md`.

![Kestrel web UI](docs/img/ui.png)

**Try the web UI in a browser** (no box needed): the demo runs the real interface on recorded frames; see [docs/demo.md](docs/demo.md) for hosting it (Vercel, or any static host).

## Status

Kestrel is in daily development and has only test builds so far. Automated tests
run the whole engine on a software Vulkan driver; the table says what has also
run on real hardware.

| Part | State |
|---|---|
| Tone mapping, shape, geometry, scaling, subtitles, on-screen menu | done; films played on GTX 1070, RTX 5070 and RTX 5070 Ti |
| Direct display output (VK_KHR_display) | done; run at 4K from 23.976 to 60 Hz. 4K120 not tried yet |
| Window output (X11, with Kodi on a desktop) | done, tested on a virtual X screen |
| Kodi inside Kestrel | done, in use on a real box; still marked experimental |
| Hardware decoding (NVDEC / VA-API / Vulkan / V4L2 request, CPU fallback) | NVDEC in use with 4K HDR films; the others not tried on hardware |
| RIFE on TensorRT (plugin, package `kestrel-tensorrt`; RTX 20xx–50xx) | run on RTX 5070 and 5070 Ti at 960 × 540, 24 → 60 Hz |
| RIFE on ncnn/Vulkan (plugin, package `kestrel-ncnn`; any Vulkan GPU) | run on GTX 1070 and RTX 5070; the 1070 is too slow for every pair |
| AI upscaling (ArtCNN) | done; speed on real GPUs not published yet |
| DeckLink capture | run on a DeckLink 8K Pro up to 4K59.94 HDR |
| V4L2 capture (RK3588 HDMI input, USB/PCIe capture cards) | formats, colour and GPU upload tested; not run on a device |
| Blu-ray folders and images, video inside an `.iso` | done, tested with generated discs; not yet with real ones |
| Network shares | tested against real NFS and Samba servers and Kodi 21.3, in a virtual machine |
| Sound to a receiver on its own cable | the port lights up and carries sound on a TV; not yet tried with a receiver |
| Bitstream audio (DD, DD+, TrueHD/Atmos, DTS, DTS-HD MA) | packing verified against IEC 61937, not yet heard on a receiver |
| Projector lens memories and picture modes (JVC, Sony) | done against fake projectors that check the bytes; not yet run on a real projector |
| Calibration: pattern generator, LUT upload, SDR/HDR10 LUTs | exact patch values checked end to end; not yet run against real calibration software |
| Packages for Ubuntu 24.04 and 26.04, apt repository, `kestrel-update` | install, update, going back and purge checked on clean systems after every change; not yet on a real box |
| Training tools (`tools/train/`) for RIFE on film | whole chain run on synthetic clips; no real fine-tune yet |
| Deinterlacing, DVDs, disc menus, Dolby Vision with a full second layer (plays as HDR10), zero-copy decoding | not there yet |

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
     nlohmann-json3-dev libass-dev libbluray-dev libudfread-dev fonts-dejavu-core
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

More: [install](docs/install.md) · [web UI guide](docs/ui.md) · [Kodi, discs and NAS](docs/kodi.md) ·
[room control & automation](docs/automation.md) · [calibration](docs/calibration.md) ·
[interpolation](docs/interpolation.md) · [training](docs/training.md) · [hardware](docs/hardware.md) ·
[build from source](docs/build.md) · [architecture](docs/architecture.md) ·
[debugging](docs/debugging.md) · [web demo](docs/demo.md) ·
[capture](docs/capture.md) · [timing & real-time](docs/realtime.md)
