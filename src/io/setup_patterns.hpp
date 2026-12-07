// SPDX-License-Identifier: GPL-3.0-or-later
// Built-in set-up patterns, like the ones on a test disc: black and white
// clipping, grey steps and ramps, colour bars and saturation, sharpness,
// framing, windows and full fields, and HDR highlight clipping.
//
// They are made as 10-bit limited-range video (black 64, white 940, as on a
// disc), in SDR (BT.709) or HDR10 (PQ, BT.2020), at the output size so that
// one pattern pixel is one output pixel. The engine then sends them through
// the whole chain (tone mapping, 3D LUT, geometry), so they show what a film
// would look like. Code values are stored in the top 10 bits of 16.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace kestrel {

struct PatternImage {
    int w = 0, h = 0;
    bool hdr = false;            // PQ / BT.2020; otherwise BT.709 / BT.1886
    std::vector<uint16_t> rgba;  // w * h * 4, 10-bit code values << 6, alpha full
    // 10-bit code value at (x, y), channel c.
    int code(int x, int y, int c) const { return rgba[(size_t(y) * w + x) * 4 + c] >> 6; }
};

// Pattern names, in the order the UI lists them.
const std::vector<std::string> &setup_pattern_names();

// Draws `name` at w x h. hdr picks the signal (hdr_highlights is always HDR10).
// level (0..100 % of signal) is used by window and full_field.
// Returns false for an unknown name.
bool render_setup_pattern(const std::string &name, bool hdr, float level, int w, int h, PatternImage &out);

// 10-bit limited-range code for a signal level 0..1 (values outside are kept,
// down to 4 and up to 1019, for below-black and above-white bars).
int video_code(float v);

} // namespace kestrel
