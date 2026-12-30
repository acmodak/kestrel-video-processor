#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build libplacebo (LGPL 2.1 or later) the way Kestrel needs it: static, Vulkan
# only, newer than the one in Ubuntu, with one patch that keeps Kestrel's colours
# (third_party/libplacebo). libplacebo itself is not committed to Kestrel.
#
#   scripts/build-placebo.sh PREFIX     # normally deps/placebo, which cmake finds by itself
#   cmake ... -DPLACEBO_DIR=PREFIX      # any other place
#
# Needs: meson ninja-build pkg-config python3 libvulkan-dev libshaderc-dev liblcms2-dev
# The licence text is copied to PREFIX/share/licenses for the kestrel package.
set -euo pipefail
[[ $# -eq 1 ]] || { echo "usage: $0 PREFIX" >&2; exit 1; }
PREFIX="$(mkdir -p "$1" && cd "$1" && pwd)"
PLACEBO_TAG="${PLACEBO_TAG:-v7.387.0}"
# The commit the tag must point to (empty: not checked, for trying another tag).
PLACEBO_COMMIT="${PLACEBO_COMMIT-275f7dea27924cdd34ab2e6c20e448b6bc4fab65}"
PATCH="$(cd "$(dirname "$0")/.." && pwd)/third_party/libplacebo/keep-highlight-colours.patch"
STAMP="$PLACEBO_TAG $(sha256sum <"$PATCH" | cut -c1-12)"   # a changed patch means a new build
if [[ -f "$PREFIX/lib/libplacebo.a" && "$(cat "$PREFIX/VERSION" 2>/dev/null)" == "$STAMP" ]]; then
    echo "libplacebo $PLACEBO_TAG already in $PREFIX"
    exit 0
fi
SRC="$(mktemp -d)"
trap 'rm -rf "$SRC"' EXIT
echo "building libplacebo $PLACEBO_TAG into $PREFIX"
git -c advice.detachedHead=false clone -q --depth 1 --branch "$PLACEBO_TAG" https://github.com/haasn/libplacebo "$SRC/src"
got="$(git -C "$SRC/src" rev-parse HEAD)"
if [[ -n "$PLACEBO_COMMIT" && "$got" != "$PLACEBO_COMMIT" ]]; then
    echo "libplacebo $PLACEBO_TAG is $got, expected $PLACEBO_COMMIT" >&2
    exit 1
fi
# Its own Vulkan headers (newer than Ubuntu's) and the generators' Python modules.
git -C "$SRC/src" submodule update -q --init --depth 1 \
    3rdparty/Vulkan-Headers 3rdparty/jinja 3rdparty/markupsafe 3rdparty/fast_float
git -C "$SRC/src" apply "$PATCH"
meson setup "$SRC/build" "$SRC/src" --prefix="$PREFIX" --libdir=lib --buildtype=release \
    --default-library=static --wrap-mode=nodownload -Db_staticpic=true \
    -Dvulkan=enabled -Dvk-proc-addr=enabled -Dshaderc=enabled -Dglslang=disabled \
    -Dlcms=enabled -Ddovi=enabled -Dlibdovi=disabled -Dopengl=disabled -Dgl-proc-addr=disabled \
    -Dd3d11=disabled -Dunwind=disabled -Dxxhash=disabled -Ddemos=false -Dtests=false >"$SRC/log" ||
    { cat "$SRC/log" >&2; exit 1; }
ninja -C "$SRC/build" install >"$SRC/log" || { tail -40 "$SRC/log" >&2; exit 1; }
mkdir -p "$PREFIX/share/licenses"
cp "$SRC/src/LICENSE" "$PREFIX/share/licenses/libplacebo-LICENSE.txt"
echo "$STAMP" >"$PREFIX/VERSION"
echo "libplacebo $PLACEBO_TAG installed in $PREFIX"
