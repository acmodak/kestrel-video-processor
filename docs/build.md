# Build and install

Tested on Ubuntu 24.04 / Debian 13. Needs libplacebo ≥ 6.338.

## Dependencies

```sh
sudo apt install build-essential cmake ninja-build pkg-config \
     libplacebo-dev libvulkan-dev libavformat-dev libavcodec-dev libavutil-dev \
     libswresample-dev libasound2-dev nlohmann-json3-dev libx11-dev libxrandr-dev python3 \
     libass-dev fonts-dejavu-core
```

Nvidia proprietary driver (it provides Vulkan with `VK_KHR_display`).

## Build

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build
build/kestrel_tests
(cd ui && python3 -m unittest discover tests)
```

Options:

| Option | Default | |
|---|---|---|
| `KESTREL_WITH_FFMPEG` | ON | file playback |
| `KESTREL_WITH_ALSA` | ON | audio for file playback |
| `KESTREL_WITH_X11` | ON | fullscreen window output (shares the screen with Kodi) |
| `KESTREL_WITH_DECKLINK` | OFF | capture; set `DECKLINK_SDK_DIR` to the Desktop Video SDK's `Linux/include` |
| `KESTREL_WITH_TENSORRT` | OFF | RIFE motion estimation; needs CUDA and TensorRT 10 |

```sh
cmake -S . -B build -G Ninja -DKESTREL_WITH_DECKLINK=ON \
      -DDECKLINK_SDK_DIR=$HOME/Blackmagic_DeckLink_SDK/Linux/include \
      -DKESTREL_WITH_TENSORRT=ON
```

DeckLink and TensorRT support have not been compiled against the real SDKs
yet; expect small fixes on the first build.

## Install as a service

```sh
sudo ninja -C build install                 # kestreld, /etc/kestrel/kestrel.json, unit
sudo useradd -r -G video,render,audio kestrel
sudo mkdir -p /opt/kestrel && sudo cp -r ui /opt/kestrel/
sudo cp packaging/kestrel-ui.service /lib/systemd/system/
sudo systemctl disable --now display-manager  # the display must be free
sudo systemctl enable --now kestreld kestrel-ui
```

Open `http://<box>:8080/`.

## Motion interpolation with RIFE

1. Try it offline first: `tools/interp_prototype.py` (see `docs/interpolation.md`).
2. Export and build an engine for your GPU:
   ```sh
   python3 tools/export_rife_onnx.py --rife-dir Practical-RIFE --out rife.onnx
   trtexec --onnx=rife.onnx --fp16 --saveEngine=/var/lib/kestrel/rife_1920x1080.engine \
           --shapes=img0:1x3x1080x1920,img1:1x3x1080x1920
   ```
3. Settings: `interp.enabled = true`, `interp.flow_backend = "tensorrt"`,
   `interp.model_path = "/var/lib/kestrel/rife_1920x1080.engine"`,
   `interp.flow_width = 1920`.
