// SPDX-License-Identifier: GPL-3.0-or-later
// Waveform scopes from the analysis image (PQ, BT.2020).
//
//   max     brightest of R, G, B per pixel (what tone mapping looks at)
//   luma    luminance (BT.2020 weights, in linear light)
//   rgb     R, G and B as three traces drawn over each other
//   parade  R, G and B side by side
//
// The vertical axis is PQ-spaced, so equal steps look equally different.
//   source   0 to 10,000 nits: the signal as mastered
//   display  0 to the display's peak (the top is where it clips), after the
//            tone curve: the picture as it will be shown
//
// Each trace is a columns x levels grid of 0..255 densities (square-root of
// the pixel count, so faint detail stays visible). Optionally each cell also
// carries the average colour of its pixels, for drawing in the picture's
// colours. Per column it also counts pixels at the top (clipped) and at black.
#pragma once

#include "analysis/frame_stats.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace kestrel {

struct WaveformParams {
    std::string mode = "max";      // max | luma | rgb | parade
    std::string scale = "source";  // source | display
    bool colour = false;           // average picture colour per cell (max / luma)
    int columns = 192, levels = 128;
    float display_peak_nits = 100; // top of the display scale
    // Source nits -> displayed nits (the tone curve); used by the display scale.
    std::function<float(float)> tone;
};

struct Waveform {
    int columns = 0, levels = 0;
    std::string mode, scale;
    float top_nits = 10000;                  // nits at the top of the axis
    std::vector<std::vector<uint8_t>> traces; // 1 (max, luma) or 3 (R, G, B)
    std::vector<uint8_t> colour;             // columns * levels * 3 sRGB-ish, when asked
    std::vector<uint32_t> clipped, black;    // pixels per column at the top / at zero
};

// Level (0..1 on the axis) of a value in nits.
float waveform_level(float nits, float top_nits);
// Nits at a level of the axis (inverse of waveform_level).
float waveform_nits(float level, float top_nits);

Waveform compute_waveform(const AnalysisImage &img, const WaveformParams &p);

} // namespace kestrel
