# Install

Kestrel comes as Debian packages for **Ubuntu 24.04** (x86-64):

| Package | What it holds |
|---|---|
| `kestrel` | the engine (`kestreld`), web UI, `kestrel-play` for Kodi, services, model tools. Capture support is built in and works once Blackmagic's driver is installed. |
| `kestrel-tensorrt` | optional: RIFE motion estimation on the GPU (a plugin; needs NVIDIA's TensorRT) |

**Only test builds exist so far.** Every change that passes the automated tests
on `main` is published as a GitHub *pre-release* named like
`0.1.0~alpha20261206.77bf798` (date and commit). These have passed tests on a
software GPU but have not been run on real hardware yet. The first stable
release (`0.1.0`) comes after that, and upgrades cleanly over any test build.

To build from source instead (development, other distributions), see
`docs/build.md`.

## 1. NVIDIA driver

```sh
sudo ubuntu-drivers install     # the recommended proprietary driver
                                # (GTX 10-series cards: the 580 branch, docs/hardware.md)
sudo reboot
nvidia-smi                      # shows the GPU
vulkaninfo --summary | grep deviceName   # (package vulkan-tools) shows it too
```

## 2. Install Kestrel

Download `kestrel_<version>_amd64.deb` (and `kestrel-tensorrt_…` if you want
RIFE) from the newest release on the
[Releases page](https://github.com/acmodak/kestrel-video-processor/releases),
then:

```sh
sudo apt install ./kestrel_*_amd64.deb
```

Use `apt` with the `./` path, not `dpkg -i`: apt fetches the libraries Kestrel
needs (libplacebo, FFmpeg, libass and others) from Ubuntu.

Installing creates the `kestrel` service user and these files:

| Path | |
|---|---|
| `/usr/bin/kestreld`, `/usr/bin/kestrel-play` | engine, Kodi launcher |
| `/etc/kestrel/kestrel.json` | settings (the web UI saves here; kept on upgrade) |
| `/var/lib/kestrel/` | profiles, LUTs, resume positions (kept on upgrade) |
| `/usr/share/kestrel/` | web UI, default settings, Kodi file, model tools |
| `/usr/lib/kestrel/` | plugins (`kestrel-tensorrt`) |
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

Then choose `decklink` in the web UI's Input tab. Details: `docs/capture.md`.
Without the driver, choosing `decklink` logs "Desktop Video driver not
installed" and Kestrel keeps retrying every 2 s.

## 5. Optional: RIFE motion on the GPU

1. Install the plugin: `sudo apt install ./kestrel-tensorrt_*_amd64.deb`.
2. Install NVIDIA's **TensorRT 10** with the **CUDA 12** runtime, from NVIDIA's
   apt repository (TensorRT installation guide, "Debian/Ubuntu" section).
   Include `trtexec` (package `libnvinfer-bin`) to build engines. Check:
   ```sh
   ldconfig -p | grep -E 'libnvinfer\.so\.10|libcudart\.so\.12'
   ```
   The release plugin is built for these versions. For another TensorRT
   version, build the plugin from source (`docs/build.md`). TensorRT needs an
   RTX 20-series (Turing) or newer GPU; GTX 10-series cards use the CPU
   estimator.
3. Export a RIFE model and build an engine for your GPU, as in
   `docs/build.md` ("Motion interpolation with RIFE"); the export tool is
   installed as `/usr/share/kestrel/tools/export_rife_onnx.py`.
4. Web UI, Motion tab: estimator `tensorrt`, model file = the engine.

If the plugin cannot load, the engine log says why (for example
`libnvinfer.so.10: cannot open shared object file`) and Kestrel uses its CPU
motion estimator: `journalctl -u kestreld | grep flow`.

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
sudo apt install --allow-downgrades ./kestrel_<version>_amd64.deb ./kestrel-tensorrt_<version>_amd64.deb
```

Settings, profiles, base settings, backups and LUTs stay. If the older version
does not know a setting, it ignores it. If the settings themselves are the
problem, restore a backup in the web UI (Profiles & backups → Backups), or
Restore base.

## Remove

```sh
sudo apt remove kestrel kestrel-tensorrt   # keeps settings, profiles, LUTs
sudo apt purge kestrel kestrel-tensorrt    # deletes them too
```

## Moving from a source install

`scripts/install.sh` installs under `/usr/local` (older versions also used
`/opt/kestrel` and `/etc/systemd/system`). Remove those files before installing
the package, so the packaged ones are used; settings in `/etc/kestrel` stay
and the package keeps using them:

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
