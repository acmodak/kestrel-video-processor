#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build FFmpeg's libraries under the LGPL (2.1 or later) for Kestrel's packages:
# static, decoding only.
#
#   scripts/build-ffmpeg.sh PREFIX
#   cmake ... -DFFMPEG_DIR=PREFIX
#
# Why: Ubuntu's FFmpeg is built with GPL parts (--enable-gpl: x264, x265 and
# others). Kestrel's own licence allows it to run together with the DeckLink
# and NVIDIA libraries (LICENSE-EXCEPTION.md), but that permission cannot cover
# other people's GPL code. Kestrel uses none of the GPL parts, so the packages
# leave them out. Building for your own use needs none of this: the system's
# FFmpeg is fine.
#
# Needs: nasm pkg-config libdav1d-dev libgnutls28-dev zlib1g-dev libbz2-dev
#        liblzma-dev libva-dev libdrm-dev libvulkan-dev
# The licence texts are copied to PREFIX/share/licenses for the kestrel package.
set -euo pipefail
[[ $# -eq 1 ]] || { echo "usage: $0 PREFIX" >&2; exit 1; }
PREFIX="$(mkdir -p "$1" && cd "$1" && pwd)"
# The same series as Ubuntu 24.04. Move to its newest point release for fixes:
# the packages no longer get FFmpeg's security updates from Ubuntu.
FFMPEG_TAG=n6.1.7
FFMPEG_COMMIT=64f08760e20e4b48b5278f1cc1f8829f3c198f5c
# NVIDIA decoding headers (MIT).
NVCODEC_TAG=n11.1.5.3
NVCODEC_COMMIT=43d91706e097565f57b311e567f0219838bcc2f6
STAMP="$FFMPEG_TAG $NVCODEC_TAG $(sha256sum <"$0" | cut -c1-12)"   # changed options mean a new build
if [[ -f "$PREFIX/lib/libavcodec.a" && "$(cat "$PREFIX/VERSION" 2>/dev/null)" == "$STAMP" ]]; then
    echo "FFmpeg $FFMPEG_TAG (LGPL) already in $PREFIX"
    exit 0
fi
SRC="$(mktemp -d)"
trap 'rm -rf "$SRC"' EXIT
echo "building FFmpeg $FFMPEG_TAG (LGPL) into $PREFIX"
git -c advice.detachedHead=false clone -q --depth 1 --branch "$NVCODEC_TAG" https://github.com/FFmpeg/nv-codec-headers "$SRC/nv"
git -c advice.detachedHead=false clone -q --depth 1 --branch "$FFMPEG_TAG" https://github.com/FFmpeg/FFmpeg "$SRC/src"
check() { # DIR TAG COMMIT
    local got; got="$(git -C "$1" rev-parse HEAD)"
    [[ "$got" == "$3" ]] || { echo "$2 is $got, expected $3" >&2; exit 1; }
}
check "$SRC/src" "FFmpeg $FFMPEG_TAG" "$FFMPEG_COMMIT"
check "$SRC/nv" "nv-codec-headers $NVCODEC_TAG" "$NVCODEC_COMMIT"
make -s -C "$SRC/nv" install PREFIX="$SRC/nv-prefix" >/dev/null
cd "$SRC/src"
# No --enable-gpl, --enable-version3 or --enable-nonfree. All of FFmpeg's own
# decoders and demuxers stay in; of the encoders and muxers only PNG
# (screenshots) and spdif. --disable-autodetect: only what is named here.
PKG_CONFIG_PATH="$SRC/nv-prefix/lib/pkgconfig" ./configure --prefix="$PREFIX" \
    --enable-static --disable-shared --enable-pic --disable-programs --disable-doc --disable-debug \
    --disable-avdevice --disable-avfilter --disable-swscale --disable-postproc \
    --disable-encoders --enable-encoder=png --disable-muxers --enable-muxer=spdif \
    --disable-autodetect --enable-zlib --enable-bzlib --enable-lzma --enable-iconv \
    --enable-gnutls --enable-libdav1d \
    --enable-ffnvcodec --enable-cuda --enable-cuvid --enable-nvdec \
    --enable-vaapi --enable-libdrm --enable-vulkan >"$SRC/log" ||
    { tail -20 "$SRC/log" ffbuild/config.log >&2; exit 1; }
if ! grep -q '^License: LGPL version 2.1 or later' "$SRC/log"; then
    echo "FFmpeg did not configure as LGPL 2.1 or later:" >&2
    grep '^License' "$SRC/log" >&2
    exit 1
fi
make -j"$(nproc)" >"$SRC/log" 2>&1 || { tail -40 "$SRC/log" >&2; exit 1; }
make install >"$SRC/log" 2>&1 || { tail -40 "$SRC/log" >&2; exit 1; }
mkdir -p "$PREFIX/share/licenses"
{
    echo "kestreld contains FFmpeg's libavformat, libavcodec, libavutil and libswresample,"
    echo "unchanged, under the GNU Lesser General Public License 2.1 or later (below)."
    echo "Source: https://github.com/FFmpeg/FFmpeg, tag $FFMPEG_TAG ($FFMPEG_COMMIT)."
    echo "Built by scripts/build-ffmpeg.sh in Kestrel's source, which has the options used."
    echo "This software is based in part on the work of the Independent JPEG Group."
    echo
    echo "FFmpeg was built with NVIDIA's nv-codec-headers $NVCODEC_TAG, under these terms:"
    echo
    # The notice at the top of the header, without the comment marks.
    sed -n '2,/\*\//{/\*\//!s/^ \* \{0,1\}//p}' "$SRC/nv/include/ffnvcodec/dynlink_cuviddec.h"
    echo
    cat COPYING.LGPLv2.1
} >"$PREFIX/share/licenses/ffmpeg-LICENSE.txt"
grep -q "NVIDIA Corporation" "$PREFIX/share/licenses/ffmpeg-LICENSE.txt"
echo "$STAMP" >"$PREFIX/VERSION"
echo "FFmpeg $FFMPEG_TAG (LGPL) installed in $PREFIX"
