// SPDX-License-Identifier: GPL-3.0-or-later
// A rendered picture (float RGBA as sent to the display) -> pixels for a PNG.
#pragma once

#include <cstdint>
#include <vector>

namespace kestrel {

struct CaptureColor {
    bool pq = false;          // HDR10: PQ, BT.2020
    bool bt2020 = true;       // SDR: the signal's primaries (else BT.709)
    float gamma = 2.4f;       // SDR: the display's gamma
};

struct CaptureImage {
    int w = 0, h = 0;
    int bits = 8;             // 8, or 16 (big-endian, as PNG stores it)
    bool pq = false;          // HDR10 levels: the PNG says so (cICP)
    std::vector<uint8_t> rgb; // packed, w * 3 * bits / 8 bytes per row
};

// SDR becomes an ordinary sRGB picture (8 bit), so it looks right in any
// viewer. HDR10 keeps its levels (16 bit, PQ, BT.2020).
CaptureImage capture_image(const std::vector<float> &rgba, int w, int h, const CaptureColor &c);

} // namespace kestrel
