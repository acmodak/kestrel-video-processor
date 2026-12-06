# Hardware

| Part | Recommendation | Notes |
|---|---|---|
| GPU | RTX 5080 (16 GB); RTX 5090 for full-resolution RIFE and more ML headroom | HDMI 2.1 output for 4K120. Check the power supply (≈850 W / 1000 W) and case length. |
| Capture | Blackmagic DeckLink 8K Pro G2 | HDMI 2.1 input, 10/12-bit 4:4:4, up to 4K120, HDR metadata, Linux SDK. Needs a PCIe x8 slot (check the board has one besides the GPU's). The Mini Recorder 4K stops at 2160p30. See `docs/capture.md`. |
| CPU / RAM | Any recent 4-core or better, 16–32 GB | Decoding and processing run on the GPU. AVX2 helps ML tooling. |
| OS | Debian / Ubuntu, no desktop | The display must not be held by a desktop session. |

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
(video only) → display, and set the receiver's lip-sync delay to the latency shown
in the UI. For file playback Kestrel sends Dolby (DD, DD+, TrueHD/Atmos) and DTS (DTS,
DTS-HD MA/DTS:X) to the receiver as bitstreams over the GPU's HDMI audio, and
other formats as multichannel PCM.
