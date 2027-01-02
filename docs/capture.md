# HDMI capture

Kestrel takes HDMI sources and processes them like files: look-ahead tone
mapping, aspect handling, NLS, interpolation, calibration. Two kinds of
capture device work:

- **Blackmagic DeckLink** (source `decklink`): the main route on the x86 box;
  10/12-bit, HDR metadata per frame.
- **Any Video4Linux2 device** (source `v4l2`): the HDMI input built into
  Rockchip RK3588 boards (Radxa ROCK 5B / 5 ITX, Orange Pi 5 Plus), and USB
  or PCIe capture cards with a Linux driver. See [V4L2 capture](#v4l2-capture).

## DeckLink set up

1. Install Blackmagic **Desktop Video** (the driver) for Linux from
   Blackmagic's support site.
2. Kestrel's packages already include capture support (`kestreld --version`
   says `capture: DeckLink`); restart the engine after installing the driver:
   `sudo systemctl restart kestreld`. Building from source instead: download
   the **DeckLink SDK** too and run
   `sudo scripts/install.sh --decklink ~/Blackmagic_DeckLink_SDK_12.x/Linux/include`.
3. On the web UI's Input page press **Use** next to the card's input.

On a card with both SDI and HDMI (DeckLink 8K Pro G2), Kestrel captures from
the HDMI connector. An input not in use shows the signal of whichever connector
the driver has selected, so it can say "no signal" until you press **Use**.

The card detects the incoming format by itself and switches between
YCbCr 4:2:2 10-bit and RGB 4:4:4 12-bit; HDR10 metadata (PQ flag, mastering
luminance and colours) is read per frame. SDR is taken as BT.709 at any size, 4K included,
unless the source signals BT.2020; the Status page shows which.

### How the card is doing

While a DeckLink card is the input, System → **Status** shows it next to the CPU
and GPU:

