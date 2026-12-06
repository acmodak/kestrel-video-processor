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

Kestrel uses RIFE (by hzwer, MIT licence) for motion estimation only: the
network measures how things move between two frames at a reduced size, and
Kestrel builds the in-between frames itself at full resolution
(`docs/interpolation.md`). Two sources of RIFE models work:

| Checkout | Models | Use it for |
|---|---|---|
| [Practical-RIFE](https://github.com/hzwer/Practical-RIFE) | v4.x (4.25 is the authors' current default) | Watching: the quality target |
| [ECCV2022-RIFE](https://github.com/hzwer/ECCV2022-RIFE) | The paper's models | Its training code (`train.py`) is the base for fine-tuning on film |

1. Try it offline first: `tools/interp_prototype.py` (see `docs/interpolation.md`).
2. Get a model. Practical-RIFE: download one from its README and put its `*.py`
   files and `flownet.pkl` in `Practical-RIFE/train_log/`. ECCV2022-RIFE: put
   the paper model's `flownet.pkl` in `ECCV2022-RIFE/train_log/`.
3. Export it at the motion size Kestrel will use (`interp.flow_width` and the
   matching height) and check the result (needs `pip install torch onnx
   onnxruntime`):
   ```sh
   python3 tools/export_rife_onnx.py --rife-dir Practical-RIFE --out rife.onnx \
           --width 1920 --height 1080 --check
   ```
   The script recognises either checkout, takes the number of refinement
   stages from the model itself (v4.25 has five, earlier v4 models four, the
   paper's models three; `--scale-list` overrides), and prints the motion it
   measures on a test picture moved by (+6, −3) pixels. `--check` compares the
   ONNX model with PyTorch. The export has a fixed size (RIFE's warp layer
   bakes in its sampling grid), so export again for another size.

   Kestrel measures motion at `interp.flow_width` and the height that keeps
   the file's frame shape. A 1920x1080 engine fits 16:9 files (including scope
   films with black bars). A file encoded without bars, such as 3840x1600,
   needs an engine of its own shape (1920x800); without one, Kestrel logs the
   size it needs and uses the CPU estimator for that file.
4. Build a TensorRT engine for your GPU:
   ```sh
   trtexec --onnx=rife.onnx --fp16 --saveEngine=/var/lib/kestrel/rife_1920x1080.engine
   ```
5. Settings: `interp.enabled = true`, `interp.flow_backend = "tensorrt"`,
   `interp.model_path = "/var/lib/kestrel/rife_1920x1080.engine"`,
   `interp.flow_width = 1920`.

To fine-tune a model for film and for Kestrel's own frame building, see
`docs/training.md`.

`tests/tools/test_export_rife.py` checks the export against stand-in v4 and
v4.25 models (run it where PyTorch and onnxruntime are installed).
