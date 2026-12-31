#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build Kestrel's Debian packages (amd64) the way releases are built, for the
# Ubuntu version this runs on (24.04 or 26.04: their libraries differ, so each
# needs its own packages).
#
#   scripts/build-packages.sh [VERSION]
#   scripts/build-packages.sh --print-version    # just say it
#
# VERSION defaults to a pre-release version from the commit's date and time (UTC)
# and its id; "+ubuntu26.04" is added to either:
#   0.1.0~alpha20261231.195336.77bf798+ubuntu26.04
# The time is there for apt: several test builds a day must sort in the order
# they were made, not by commit id.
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
# The oldest release of each TensorRT major version that Kestrel supports: a
# plugin built for it also runs on the later ones of that major version, but
# not the other way round.
TRT_TAGS="${TRT_TAGS:-v10.8.0 v11.0}"
CUDA_MAJORS="${CUDA_MAJORS:-12 13}"
CUDA_RUNTIME_WHEEL="${CUDA_RUNTIME_WHEEL:-nvidia-cuda-runtime-cu12==12.9.79}"
CUDA_NVCC_WHEEL="${CUDA_NVCC_WHEEL:-nvidia-cuda-nvcc-cu12==12.9.86}"   # crt/ headers

base=$(sed -n 's/^project(kestrel VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")
PRINT=0
if [[ "${1:-}" == --print-version ]]; then PRINT=1; shift; fi
if [[ $# -ge 1 ]]; then
    VERSION="$1"
else
    sha=$(git -C "$ROOT" rev-parse --short=7 HEAD)
    date=$(TZ=UTC git -C "$ROOT" show -s --format=%cd --date=format-local:%Y%m%d.%H%M%S HEAD)
    VERSION="${base}~alpha${date}.${sha}"
fi
VERSION="${VERSION%%+ubuntu*}+ubuntu$(. /etc/os-release && echo "$VERSION_ID")"
if [[ $PRINT -eq 1 ]]; then echo "$VERSION"; exit 0; fi
echo "Kestrel packages, version $VERSION"
mkdir -p "$DEPS"

if [[ ! -f "$DEPS/obs/plugins/decklink/linux/decklink-sdk/DeckLinkAPI.h" ]]; then
    echo "fetching DeckLink SDK headers (OBS $OBS_TAG)"
    rm -rf "$DEPS/obs"
    git clone -q --depth 1 --branch "$OBS_TAG" --filter=blob:none --sparse \
        https://github.com/obsproject/obs-studio "$DEPS/obs"
    git -C "$DEPS/obs" sparse-checkout set plugins/decklink/linux/decklink-sdk
fi
TRT_VARIANTS=""
for tag in $TRT_TAGS; do
    if [[ ! -f "$DEPS/trt-$tag/include/NvInfer.h" ]]; then
        echo "fetching TensorRT $tag headers"
        rm -rf "$DEPS/trt-$tag"
        git clone -q --depth 1 --branch "$tag" --filter=blob:none --sparse \
            https://github.com/NVIDIA/TensorRT "$DEPS/trt-$tag"
        git -C "$DEPS/trt-$tag" sparse-checkout set include
    fi
    major="${tag#v}"; major="${major%%.*}"
    for cuda in $CUDA_MAJORS; do
        TRT_VARIANTS+="${TRT_VARIANTS:+;}$major|$cuda|$DEPS/trt-$tag/include"
    done
done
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
    -DKESTREL_TENSORRT_VARIANTS="$TRT_VARIANTS" -DCUDA_INCLUDE_DIR="$CUDA_INC" \
    -DKESTREL_WITH_NCNN=ON -DNCNN_DIR="$DEPS/ncnn"
cmake --build "$OUT"
"$OUT/kestrel_tests"
rm -rf "$OUT/packages"
(cd "$OUT" && cpack -G DEB)

# What the plugin will need on the user's machine.
echo
for f in "$OUT"/libkestrel-rife-trt-*.so; do
    echo "$(basename "$f"): $(readelf -d "$f" | sed -n 's/.*NEEDED.*\[\(.*\)\]/\1/p' | grep -E 'nvinfer|cudart' | tr '\n' ' ')"
done
readelf -d "$OUT/libkestrel-rife-ncnn.so" | grep NEEDED
echo
ls -l "$OUT/packages"/*.deb
