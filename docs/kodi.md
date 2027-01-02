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

## Blu-ray folders and images

Kestrel plays Blu-ray and UHD Blu-ray folders (the one with `BDMV` in it) and
`.iso` images of them, like any film. An `.iso` with an ordinary video file in
it (an `.mkv`, say) plays too: the largest one. It picks the main film itself and plays
it as one piece, also when the disc keeps it in several files (films with two
versions). The log lists the longer titles on the disc. For another one, play
its playlist: `kestrel-play "/films/Alien/BDMV/PLAYLIST/00801.mpls"`, or
`".../Alien.iso/BDMV/PLAYLIST/00801.mpls"`. When Kodi asks what to play from
the disc, Kestrel plays what you choose there.

Not supported: disc menus, encrypted discs, 3D (the 2D picture is shown), other
camera angles, and DVDs.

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

Kestrel hosts Kodi itself: it runs a small Wayland server that Kodi connects
to (`kodi --windowing=wayland`), always full screen at 1920x1080. Kodi draws
on the GPU and hands its pictures over as GPU buffers, which Kestrel uses
directly; nothing of Kodi reaches a real screen except through Kestrel. Kestrel
asks Kodi for 60 pictures a second while the menus are shown and 2 a second
during a film, so Kodi costs next to nothing then. When you play a film, Kodi starts `kestrel-play` as before; the input
switches to the film, and back to Kodi's menus when it ends or you stop it.

What Kestrel does with the menus:
- keys from the remote go to Kodi (see "Remote control" below);
- shown whole (aspect `fit`, even when films use NLS), no bar detection, no
  motion, no look-ahead (game mode), so the menus answer the remote at once;
- the display keeps its refresh rate: after a 23.976 Hz film the menus stay at
  23.976 Hz rather than switching to 60. The size follows Kodi's picture
  (1920x1080, or the configured size when upscaling), so after a small film
  the menus do not stay at its size;
- in HDR10 output, white in the menus sits at 203 nits (SDR reference white);
- the room event `playback` is `menu` (not `playing`), and `input` is `kodi`,
  so lights and masking can tell menus from films.

### Set up

