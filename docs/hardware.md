# Hardware

| Part | Recommendation | Notes |
|---|---|---|
| GPU | RTX 5080 (16 GB); RTX 5090 for full-resolution RIFE and more ML headroom | HDMI 2.1 output for 4K120. Check the power supply (≈850 W / 1000 W) and case length. |
| Capture | Blackmagic DeckLink 8K Pro G2 | HDMI 2.1 input, 10/12-bit 4:4:4, up to 4K120, HDR metadata, Linux SDK. Needs a PCIe x8 slot (check the board has one besides the GPU's). The Mini Recorder 4K stops at 2160p30. See `docs/capture.md`. |
| CPU / RAM | Any recent 4-core or better, 16–32 GB | Decoding and processing run on the GPU. AVX2 helps ML tooling. |
| OS | Debian / Ubuntu, no desktop | The display must not be held by a desktop session. |

## What Kestrel has run on

| Part | Seen working |
|---|---|
| RTX 5070 Ti, RTX 5070 | 4K films with RIFE on TensorRT at 960 × 540, 24 → 60 Hz, no late motion frames. On the 5070 Ti motion takes about 18 ms per film frame of the 41.7 ms there are, and the GPU is about 40 % busy. |
| GTX 1070 | 4K HDR films and the CPU motion estimator. RIFE on ncnn is too slow for every frame pair. |
| DeckLink 8K Pro | HDMI sources up to 4K59.94 HDR, in a PCIe 3.0 slot with four lanes. The card runs hot: give it a fan, and watch its temperature on the Status page. |
| Ubuntu 26.04 | The system of the box above, with the 580 NVIDIA driver. |

4K at 120 Hz needs a display with HDMI 2.1 and has not been tried yet.

## Testing on an older GPU (GTX 10 series, Pascal)

A GTX 1070 or similar is fine for first tests of everything except RIFE:

| | On a GTX 10-series card |
|---|---|
| Driver | The **580** branch is the last that supports Pascal (590 and newer do not). On Ubuntu: `sudo apt install nvidia-driver-580` (or let `ubuntu-drivers install` choose). Vulkan, `VK_KHR_display` and HDMI audio work with it. |
| Picture pipeline | Tone mapping, scaling, LUTs, geometry warp and frame synthesis are ordinary Vulkan compute: all supported. Watch the frame-time graph at 4K. |
| Decoding | NVDEC handles HEVC 10-bit (4K HDR films) and H.264; no AV1 (the CPU decodes it, slowly at 4K). |
| HDMI output | HDMI 2.0b: 4K up to 60 Hz, so no 4K120. Useful modes: 4K24 (no interpolation), 4K60 for tone mapping and geometry, 1080p120 to judge interpolation. At 4K60, 10-bit HDR needs 4:2:2 or 4:2:0. |
| Motion | The CPU estimator works. **RIFE on TensorRT does not**: TensorRT 10 and 11 need an RTX 20-series (Turing) or newer card. Don't install `kestrel-tensorrt` on Pascal. |

## Inputs

- **Files on the box** (Kodi, a folder, a media server): every feature, no
  capture card involved.
- **HDMI through the capture card:** every feature as well, for sources the
  card can receive (see the next section).

## Copy protection (HDCP)

DeckLink cards do not capture HDCP-protected signals: UHD Blu-ray players,
Apple TV and streaming boxes will not pass through the capture path. Unprotected
sources (a PC, consoles with HDCP off, cameras) work, and files can be played on
the box itself. Devices that strip HDCP may be unlawful in some countries
(for example under the DMCA in the US).

## Audio

For capture, route audio around the processor: source → AV receiver → Kestrel
(video only) → display, and set the receiver's lip-sync delay to the one shown
on the Input page (see `docs/capture.md`, "Delay and lip sync"). For file playback Kestrel sends Dolby (DD, DD+, TrueHD/Atmos) and DTS (DTS,
DTS-HD MA/DTS:X) to the receiver as bitstreams over the GPU's HDMI audio, and
other formats as multichannel PCM.
