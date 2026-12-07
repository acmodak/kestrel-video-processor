#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build ncnn (Tencent, BSD 3-Clause) the way Kestrel's RIFE/ncnn plugin needs it:
# static, position-independent, with Vulkan. Nothing of ncnn is committed to Kestrel.
#
#   scripts/build-ncnn.sh PREFIX        # e.g. build-pkg/deps/ncnn
#   cmake ... -DKESTREL_WITH_NCNN=ON -DNCNN_DIR=PREFIX
#
# ncnn's and glslang's licence texts are copied to PREFIX/share/licenses for
# the kestrel-ncnn package.
set -euo pipefail
PREFIX="$(mkdir -p "$1" && cd "$1" && pwd)"
NCNN_TAG="${NCNN_TAG:-20261020}"
if [[ -f "$PREFIX/lib/libncnn.a" && "$(cat "$PREFIX/VERSION" 2>/dev/null)" == "$NCNN_TAG" ]]; then
    echo "ncnn $NCNN_TAG already in $PREFIX"
    exit 0
fi
SRC="$(mktemp -d)"
trap 'rm -rf "$SRC"' EXIT
echo "building ncnn $NCNN_TAG into $PREFIX"
git clone -q --depth 1 --branch "$NCNN_TAG" https://github.com/Tencent/ncnn "$SRC/ncnn"
git -C "$SRC/ncnn" submodule update -q --init --depth 1 glslang
cmake -S "$SRC/ncnn" -B "$SRC/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DNCNN_VULKAN=ON -DNCNN_SHARED_LIB=OFF -DNCNN_PYTHON=OFF \
    -DNCNN_BUILD_TOOLS=OFF -DNCNN_BUILD_EXAMPLES=OFF -DNCNN_BUILD_BENCHMARK=OFF -DNCNN_BUILD_TESTS=OFF >/dev/null
cmake --build "$SRC/build"
cmake --install "$SRC/build" >/dev/null
mkdir -p "$PREFIX/share/licenses"
cp "$SRC/ncnn/LICENSE.txt" "$PREFIX/share/licenses/ncnn-LICENSE.txt"
cp "$SRC/ncnn/glslang/LICENSE.txt" "$PREFIX/share/licenses/glslang-LICENSE.txt"
echo "$NCNN_TAG" > "$PREFIX/VERSION"
echo "ncnn $NCNN_TAG installed in $PREFIX"