1. Install Kodi: `sudo apt install kodi`. (No compositor is needed.)
2. In the web UI, Input: **Source** `kodi`, then Save. (**After a film** is
   `auto`: back to Kodi's menus whenever Kodi is connected.) With the direct display output Kestrel always listens for Kodi on
   `/run/kestrel/kodi-wayland` (Input → Kodi; **Kodi runs in** is `kestrel`),
   and keeps it connected while films play.
3. Start Kodi for Kestrel (it runs as the `kestrel` user, with its own
   settings in `/var/lib/kestrel/kodi/.kodi`, and installs the player file
   there on first start):
   ```sh
   sudo systemctl enable --now kestrel-kodi
   journalctl -u kestreld | grep kodi   # "Kodi's window is open", "Kodi's picture 1920x1080 (GPU buffer)"
   ```
   If kestreld restarts, Kodi loses its screen and exits; the service starts
   it again.
4. Kodi settings worth changing (Settings → System):
   - **Audio:** set the output device away from the HDMI device Kestrel uses
     (`audio.device`), or Kodi and Kestrel will fight over it; turn GUI sounds
     off.
   - **Services → Control:** Kodi's web server is for apps and drivers that
     need it. Kestrel's web UI has port 8080, so `kestrel-kodi.service` moves
     Kodi's from 8080 to 8081 before it starts; another port chosen in Kodi
     stays. The web server itself stays off until you turn it on. (Kodi on a
     desktop: set 8081 yourself.)

### Films on a NAS

Add the folder in the web UI, Set-up > **Network shares**, and choose its
category. Kestrel mounts it and adds it to Kodi with the category set; see
`docs/ui.md`, "Network shares". Do not add `smb://` or `nfs://` addresses in
Kodi itself: Kestrel plays files and cannot open those.

Kodi has no command for setting a category, so before Kodi starts,
`kestrel-kodi.service` writes `sources.xml` and the category in Kodi's video
database (tested with Kodi 21.3). The files as they were are kept next to them,
ending in `.before-kestrel`.

### Remote control

Kestrel reads the remote itself and passes the keys on: **while Kodi's menus
are shown, every key goes to Kodi; during a film, keys go to Kestrel** (seek,
pause, Back to stop, Menu for Kestrel's own menu). Kodi needs no set-up: it
gets ordinary key presses from Kestrel's keyboard (US layout).

- **What works as a remote:** anything the kernel sees as an input device
  with arrow keys and a select key: a radio (RF, 2.4 GHz) remote with its
  USB receiver, which needs no line of sight; a USB IR receiver such as FLIRC (program
  it as a keyboard: arrows, Enter, Backspace, C, I, Space, X), an MCE remote
  with its USB receiver, a keyboard. Plugged-in devices are found within 2
  seconds and grabbed, so the console does not also see the keys. Radio
  remotes often send Play, Back, Menu or the colour buttons as a second
  device: Kestrel reads those too, but not the mouse, and leaves power and
  sleep to the system. The log names each one it reads (`remote: reading …`).
- **Setting:** Input → Remote → **Remote control** (`input.remote`): `auto`
  (with the direct display output), `on`, `off`. The `kestrel` user needs
  group `input`; the package adds it (`sudo usermod -aG input kestrel` after a
  source install, then restart kestreld).
- **Keys Kodi gets:** remote-only keys become the keyboard keys Kodi's default
  keymap knows: OK → Enter (select), Back/Exit → Backspace (back), Menu →
  C (context menu), Info → I. Everything else goes as it is, so letters and
  numbers work for searching and media keys for play/pause.
- **Kestrel's keys during a film:** arrows seek ±10 s / ±60 s, OK or
  Play/Pause pauses, Back/Esc or Stop stops (back to Kodi), Menu opens
  Kestrel's menu, Info its information page, Fast forward / Rewind ±10 s.
- **A full keyboard works in Kodi:** Shift, Ctrl, Alt and Caps Lock are passed
  on, so capitals, symbols and shortcuts work. (Tab is Kodi's "FullScreen"
  key; with films playing in Kestrel it does nothing in the menus. Remap it in
  `/var/lib/kestrel/kodi/.kodi/userdata/keymaps/keyboard.xml` if wanted.)
- **The web UI's remote** (phone) and `/api/key` follow the same rule: Kodi's
  menus while they are shown, Kestrel during a film. The control socket also
  takes raw key codes: `{"cmd":"key","code":42,"state":"press"}` (`tap`,
  `press` or `release`; codes from linux/input-event-codes.h).
- A key held when a film starts is released in Kodi, never left stuck.
- A **CEC adapter** (Pulse-Eight USB) still talks to Kodi directly; its keys
  reach Kodi only, not Kestrel during a film.

### Kestrel's menu from Kodi

Kestrel's on-screen menu (picture, shape, motion, geometry patterns,
information) opens over Kodi's menus too, from a "Kestrel" item in Kodi. It is
drawn through the same chain as the menus behind it, so geometry and HDR
settings can be checked against them. While it is open the remote works
Kestrel's menu; **Back** at its first page, **Menu**, or 30 seconds without a
key closes it, and the keys go back to Kodi.

1. **The add-on.** `kestrel-kodi.service` copies `script.kestrel.osd` into
   Kodi's add-ons at every start (`/usr/share/kestrel/kodi/script.kestrel.osd`;
   for Kodi on a desktop, copy it to `~/.kodi/addons/` yourself, and the user
   needs group `kestrel`). Kodi lists a new add-on as disabled: enable it once
   in Add-ons → My add-ons → Program add-ons → **Kestrel** → Enable. Started
   from there, it opens the menu.
