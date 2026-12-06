# HDMI capture (DeckLink)

Kestrel takes HDMI sources through a Blackmagic DeckLink card and processes
them like files: look-ahead tone mapping, aspect handling, NLS, interpolation,
calibration.

## Set up

1. Install Blackmagic **Desktop Video** (the driver) for Linux from
   Blackmagic's support site.
2. Kestrel's packages already include capture support (`kestreld --version`
   says `capture: DeckLink`); restart the engine after installing the driver:
   `sudo systemctl restart kestreld`. Building from source instead: download
   the **DeckLink SDK** too and run
   `sudo scripts/install.sh --decklink ~/Blackmagic_DeckLink_SDK_12.x/Linux/include`.
3. In the web UI's Input tab choose `decklink` (device 0 is the first card).

The card detects the incoming format by itself and switches between
YCbCr 4:2:2 10-bit and RGB 4:4:4 12-bit; HDR10 metadata (PQ flag, mastering
luminance) is read per frame.

## Source settings

- **Match the frame rate:** turn on the player's frame-rate / dynamic-range
  matching so films arrive at 23.976 Hz, not converted to 60 Hz. Interpolation
  needs the original film frames.
- **HDR10, not Dolby Vision**, over HDMI: Kestrel does not decode Dolby
  Vision from a capture card.
- **4:2:2 12-bit or 4:4:4** at 4K24; avoid 8-bit.

## Audio and lip sync

Route sound around the processor: source → AV receiver → Kestrel (video
only) → display. Kestrel's added delay is shown in the UI (look-ahead plus
processing); set the receiver's lip-sync delay to match.

## Clock

The source and the GPU run on separate clocks. Kestrel locks to the source in
software: drift is absorbed by shifting the interpolation phase (invisible),
or, with interpolation off, by an occasional single-refresh slip, held for a
scene cut when possible. The status page shows the measured drift in ppm.

## What the card receives

Capture cards only receive signals without HDCP copy protection. Sources such
as a PC, game consoles with HDCP switched off, or cameras work; protected
signals (most disc players and streaming devices) show no picture.

## Status

The capture code builds and links against the DeckLink SDK 12 headers but has
not yet run on a card. On first use, please send the output of
`journalctl -u kestreld` and a Debug-tab trace if anything is off.
