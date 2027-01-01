# Install

Kestrel comes as Debian packages for **Ubuntu 24.04** (x86-64):

| Package | What it holds |
|---|---|
| `kestrel` | the engine (`kestreld`), web UI, `kestrel-play` for Kodi, services, model tools. Capture support is built in and works once Blackmagic's driver is installed. |
| `kestrel-tensorrt` | optional: RIFE motion estimation on RTX 20xx and newer (a plugin; needs NVIDIA's TensorRT) |
| `kestrel-ncnn` | optional: RIFE motion estimation on any Vulkan GPU, e.g. GTX 10xx (a plugin; nothing else needed) |

**Only test builds exist so far.** Every change that passes the automated tests
on `main` is published as a GitHub *pre-release* named like
`0.1.0~alpha20261206.77bf798` (date and commit). These have passed tests on a
software GPU but have not been run on real hardware yet. The first stable
release (`0.1.0`) comes after that, and upgrades cleanly over any test build.

**64-bit ARM boards** (RK3588, such as the Radxa ROCK 5 ITX) have no packages
yet: see [ARM boards](#arm-boards-rk3588) below. To build from source on a PC
(development, other distributions), see `docs/build.md`.

## Before you start: a minimal box

For direct output the box needs no desktop: start from **Ubuntu Server 24.04
(minimized)** with OpenSSH. Kestrel gives its own timing threads real-time
priority and holds the CPU out of deep sleep while a picture is shown; it does
not need a real-time kernel. Details, optional box settings, Secure Boot and how
to measure: `docs/realtime.md`.

## 1. NVIDIA driver

```sh
sudo ubuntu-drivers install     # the recommended proprietary driver
                                # (GTX 10-series cards: the 580 branch, docs/hardware.md)
sudo reboot
nvidia-smi                      # shows the GPU
vulkaninfo --summary | grep deviceName   # (package vulkan-tools) shows it too
```

The driver's kernel modules come in two kinds, and the card decides which:

| Card | Package |
|---|---|
| GTX 10-series (Pascal) | `nvidia-driver-580` (closed modules only) |
| RTX 20 / 30 / 40-series | `nvidia-driver-580-open` recommended (closed also works) |
| RTX 50-series (Blackwell) | `nvidia-driver-580-open` (open modules only) |

`ubuntu-drivers install` normally picks the right one. When you change cards,
change the package too, before the reboot (`sudo apt install nvidia-driver-580-open`
replaces the other). With Secure Boot on, enrol the module key on the next boot
(`docs/realtime.md`).

## 2. Install Kestrel

Download `kestrel_<version>_amd64.deb` (and `kestrel-tensorrt_…` if you want
RIFE) from the newest release on the
[Releases page](https://github.com/acmodak/kestrel-video-processor/releases),
then:

```sh
sudo apt install ./kestrel_*_amd64.deb
```

Use `apt` with the `./` path, not `dpkg -i`: apt fetches the libraries Kestrel
needs (libass, shaderc and others) from Ubuntu. FFmpeg and libplacebo are built in.

Installing creates the `kestrel` service user and these files:

| Path | |
|---|---|
| `/usr/bin/kestreld`, `/usr/bin/kestrel-play` | engine, Kodi launcher |
| `/etc/kestrel/kestrel.json` | settings (the web UI saves here; kept on upgrade) |
| `/var/lib/kestrel/` | profiles, LUTs, resume positions (kept on upgrade) |
| `/var/cache/kestrel/` | built shaders, so films and AI upscaling models start faster (safe to delete) |
| `/usr/share/kestrel/` | web UI, default settings, Kodi file, model tools |
| `/usr/lib/kestrel/` | plugins (`kestrel-tensorrt`, `kestrel-ncnn`) |
| `kestreld.service`, `kestrel-ui.service` | the engine and the web UI (port 8080) |

The services are **not started** by the install, because the next step decides
how Kestrel reaches the screen.

## 3. Choose how Kestrel shows the picture

### Direct output: the box only runs Kestrel

Kestrel drives the display itself (best timing, no desktop). This is the
default in the settings (`output.sink = "display"`).

```sh
sudo systemctl disable --now display-manager   # the screen must be free
sudo systemctl enable --now kestreld kestrel-ui
```

Open `http://<box>:8080/`. To get the desktop back:
`sudo systemctl disable --now kestreld && sudo systemctl enable --now display-manager`.

### With Kodi: Kodi and Kestrel share the desktop

(Or, with the direct display output and no desktop at all: Kodi runs headless
and Kestrel shows its menus as an input. Experimental; `docs/kodi.md`, "Kodi
inside Kestrel".)

Kodi stays the menu; Kestrel opens a fullscreen window while a film plays
(`docs/kodi.md`). Not yet tried on a real Kodi box; please report what you find.

1. Settings: with the engine stopped, set `"sink": "window"` in the
   `output` section of `/etc/kestrel/kestrel.json` (the web UI does not
   change the output type).
2. Let the engine service open windows on Kodi's screen:
   ```sh
   sudo systemctl edit kestreld
   ```
   and add
   ```ini
   [Service]
   Environment=DISPLAY=:0
   ```
   In the session Kodi runs in, allow the `kestrel` user on the X server, for
   example in that user's autostart: `xhost +SI:localuser:kestrel`.
3. Kodi's player hook and socket access:
   ```sh
   cp /usr/share/kestrel/kodi/playercorefactory.xml ~/.kodi/userdata/   # as the Kodi user
   sudo usermod -aG kestrel <kodi-user>                                # then log in again
   ```
4. `sudo systemctl enable --now kestreld kestrel-ui`, then restart Kodi.

## 4. Optional: HDMI capture (DeckLink)

Install Blackmagic **Desktop Video** for Linux from Blackmagic's support site
(Blackmagic does not allow anyone else to distribute it). Nothing in Kestrel
needs rebuilding: `kestreld --version` already says `capture: DeckLink`.

```sh
sudo systemctl restart kestreld
```

Then press **Use** next to the card on the web UI's Input page. Details: `docs/capture.md`.
Without the driver, choosing `decklink` logs "Desktop Video driver not
installed" and Kestrel keeps retrying every 2 s.

## 5. Optional: RIFE motion on the GPU

Without a RIFE model Kestrel measures motion with its CPU estimator. RIFE is
better (fewer tears at edges, steadier on fine detail) and runs on the GPU
through one of two plugins. `interp.flow_backend = "auto"` (the default) uses
TensorRT when its engine is set and works, else ncnn when its model is set,
else the CPU, so one set-up works if you change cards.

| GPU | Driver | Use | Notes |
|---|---|---|---|
| GTX 1070 (Pascal) | 580 branch | `kestrel-ncnn` | TensorRT 10 and later do not support Pascal. 580 is the last driver branch for GTX 10xx cards: stay on it. |
| RTX 2070 (Turing) | 580 or newer | `kestrel-tensorrt` | ncnn also works. |
| RTX 3070 (Ampere) | 580 or newer | `kestrel-tensorrt` | ncnn also works. |
| RTX 4070 (Ada) | 580 or newer | `kestrel-tensorrt` | ncnn also works. |
| RTX 5070 (Blackwell) | 580 or newer | `kestrel-tensorrt` | needs **TensorRT 10.8 or later with CUDA 12.8 or later** (earlier versions do not know these cards). ncnn also works. |

Both plugins can be installed together. The motion size is the same for both:
`interp.flow_width` (default 480) and the height that keeps the film's shape
(270 for 16:9).

### On any GPU: RIFE on Vulkan (`kestrel-ncnn`)

1. `sudo apt install ./kestrel-ncnn_*_amd64.deb`. Nothing else to install:
   ncnn is built in and uses the NVIDIA (or Mesa) Vulkan driver you already have.
2. Make the model on any computer with Python (a GPU is not needed), from a
   RIFE checkout as in `docs/build.md` ("Motion interpolation with RIFE"):
   ```sh
   pip install torch pnnx ncnn
   python3 /usr/share/kestrel/tools/export_rife_ncnn.py --rife-dir Practical-RIFE \
       --width 480 --height 270 --out /var/lib/kestrel/rife_480 --check
   ```
   This writes `rife_480.ncnn.param` and `rife_480.ncnn.bin`; `--check`
   compares the result with PyTorch.
3. Web UI, Motion → Advanced: ncnn model = `/var/lib/kestrel/rife_480.ncnn.param`.

### RTX 20xx and newer: RIFE on TensorRT (`kestrel-tensorrt`)

1. Install the plugin: `sudo apt install ./kestrel-tensorrt_*_amd64.deb`.
2. Install NVIDIA's **TensorRT 10** with the **CUDA 12** runtime, from NVIDIA's
   apt repository (TensorRT installation guide, "Debian/Ubuntu" section);
   for an RTX 50xx card, TensorRT 10.8 or later and CUDA 12.8 or later.
   Include `trtexec` (package `libnvinfer-bin`) to build engines. Check:
   ```sh
   ldconfig -p | grep -E 'libnvinfer\.so\.10|libcudart\.so\.12'
   ```
   The release plugin is built for these versions. For another TensorRT
   version, build the plugin from source (`docs/build.md`).
3. Export a RIFE model and build an engine **on the PC with the card** (an
   engine only runs on the GPU model it was built for), as in `docs/build.md`;
   the export tool is installed as `/usr/share/kestrel/tools/export_rife_onnx.py`.
4. Web UI, Motion → Advanced: TensorRT engine = the engine file, then **Save**.
5. Have it rebuilt by itself: an engine belongs to one card, driver and
   TensorRT version. Put the exported model next to the engine, under the same
   name, readable by the `kestrel` user:
   ```sh
   sudo install -o kestrel -g kestrel -m 644 rife_960x540.onnx /var/lib/kestrel/models/
   ```
   Before `kestreld` starts, `kestrel-rife-engine` compares the card, driver and
   TensorRT with what the engine was built for (`rife_960x540.built-for`) and
   rebuilds it if they differ. The picture waits for that, usually about a
   minute, 5 at most. The first start after adding the model always builds.
   The old engine is kept as `rife_960x540.plan.previous`; if the build fails,
   it stays in use and the next try is after another change.
   - What it did: `journalctl -u kestrel-rife-engine`; trtexec's own output is in
     `rife_960x540.log`.
   - Build now: `sudo -u kestrel kestrel-rife-engine --force`, then
     `sudo systemctl restart kestreld`.
   - Extra trtexec options (such as `--fp16` on TensorRT 10) go in
     `rife_960x540.options`.
   - Needs `trtexec`. If it is in an unusual place, `sudo systemctl edit
     kestrel-rife-engine` and add `[Service]` with `Environment=TRTEXEC=/path/to/trtexec`.

   Without the model next to it, rebuild the engine yourself after changing
   cards; until then `auto` falls back to ncnn (if set) or the CPU.

If a plugin cannot load, the engine log says why (for example
`libnvinfer.so.10: cannot open shared object file`, or a model made for
another size) and Kestrel moves on to the next choice:
`journalctl -u kestreld | grep -E 'flow|ncnn|tensorrt'`.

## ARM boards (RK3588)

On an RK3588 board Kestrel runs on the board's own Mali GPU. That GPU is far
slower than the Nvidia cards Kestrel is built around, so the ARM install
switches **motion estimation and interpolation off** and uses lighter scaling.
What works: tone mapping, picture shape, geometry, subtitles, calibration,
playing films and HDMI input (`docs/capture.md`). There are no ARM packages
yet; the install script builds from source on the board (about 15 minutes).
Not yet run on a real board: please report what you find.

### 1. Check the board's system

Kestrel needs the board's GPU through Vulkan, which needs a mainline kernel
with the **panthor** GPU driver (Linux 6.10 or newer) and **Mesa 25.1 or newer**
(its PanVK driver). Older vendor kernels (Rockchip's 5.10 / 6.1 BSP) and older
Mesa only offer `llvmpipe`, the software driver, which is far too slow.
Start from a 64-bit Debian- or Ubuntu-based image with a mainline kernel
(for example Armbian's "current" or "edge" builds), then:

```sh
uname -r                                   # 6.10 or newer
sudo apt install vulkan-tools
vulkaninfo --summary | grep -E 'deviceName|driverName'
#   deviceName = Mali-G610 ...   driverName = panvk     <- good
#   deviceName = llvmpipe ...                           <- GPU driver missing
```

For direct output the board needs no desktop, as on a PC
(`docs/realtime.md`): a server or minimal image is fine.

### 2. Build and install

```sh
sudo apt install git
git clone https://github.com/acmodak/kestrel-video-processor.git
cd kestrel-video-processor
sudo scripts/install.sh
```

The script installs the build dependencies, builds, runs the tests, installs to
`/usr/local`, creates the `kestrel` service user and starts `kestreld` and
`kestrel-ui` (it stops the desktop for direct output; `--keep-desktop` to keep
it). On ARM it also merges the **light settings** into the new
`/etc/kestrel/kestrel.json`. Open `http://<board>:8080/`.

Options: `--no-service` (install only), `--full` (don't apply the light
settings), `--build-only`. To update later: `git pull`, then run the script
again (your settings are kept).

### 3. The light settings: motion off

`/usr/local/share/kestrel/light.json`:

| Setting | Light | Default | Why |
|---|---|---|---|
| Motion → Smooth motion (`interp.enabled`) | off | off | interpolation needs a fast GPU |
| Motion → Method (`interp.mode`) | `repeat` | `flow` | even if Smooth motion is switched on, frames are only repeated: no motion estimation, no made frames |
| Motion → Motion estimator (`interp.flow_backend`) | `cpu` | `auto` | no RIFE plugin is ever looked for |
| Display → Upscaler (`scaling.upscaler`) | `spline36` | `ewa_lanczossharp` | EWA scaling is several times the work |
| Display → Deband (`scaling.deband`) | off | on | one less pass per frame |
| Tone mapping → Contrast recovery | 0 | 0.3 | an extra full-frame pass |

To apply them to settings that already exist (a backup is kept as
`/etc/kestrel/kestrel.json.before-light`):

```sh
sudo scripts/install.sh --light
```

or, without reinstalling, through the web API (add `-u :PASSWORD` if a password is set):

```sh
curl -X POST http://<board>:8080/api/settings -H 'Content-Type: application/json' \
     --data @/usr/local/share/kestrel/light.json
curl -X POST http://<board>:8080/api/save
```

To check that nothing runs motion estimation: `journalctl -u kestreld | grep
"motion estimator"` prints nothing, and the web UI's Status shows 0
synthesised frames. To see whether the GPU keeps up, compare the GPU time per
refresh with the budget:

```sh
curl -s http://<board>:8080/api/status | jq .timings_ms.gpu   # per_refresh vs budget
```

If `per_refresh` is close to `budget`, lower the work: output at 1080p
(Display → Mode) or Upscaler `bilinear` (Display → Scaling).

### 4. Optional: hardware decoding and HDMI input

- Films are decoded on the CPU unless FFmpeg has the V4L2 request patches;
  how to build against such an FFmpeg: `docs/build.md`, ARM boards.
- HDMI input (`v4l2` source), EDID and HDR signalling: `docs/capture.md`.
- Direct output uses the board's HDMI output through Vulkan's display
  extension. If `kestreld` logs that it finds no display, use the window
  output with a desktop instead (step 3 above, "With Kodi").

## Update

Download the newer `.deb` files and install them the same way
(`sudo apt install ./kestrel_*.deb ./kestrel-tensorrt_*.deb`). Settings,
profiles and LUTs stay; running services restart on the new version. Both
packages must have the same version (apt enforces this).

## Going back to an earlier version

Every test build stays on the
[releases page](https://github.com/acmodak/kestrel-video-processor/releases)
(the newest 10). To go back, download that version's `.deb` files and install
them allowing a downgrade:

```sh
sudo apt install --allow-downgrades ./kestrel_<version>_amd64.deb ./kestrel-tensorrt_<version>_amd64.deb ./kestrel-ncnn_<version>_amd64.deb
```

Settings, profiles, base settings, backups and LUTs stay. If the older version
does not know a setting, it ignores it. If the settings themselves are the
problem, restore a backup in the web UI (Profiles & backups → Backups), or
Restore base.

## Remove

```sh
sudo apt remove kestrel kestrel-tensorrt kestrel-ncnn   # keeps settings, profiles, LUTs
sudo apt purge kestrel kestrel-tensorrt kestrel-ncnn    # deletes them too
```

## Moving from a source install

`scripts/install.sh` installs under `/usr/local` (older versions also used
`/opt/kestrel` and `/etc/systemd/system`). Remove those files before installing
the package, so the packaged ones are used; settings in `/etc/kestrel` stay
and the package keeps using them. `sudo scripts/uninstall.sh` from the checkout
does this (docs/build.md); by hand:

```sh
sudo systemctl disable --now kestreld kestrel-ui
sudo rm -f /usr/local/bin/kestreld /usr/local/bin/kestrel-play \
           /usr/local/lib/systemd/system/kestrel*.service /etc/systemd/system/kestrel*.service
sudo rm -rf /usr/local/share/kestrel /usr/local/lib/kestrel /opt/kestrel
sudo systemctl daemon-reload
```

The package warns at install time if it finds old unit files in
`/etc/systemd/system`.

## How the packages are made

`scripts/build-packages.sh` builds both packages exactly as releases are built.
It fetches only public headers (DeckLink SDK headers carried by OBS Studio,
TensorRT's headers, CUDA's runtime headers). `scripts/test-package-install.sh`
installs them, runs the engine and web UI, and purges them.
`.github/workflows/prerelease.yml` runs both after CI passes on `main`. The
install test runs on a clean Ubuntu 24.04 container, and the newest 10 test
builds are kept.
