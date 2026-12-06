// SPDX-License-Identifier: GPL-3.0-or-later
// Statistics of one frame, measured on a small PQ (BT.2020) copy of it.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace kestrel {

constexpr int kHistBins = 128; // PQ-uniform bins: bin i covers [i/128, (i+1)/128)

// A small RGB image in PQ-encoded BT.2020, values 0..1, interleaved RGBA float.
struct AnalysisImage {
    int width = 0, height = 0;
    std::vector<float> rgba; // width*height*4

    const float *px(int x, int y) const { return &rgba[(size_t(y) * width + x) * 4]; }
};

struct FrameStats {
    uint64_t index = 0;
    std::array<uint32_t, kHistBins> hist{}; // of max(R,G,B) over the measured area
    uint64_t pixels = 0;
    float max_pq = 0;        // brightest measured pixel
    float avg_pq = 0;        // mean max(R,G,B) of pixels above the black cutoff
    float lit_fraction = 0;  // share of pixels above the black cutoff
    // Per row / column: max and mean of max(R,G,B), and share of "bright" pixels.
    std::vector<float> row_max, row_mean, row_bright;
    std::vector<float> col_max, col_mean;

    // Percentile of the histogram (0..100) as a PQ value, interpolated inside its bin.
    float percentile_pq(float pct) const;
};

struct MeasureOptions {
    float black_cutoff_pq = 1.0f / kHistBins; // bin 0 is "black"
    float bright_pq = 0.45f;                  // "bright" for subtitle detection (~ 120 nits)
    // Rows excluded from the histogram (e.g. subtitles in the bottom bar), as [y0, y1) in rows.
    int exclude_y0 = -1, exclude_y1 = -1;
};

FrameStats measure_frame(const AnalysisImage &img, const MeasureOptions &opt = {});

} // namespace kestrel
