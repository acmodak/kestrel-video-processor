#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build Kestrel's Debian packages (Ubuntu 24.04, amd64) the way releases are built.
#
#   scripts/build-packages.sh [VERSION]
#
# VERSION defaults to a pre-release version from the date and commit:
#   0.1.0~alpha20261206.77bf798
# Output: build-pkg/packages/kestrel_<version>_amd64.deb,
#         build-pkg/packages/kestrel-tensorrt_<version>_amd64.deb and
#         build-pkg/packages/kestrel-ncnn_<version>_amd64.deb
#
# Needs only public headers, fetched from GitHub and PyPI into build-pkg/deps:
# the DeckLink SDK headers (carried by OBS Studio), TensorRT's headers (NVIDIA's
# TensorRT repository) and the CUDA runtime headers (NVIDIA's Python wheel). The
# TensorRT plugin is linked against stand-ins carrying NVIDIA's library names;
# the real libraries are found on the user's machine. ncnn (for the Vulkan
# plugin), libplacebo and an LGPL-only FFmpeg (for kestreld; Ubuntu's has GPL
# parts, see scripts/build-ffmpeg.sh) are built from source into build-pkg/deps.
# Nothing is committed.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build-pkg"
DEPS="$OUT/deps"
OBS_TAG="${OBS_TAG:-32.2.2}"
TRT_TAG="${TRT_TAG:-v10.16}"
TRT_MAJOR="${TRT_TAG#v}"; TRT_MAJOR="${TRT_MAJOR%%.*}"
CUDA_RUNTIME_WHEEL="${CUDA_RUNTIME_WHEEL:-nvidia-cuda-runtime-cu12==12.9.79}"
CUDA_NVCC_WHEEL="${CUDA_NVCC_WHEEL:-nvidia-cuda-nvcc-cu12==12.9.86}"   # crt/ headers
CUDA_MAJOR=12

base=$(sed -n 's/^project(kestrel VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")
if [[ $# -ge 1 ]]; then
    VERSION="$1"
else
    sha=$(git -C "$ROOT" rev-parse --short=7 HEAD 2>/dev/null || echo unknown)
    date=$(git -C "$ROOT" show -s --format=%cd --date=format:%Y%m%d HEAD 2>/dev/null || date +%Y%m%d)
    VERSION="${base}~alpha${date}.${sha}"
fi
echo "Kestrel packages, version $VERSION"
mkdir -p "$DEPS"

if [[ ! -f "$DEPS/obs/plugins/decklink/linux/decklink-sdk/DeckLinkAPI.h" ]]; then
    echo "fetching DeckLink SDK headers (OBS $OBS_TAG)"
    rm -rf "$DEPS/obs"
    git clone -q --depth 1 --branch "$OBS_TAG" --filter=blob:none --sparse \
        https://github.com/obsproject/obs-studio "$DEPS/obs"
    git -C "$DEPS/obs" sparse-checkout set plugins/decklink/linux/decklink-sdk
fi
if [[ ! -f "$DEPS/trt-$TRT_TAG/include/NvInfer.h" ]]; then
    echo "fetching TensorRT $TRT_TAG headers"
    rm -rf "$DEPS/trt-$TRT_TAG"
    git clone -q --depth 1 --branch "$TRT_TAG" --filter=blob:none --sparse \
        https://github.com/NVIDIA/TensorRT "$DEPS/trt-$TRT_TAG"
    git -C "$DEPS/trt-$TRT_TAG" sparse-checkout set include
fi
CUDA_INC="$DEPS/cuda/nvidia/cuda_runtime/include;$DEPS/cuda/nvidia/cuda_nvcc/include"
if [[ ! -f "$DEPS/cuda/nvidia/cuda_nvcc/include/crt/host_defines.h" ]]; then
    echo "fetching CUDA runtime headers"
    python3 -m pip download -q --no-deps -d "$DEPS/wheels" "$CUDA_RUNTIME_WHEEL" "$CUDA_NVCC_WHEEL"
    for w in "$DEPS"/wheels/*.whl; do
        python3 -I -m zipfile -e "$w" "$DEPS/cuda"
    done
fi

"$ROOT/scripts/build-ncnn.sh" "$DEPS/ncnn"
"$ROOT/scripts/build-placebo.sh" "$DEPS/placebo"
"$ROOT/scripts/build-ffmpeg.sh" "$DEPS/ffmpeg"

cmake -S "$ROOT" -B "$OUT" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
    -DKESTREL_PACKAGE_VERSION="$VERSION" \
    -DKESTREL_BUILD_TESTS=ON -DPLACEBO_DIR="$DEPS/placebo" -DFFMPEG_DIR="$DEPS/ffmpeg" \
    -DKESTREL_WITH_DECKLINK=ON -DDECKLINK_SDK_DIR="$DEPS/obs/plugins/decklink/linux/decklink-sdk" \
    -DKESTREL_WITH_TENSORRT=ON -DKESTREL_TENSORRT_STUBS=ON \
    -DTENSORRT_DIR="$DEPS/trt-$TRT_TAG" -DCUDA_INCLUDE_DIR="$CUDA_INC" \
    -DKESTREL_TENSORRT_MAJOR="$TRT_MAJOR" -DKESTREL_CUDA_MAJOR="$CUDA_MAJOR" \
    -DKESTREL_WITH_NCNN=ON -DNCNN_DIR="$DEPS/ncnn"
cmake --build "$OUT"
"$OUT/kestrel_tests"
rm -rf "$OUT/packages"
(cd "$OUT" && cpack -G DEB)

# What the plugin will need on the user's machine.
echo
readelf -d "$OUT/libkestrel-rife-trt.so" | grep NEEDED
readelf -d "$OUT/libkestrel-rife-ncnn.so" | grep NEEDED
echo
ls -l "$OUT/packages"/*.deb