| Line | What it tells |
|---|---|
| **Frames arriving** | Frames received a second, against the source's own rate. Lower: the signal, the card or the box does not keep up. |
| **Missed frames** | *Lost*: never reached Kestrel (counted from the card's own time stamps). *Skipped*: arrived, but Kestrel fell behind and threw them away. |
| **Signal losses** | Times no picture came for over half a second since the input was chosen, with the last one's time and length. A source changing its own resolution or rate does not count. Repeated losses: suspect the cable or adapter. |
| **Card temperature** | Amber from 75 °C, red from 80 °C. |
| **Card fan** | Speed of the fan that cools the card, red when it stops. Only when set up, see below. |
| Last line | The card, its slot's PCI Express link, and the signal it captures. |

With another input (Kodi, a film), only the card's temperature, fan and slot are
shown, read every 5 seconds: the card gets hot whether it is used or not.

The header's load line turns amber or red with these too. The signal's format
is also in the signal chain at the top (Input). When a source is detected but
gives no picture, the page says so and, where Kestrel can tell, why: 8K at 60 Hz
needs about 5.3 GB/s, more than a slot with four PCI Express 3.0 lanes carries.
The same figures are in `GET /api/status` under `capture` (`null` for other
inputs) and `idle_card` (a card that is not the input).

The card does not know its fan: that is plugged into the motherboard. To show
it, name the hwmon chip (or the start of its name, from `sensors`) and the
number of the fan header:
`echo "nct6 1" | sudo tee /etc/kestrel/capture-fan`. Kestrel only reads the fan;
it does not set its speed.

### Delay and lip sync

A captured picture reaches the display later than its sound reaches the
receiver. The **Input** page says by how much; set that as the audio delay on
the receiver, then add the screen's own delay (Kestrel cannot see it) by ear.

System → **Status** shows where the time goes. The parts follow each other and add
up to the total, averaged over 10 seconds:

| Part | What it is |
|---|---|
| **Frame arriving over HDMI** | The card hands a frame over once all of it has come in. *Estimated*: one source frame. |
| **Reading it from the capture card** | Copying it into memory the graphics card can reach. |
| **Waiting its turn** | Until Kestrel's next step has time for it. |
| **Loading it onto the graphics card** | Upload and conversion. |
| **Looking ahead at the next frames** | Frames held so tone mapping and Motion see what comes next. Motion does its work in this time. Game mode makes it short. |
| **Drawing the picture** | In-between frames, tone mapping, scaling, geometry. |
| **Waiting for the screen** | Finished pictures waiting for their refresh (`output.queue_frames`). *Estimated*: the queue's length in refreshes, from when the screen gave a free buffer. |

The two waits you can change: **Frames to look ahead** (Tone mapping page) and
**Finished frames waiting for the screen** (Display page).

A picture held for several refreshes counts when it first appears. The same
figures are in `GET /api/status` under `delay`; `null` while paused and without
a picture. `from` says where the way starts: `card` (the cable), `kodi` (Kodi
showing the picture) or `film` (the decoded frame being taken in). Steps an
input does not have are left out. A film's sound is timed to match its picture,
so there is no delay to set for it. `clock.latency` is only the look-ahead
Kestrel aims for, not the whole delay.

When the card is chosen, the display keeps its refresh until the source's real
rate is known, so the TV switches once at most.

## Choosing and naming inputs

The Input page lists every capture input the box has: each DeckLink input
(a multi-input card shows each one on its own) and each V4L2 capture device
(decoders and other memory-to-memory devices are left out). Each line shows
the driver's name, whether a signal is there and its format, a name field
("Apple TV", "Game console") and a **Use** button that switches to it. Names
are kept in `input.port_names`, keyed `decklink:N` or `v4l2:/dev/videoN`.
The list is also at `GET /api/inputs`. For an input not in use, the signal is
read from the card or device without capturing (DeckLink's status interface,
V4L2's DV timings); where the driver can't tell, it says "signal not known".

## Virtual inputs: several sources on one cable

With a receiver in front of Kestrel, every source arrives on the same capture
input, so Kestrel cannot tell them apart. A virtual input gives each source a
name and its own settings. Input page → **Add a device behind a receiver**: a name, and the
capture port it arrives on (or **Kodi and films**).

Choose the input in use at the top of the web UI, on the Input page, in the
on-screen menu (**Input**) or from a control system (`INPUT Apple TV`,
docs/automation.md). Choosing one also switches Kestrel to its port. Kestrel
does not follow or switch the receiver: change that yourself, or let the
control system do both.

**What an input keeps for itself:** tone mapping, look, fit and bar detection,
non-linear stretch, scaling, motion, game mode and capture signal. While an
input is in use, a change to one of these belongs to that input. Everything
else (display, geometry, screen shape, lens, masks, projector, calibration,
audio, subtitles, the motion estimator) is shared, so it is set once.

Only the differences are stored, and the Input page lists them under each
input; click one to go back to the shared value. A shared value changed later
reaches every input that has no value of its own.

- **Save** keeps the changes with the input in use. **Save for all** makes the
  changes since the last save on that input the shared settings instead;
  inputs with a value of their own keep it.
- With no input chosen, changes go to the shared settings.
- **Revert** undoes unsaved changes on every input and stays on the one being
  watched. Switching inputs is not a change that needs saving.
- **Loading a profile** while an input is in use gives that input the
  profile's picture settings; the shared ones in it (geometry, display)
  change for all.
- Starting a film selects the **Kodi and films** input. Switching to a capture
  port by hand selects its input. Where several inputs share the port, none is
  selected until you choose one.
- Lip sync is set per source on the receiver: its sound does not pass through
  Kestrel.

In the settings they are `input.virtual_inputs` (id → `name`, `port`,
`settings`; at most 16) and `input.selected`.

## No signal

A capture input that sends nothing keeps the last picture for
`input.signal_grace_s` seconds (Input → Advanced → **No-signal wait**, default 2): a source switching between SDR
and HDR or changing resolution usually drops the signal for a moment, and
the picture should not flash black. After that the screen goes black, the
status reports `source.signal = "none"` (the web UI's chain shows "No
signal") and the log says so once. When frames come back, the picture
returns at once and the log names the new format. While waiting, the engine
keeps answering: another input can be chosen at any time, including at
start-up with nothing connected.

When the incoming format changes (resolution, frame rate, HDR), the status
follows, and a new frame rate re-picks game mode and the display rate.

For tests without a card: `kestreld -i testcapture:START-END` is the test
pattern as a live input with no frames from START to END seconds.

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

## V4L2 capture

Built into every package (`kestreld --version` says `capture: ..., V4L2`); it
needs no extra driver beyond the device's own.

1. Find the device: `v4l2-ctl --list-devices` (package `v4l-utils`). On RK3588
   boards the HDMI input is usually `/dev/video0` (driver `snps_hdmirx` in
   the mainline kernel, `rk_hdmirx` in Rockchip's).
2. HDMI receivers only: tell the source what the input accepts (its EDID),
   or players send 1080p:
   `v4l2-ctl -d /dev/video0 --set-edid type=hdmi-4k-600mhz`. Check the signal
   with `v4l2-ctl -d /dev/video0 --query-dv-timings`.
3. In the web UI's Input page choose source `v4l2` and set **Other
   capture device** (Advanced → Capture), or start the engine with `-i v4l2:/dev/video0`.

What Kestrel does with it:

- **Format:** the best one the device offers: bit depth first (P010, P012,
  Y210 over 8-bit), then chroma (4:4:4, then 4:2:2, then 4:2:0). Taken:
  P010, P012, Y210/Y212/Y216, NV12/NV16/NV24 (and the swapped and "M"
  variants), YUV420/422 planar, YUYV/UYVY/YVYU/VYUY, 8-bit RGB. Compressed
  formats (MJPEG, H.264 from cheap USB sticks) are not taken. The log says
  what was chosen: `v4l2  input 3840x2160 @ 60.000, NV16 (8-bit 4:2:2), ...`.
- **Signal changes** (new resolution or rate, cable out) restart capture by
  themselves; with no signal Kestrel waits.
- **Colour:** as the driver reports it (primaries, transfer, matrix, range).
  Some HDMI receivers do not pass on the HDR InfoFrame, and V4L2 has no way
  to report HLG: if HDR shows washed out, set **Signal type** to `hdr10`
  (or `hlg`). Mastering levels and colours come from the driver when it
  has them, otherwise 1000 nits and BT.2020.
- **Clock:** the driver's buffer timestamps feed the clock lock, as with
  DeckLink. The capture thread runs at real-time priority 35.
- **Audio** is not captured: route it around the processor (see above).

Limits to know:

- **8-bit receivers.** The RK3588's HDMI input appears to deliver 8 bits per
  component only. HDR10 then arrives with 8 bits and gradients may band;
  Kestrel warns in the log when that happens. Check what yours offers with
  `v4l2-ctl -d /dev/video0 --list-formats-ext` while an HDR source plays.
- **GPU.** An RK3588 board has no slot for a graphics card; its Mali GPU is
  far slower than the Nvidia cards Kestrel is built around. Expect tone
  mapping and geometry at 1080p, perhaps 4K; motion interpolation is out of
  reach. Kestrel is packaged for x86 only so far; on ARM build it from
  source (`docs/build.md`, ARM boards). Rockchip's packed 10-bit formats
  (NV15, NV20, NV30) are taken too, should a receiver driver offer them.
- **HDCP:** same as DeckLink, protected signals show no picture.

## Status

**DeckLink:** runs on a DeckLink 8K Pro, with HDMI sources up to 4K59.94 HDR and
4K24. On that card 1080p at 120 Hz arrived with a damaged picture from the card
itself, and 8K has not been tried.

**V4L2:** built and tested without a device (format choice, colour signalling,
unpacking, GPU upload of every layout on a software GPU).

If anything is off, please send the output of `journalctl -u kestreld` and a
trace from the Debug page.
