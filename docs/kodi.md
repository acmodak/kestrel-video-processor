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

There are two ways for Kodi and Kestrel to share one screen.

**Kodi inside Kestrel (direct display output, no desktop).** Kestrel keeps the
screen all the time and Kodi's menus are one of its inputs, so menus go through
the same geometry correction, 3D LUT and HDR output as films, and the display
does not switch modes between the menus and a film. Experimental; see
"Kodi inside Kestrel" below.

**Kodi on a desktop, Kestrel as a window.** Run Kestrel's windowed output
(`"output": {"sink": "window"}`) under the same X11 session as Kodi: Kestrel's
window goes fullscreen while a film plays and away when it is idle. The desktop
stands between Kestrel and the display, so refresh-rate and HDR control are
weaker than with the direct output.

## Kodi inside Kestrel

Kodi runs in a headless compositor (sway, with one 1920x1080 output and Kodi
full screen on it); nothing of it reaches a real screen. Kestrel's input source
`kodi` copies that output 60 times a second and shows it like any other
picture. When you play a film, Kodi starts `kestrel-play` as before; the input
switches to the film, and back to Kodi's menus when it ends or you stop it.

What Kestrel does with the menus:
- shown whole (aspect `fit`, even when films use NLS), no bar detection, no
  motion, no look-ahead (game mode), so the menus answer the remote at once;
- the display keeps its current mode: after a 23.976 Hz film the menus stay at
  23.976 Hz rather than switching to 60;
- in HDR10 output, white in the menus sits at 203 nits (SDR reference white);
- the room event `playback` is `menu` (not `playing`), and `input` is `kodi`,
  so lights and masking can tell menus from films.

### Set up

1. Install sway and Kodi: `sudo apt install sway kodi`.
2. Start Kodi for Kestrel (it runs as the `kestrel` user, with its own settings
   in `/var/lib/kestrel/kodi/.kodi`, and installs the player file there on first
   start):
   ```sh
   sudo systemctl enable --now kestrel-kodi
   ls /run/kestrel-kodi        # a wayland-N socket appears
   ```
3. In the web UI, Input: **Source** `kodi`, **After a film** `kodi`, then Save.
   (`input.kodi_display` is already `/run/kestrel-kodi`.) Or from the shell:
   `kestreld -i kodi:/run/kestrel-kodi ...` for a quick try.
4. Kodi settings worth changing (Settings → System):
   - **Audio:** set the output device away from the HDMI device Kestrel uses
     (`audio.device`), or Kodi and Kestrel will fight over it; turn GUI sounds
     off.
   - **Services → Control:** if you enable Kodi's web server, use port 8081
     (Kestrel's web UI has 8080).

### Remote control in this first version

The headless compositor has no keyboard or IR receiver attached, so Kodi does
not see them. What works:
- a **CEC adapter** (Pulse-Eight USB): Kodi talks to it directly;
- **Kore** or another Kodi remote app, and Kodi's own web interface (JSON-RPC);
- during a film, Kestrel's keys work as before (web UI remote, `/api/key`).

Planned: Kestrel passes the remote's keys to Kodi while the menus are shown, and
takes them itself while a film plays.

### What to check on the box (first run)

- `journalctl -u kestrel-kodi`: sway and Kodi start on the NVIDIA card (sway
  needs `--unsupported-gpu`, which the service passes).
- `journalctl -u kestreld | grep kodi`: `connected to /run/kestrel-kodi/wayland-1`
  and `picture 1920x1080`.
- The menus on the screen: sharp, right colours, and in HDR output a comfortable
  brightness.
- Cost: `kestrel-diag` / Debug → Load with the menus shown (GPU ms per refresh)
  and `top` for sway and kestreld CPU. In this version every picture is read
  back from the GPU by sway and uploaded again by Kestrel (8 MB at 1080p, 60
  times a second); the next step removes that copy.
- Play a film from Kodi and stop it: the menus come back without the display
  switching modes (unless the film needed another rate).

### How it works, and what comes next

This version uses sway's screen-copy protocol (wlr-screencopy) through shared
memory: simple, and works on any GPU. Ubuntu 24.04's cage (0.1.5) would be the
lighter compositor, but it cannot size a headless output (it stays at 1280x720
and crashes when changed), so sway is used.

The second step replaces sway: Kestrel itself becomes a small Wayland server
that Kodi connects to, takes Kodi's GPU buffers directly (no copy), tells Kodi
when to draw (60 fps while the menus are shown, paused during a film) and
passes the remote's keys on.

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
