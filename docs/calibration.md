# Calibrating with Kestrel

Kestrel can be measured and corrected by display calibration software:
**Calman**, **ColourSpace** (and LightSpace), **HCFR** and **DisplayCAL**. It
works as the software's pattern generator over the network, and the 3D LUT
the software makes is uploaded back to Kestrel and applied to everything it
plays.

Because the patches go out through the same output as your films (same
resolution, refresh, signal type and HDMI path), what is measured is what you
watch.

## What you need

- The calibration software on a computer on the same network as the box.
- A meter the software supports.
- The box set up the way you watch: Display tab → Signal sent, Display peak,
  Gamma, Display gamut; the projector in the picture mode you use.

## How it connects

The software waits for a "Resolve" pattern generator (the DaVinci Resolve
protocol, which all four programs support). Kestrel connects to it on TCP
port **20002** and shows each patch it is sent: a colour, a background and a
window size. The connection goes from the box to the calibration computer, so
that computer must accept incoming connections on port 20002 (allow it in its
firewall).

In each program, pick the Resolve / DaVinci Resolve pattern generator as the
source. The names of the menus differ between programs and versions; look for
"Resolve" in the list of pattern sources or generators. For example, Calman's
Find Source has DaVinci as the manufacturer and a Resolve pattern generator
as the model, and DisplayCAL has Resolve in its list of displays.

Set the software to send **full-range** (PC levels, 0–255 / 0–1023) patches.
Kestrel treats the values it receives as the signal's full range and converts
them to whatever the output actually carries, exactly as it does for films.

## Measuring and making a LUT

1. On the box: Calibration page → **Use 3D LUT** off, or keep it on with
   **Apply the LUT to patches** off. (A LUT is made from the display as it
   is, uncorrected.)
2. In the software: choose the Resolve pattern generator and start it, so it
   waits for the generator to connect.
3. On the box: Calibration page → **Make a LUT** → **Pattern generator** on,
   **Calibration computer** = the software's computer's IP address,
   **Port** 20002. The status line changes to *Connected* and counts the
   patches as they come.

   While the generator is on, the film pauses (sound too) and the screen shows
   only the patches, exactly as sent: no tone mapping, scaling, geometry,
   subtitles or on-screen menu. The window size and background are whatever
   the software asks for.
4. Run the measurements and have the software build a **3D LUT in .cube
   format** for the signal you send (the "Resolve" / ".cube" 3D LUT export
   in each program). 17, 33 or 65 points all work.
5. On the box: Calibration page → **Add a LUT** → choose the .cube file →
   Upload. Choose it as **LUT for SDR** (or **LUT for HDR10**), and switch
   **Use 3D LUT** on.

## Checking a calibration

Turn on **Apply the LUT to patches** and run the software's verification
(or measure a few colours by hand). The patches then go through the LUT,
like films do.

## SDR and HDR10

A LUT corrects one kind of signal. If you watch with Display → Signal sent
`hdr10` some of the time and SDR at others, make one LUT for each: measure
with the box set to each signal (the projector in its matching mode), and set
them as **LUT for SDR** and **LUT for HDR10**. Kestrel uses the one that
matches the signal it is sending. With no HDR10 LUT, the SDR one is used for
both.

For HDR10, the patches are PQ code values sent as they are; Kestrel's tone
mapping is not involved (it is for films, where it fits them to Display peak).

## When you are done

Set **Pattern generator** back to `off`: the film carries on where it was
paused. The generator is never saved as on, so after a restart the box always
plays films. The address of the calibration computer is kept for next time.
Press **Save** to keep the LUT choice after a restart.

## What is sent where

| | |
|---|---|
| Patch messages | 4-byte big-endian length, then XML: `<calibration><color red=".." green=".." blue=".." bits="10"/><background .../><geometry x=".." y=".." cx=".." cy=".."/></calibration>` (geometry: window position and size as fractions of the frame; missing = full field) |
| Code values | `value / (2^bits − 1)` of full scale, in the output signal's encoding (gamma or PQ, output primaries) |
| LUT | Applied to the output signal (input and output both in the output's encoding), after tone mapping and before geometry and subtitles |

The end-to-end tests (`scripts/ci-smoke.sh`) check that a 10-bit full-red
patch leaves the box as exactly BT.709 red, and as exactly half red through a
LUT that halves every value.

## Not covered

- 1D LUTs and ICC profiles: Kestrel applies 3D .cube LUTs.
- Meter control: the software drives the meter itself.
- Dolby Vision calibration.
- Changing the HDR10 metadata per patch: patches carry the output mode's
  usual metadata.
