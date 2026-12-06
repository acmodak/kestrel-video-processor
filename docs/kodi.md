# Using Kestrel with Kodi

Kodi keeps doing what it is good at (library, artwork, menus, watched status,
the remote); Kestrel plays the films. When you press play on a film, Kodi hands
the file to `kestrel-play`, hides itself, and comes back when the film ends or
you stop it.

No capture card is involved, and files carry no HDCP, so every Kestrel feature
works: look-ahead tone mapping, aspect handling, NLS, interpolation, 3D LUTs.

## Set up

1. Install Kestrel (`docs/install.md`, "With Kodi"). This also installs
   `kestrel-play` (`/usr/bin`; `/usr/local/bin` for a source install).
2. Copy the player file to Kodi's userdata folder, for the user Kodi runs as:
   ```sh
   cp /usr/share/kestrel/kodi/playercorefactory.xml ~/.kodi/userdata/
   ```
   (Source install: `/usr/local/share/kestrel/kodi/`. The file names the right
   `kestrel-play` path for each.)
3. Make sure that user can reach the engine's socket:
   `sudo usermod -aG kestrel <kodi-user>` (log out and back in).
4. Restart Kodi.

Films and episodes now play through Kestrel; internet streams (trailers,
add-ons) stay in Kodi's own player.

## Screen sharing

Kodi and Kestrel take turns on the same screen. Run Kestrel's windowed output
(`"output": {"sink": "window"}`) under the same X11 session as Kodi: Kestrel's
window goes fullscreen while a film plays and away when it is idle. (The direct
display output owns the screen exclusively and cannot share it with Kodi.)

## While playing

- **Resume:** `kestrel-play` remembers where each film was stopped
  (`/var/lib/kestrel/resume.json`) and continues from there next time, except in
  the first minute or the last 5 %.
- **Remote:** play/pause, skip ±10 s / ±60 s and stop are handled by Kestrel's
  window (keyboard / CEC keys). **Menu** opens Kestrel's on-screen menu for
  picture, shape, motion, subtitle and audio settings; **S** and **A** cycle
  subtitle and audio tracks. The phone web UI works too (it has a remote).
  See `docs/ui.md`.
- **Watched status:** Kodi marks a film watched after it has played for at least
  `playcountminimumtime` seconds (5 minutes in the provided file).

## Audio

Kestrel plays the film's sound itself. Set `audio.device` (Audio tab) to the
HDMI output the receiver is on; `aplay -L` lists the names, for example
`hdmi:CARD=NVidia,DEV=0`. With `audio.passthrough` on (the default), Dolby
Digital, Dolby Digital Plus, Dolby TrueHD (with Atmos), DTS and DTS-HD Master
Audio (with DTS:X) go to the receiver untouched, as IEC 61937 bitstreams; other
formats are decoded to multichannel PCM. `audio.delay_ms` adjusts lip sync.
