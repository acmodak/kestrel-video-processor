// SPDX-License-Identifier: GPL-3.0-or-later
// Packed capture formats, as a DeckLink card hands them over, unpacked on the
// CPU into 16-bit planes. The normal way is on the GPU (gpu/capture_upload.hpp);
// this is the fallback and the reference it is tested against.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace kestrel {

enum class RawLayout {
    V210, // YCbCr 4:2:2 10-bit: 6 pixels in 4 little-endian 32-bit words
    R12L, // RGB 4:4:4 12-bit: 8 pixels in 9 little-endian 32-bit words
};

// v210: Cb Y Cr / Y Cb Y / Cr Y Cb / Y Cr Y, 10 bits each from bit 0.
// planes: Y, Cb, Cr with the value in the top 10 bits.
inline void unpack_v210(const uint8_t *src, int w, int h, size_t stride, std::vector<uint16_t> planes[3])
{
    const int cw = w / 2;
    planes[0].resize(size_t(w) * h);
    planes[1].resize(size_t(cw) * h);
    planes[2].resize(size_t(cw) * h);
    for (int y = 0; y < h; y++) {
        const uint32_t *p = reinterpret_cast<const uint32_t *>(src + y * stride);
        uint16_t *Y = &planes[0][size_t(y) * w], *U = &planes[1][size_t(y) * cw], *V = &planes[2][size_t(y) * cw];
        const auto s = [](uint32_t v, int i) { return uint16_t(((v >> (10 * i)) & 0x3FF) << 6); };
        int x = 0;
        for (; x + 5 < w; x += 6, p += 4) {
            U[x / 2] = s(p[0], 0); Y[x] = s(p[0], 1); V[x / 2] = s(p[0], 2);
            Y[x + 1] = s(p[1], 0); U[x / 2 + 1] = s(p[1], 1); Y[x + 2] = s(p[1], 2);
            V[x / 2 + 1] = s(p[2], 0); Y[x + 3] = s(p[2], 1); U[x / 2 + 2] = s(p[2], 2);
            Y[x + 4] = s(p[3], 0); V[x / 2 + 2] = s(p[3], 1); Y[x + 5] = s(p[3], 2);
        }
        // A last group that is not full (widths like 1280 or 4096).
        const auto at = [&](int c) { return s(p[c / 3], c % 3); };
        for (int i = 0; x + i < w; i++)
            Y[x + i] = at(2 * i + 1);
        for (int i = 0; x / 2 + i < cw; i++) {
            U[x / 2 + i] = at(4 * i);
            V[x / 2 + i] = at(4 * i + 2);
        }
    }
}

// R12L: R, G, B of each pixel in turn, 12 bits each from bit 0 of a group.
// planes: R, G, B with the value in the top 12 bits.
inline void unpack_r12l(const uint8_t *src, int w, int h, size_t stride, std::vector<uint16_t> planes[3])
{
    for (int c = 0; c < 3; c++)
        planes[c].resize(size_t(w) * h);
    for (int y = 0; y < h; y++) {
        const uint32_t *p = reinterpret_cast<const uint32_t *>(src + y * stride);
        for (int x = 0; x < w; x += 8, p += 9) {
            uint64_t bits = 0;
            int have = 0, wi = 0;
            for (int c = 0; c < 24 && x + c / 3 < w; c++) {
                if (have < 12) {
                    bits |= uint64_t(p[wi++]) << have;
                    have += 32;
                }
                planes[c % 3][size_t(y) * w + x + c / 3] = uint16_t((bits & 0xFFF) << 4);
                bits >>= 12;
                have -= 12;
            }
        }
    }
}

} // namespace kestrel