2. **A home menu item.** In the skin's menu editor, add an item with the
   custom action `RunScript(script.kestrel.osd)`. Arctic Fuse 2 and Estuary
   (through Skin Shortcuts) offer this; most skins can also pick the add-on
   itself as the item.
3. **A remote button (optional).** `/usr/share/kestrel/kodi/kestrel-keymap.xml`
   opens it on a long press of Menu (a short press stays Kodi's context menu).
   Copy it to `/var/lib/kestrel/kodi/.kodi/userdata/keymaps/` and restart
   Kodi. Any other key works the same way: `RunScript(script.kestrel.osd)`.

The add-on sends the key `osd` to the control socket
(`{"cmd":"key","name":"osd"}`); the web UI (`POST /api/key/osd`) and the
automation protocol (`KEY osd`) take it too, so a control system can open the
menu as well. Unlike `menu`, `osd` is never passed to Kodi.

This needs Kodi inside Kestrel: with Kodi on a desktop and Kestrel as a
window, Kestrel's window is hidden while Kodi's menus are shown, so its menu
only appears during a film.

### What to check on the box (first run)

- `journalctl -u kestrel-kodi`: Kodi starts and stays up (`kodi.log` is in
  `/var/lib/kestrel/kodi/.kodi/temp/`).
- `journalctl -u kestreld | grep kodi`: `hosting Kodi on /run/kestrel/kodi-wayland
  (1920x1080, GPU buffers)`, then `Kodi's window is open` and `Kodi's picture
  1920x1080 (GPU buffer)`. If it says `shared memory` instead, Kodi is drawing
  on the CPU; if it says `cannot import Kodi's GPU buffer`, tell us the format
  and modifier it names.
- The menus on the screen: sharp, right colours, and in HDR output a comfortable
  brightness.
- Cost: `kestrel-diag` / the Status page with the menus shown (GPU ms per refresh)
  and `top` for Kodi and kestreld CPU.
- Play a film from Kodi and stop it: the menus come back without the display
  switching modes (unless the film needed another rate).

### If the screen shows the console

The first program to open the card's display node (`/dev/dri/cardN`) gets the
display, and Kestrel then cannot draw (its log says `cannot draw on the
display: it is probably held by kodi.bin (…)`). Kodi opens one while starting,
so `kestrel-kodi.service` hides the display nodes from Kodi (it only needs
the render node to draw) and starts after kestreld. To see who
holds the display: `sudo sh -c 'grep -h " y " /sys/kernel/debug/dri/*/clients'`
should show only `kestrel-present`.

### How it works

Kestrel's own Wayland server (`src/io/kodi_host.cpp`) offers Kodi what it
needs and nothing more: a full-screen window (xdg-shell), shared memory and
GPU buffers (linux-dmabuf, the formats and modifiers Kestrel's GPU can import,
with its render node as the main device), one 60 Hz output, and a keyboard.
Kodi only sends a picture when its screen changes; Kestrel keeps showing the
last one, as any compositor does. Sub-windows and the clipboard are accepted
but not used.

The older way, Kodi in a headless sway with its output copied
(`input.kodi_host` = `sway`, `share/kestrel/kodi/sway.conf`), is still there,
but does not work on NVIDIA's driver: sway's headless output has no GPU buffer
sharing there, so Kodi's window never appears (blank menus).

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

Kestrel plays the film's sound itself. In the web UI, Audio → **Send it to**, pick
the receiver. A receiver on its own cable from the graphics card needs **Turn on
the port to the receiver** first: without a picture an HDMI port carries no sound.
By hand: set `audio.device` (Audio → Advanced) to the HDMI output the receiver is on; `aplay -L` lists the names, for example
`hdmi:CARD=NVidia,DEV=0`. With `audio.passthrough` on (the default), Dolby
Digital, Dolby Digital Plus, Dolby TrueHD (with Atmos), DTS and DTS-HD Master
Audio (with DTS:X) go to the receiver untouched, as IEC 61937 bitstreams; other
formats are decoded to multichannel PCM. `audio.delay_ms` adjusts lip sync.
