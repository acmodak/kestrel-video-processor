// SPDX-License-Identifier: GPL-3.0-or-later
// Statistics of one frame, measured on a small PQ (BT.2020) copy of it.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace kestrel {

constexpr int kHistBins = 1024; // PQ-uniform bins: bin i covers [i/1024, (i+1)/1024)
constexpr int kZoneCols = 4, kZoneRows = 4;
constexpr int kZones = kZoneCols * kZoneRows;

// A small RGB image in PQ-encoded BT.2020, values 0..1, interleaved RGBA float.
struct AnalysisImage {
    int width = 0, height = 0;
    std::vector<float> rgba; // width*height*4

    const float *px(int x, int y) const { return &rgba[(size_t(y) * width + x) * 4]; }
};

struct FrameStats {
    uint64_t index = 0;
    // Picture statistics: measured over the picture area only (bars and the
    // subtitle band left out, see MeasureOptions).
    std::array<uint32_t, kHistBins> hist{}; // of max(R,G,B)
    uint64_t pixels = 0;
    float max_pq = 0;        // brightest measured pixel
    float avg_pq = 0;        // mean max(R,G,B) of pixels above the black cutoff
    float lit_fraction = 0;  // share of pixels above the black cutoff
    // A coarse fingerprint of the picture, used to recognise a shot that
    // returns after a cut: mean max(R,G,B) in a 4x4 grid over the picture
    // area, and the mean tint of the lit pixels (R-B, and G against R+B).
    std::array<float, kZones> zones{};
    float tint_rb = 0, tint_g = 0;
    // Whole-frame statistics (bars included), used by the bar detector.
    // Per row / column: max and mean of max(R,G,B), and share of "bright" pixels.
    std::vector<float> row_max, row_mean, row_bright;
    std::vector<float> col_max, col_mean;

    // Percentile of the histogram (0..100) as a PQ value, interpolated inside its bin.
    float percentile_pq(float pct) const;
    // The histogram summed into fewer bins (bins must divide kHistBins).
    std::vector<uint32_t> coarse_hist(int bins) const;
};

struct MeasureOptions {
    float black_cutoff_pq = 1.0f / 128; // below this a pixel counts as black
    float bright_pq = 0.45f;            // "bright" for subtitle detection (~ 120 nits)
    // Bars to leave out of the picture statistics, as fractions of the frame
    // (an ActiveArea's top / bottom / left / right). One more row or column is
    // dropped inside each bar so a soft bar edge does not count as picture.
    float bar_top = 0, bar_bottom = 0, bar_left = 0, bar_right = 0;
    // Rows excluded from the picture statistics (e.g. subtitles), as [y0, y1) in rows.
    int exclude_y0 = -1, exclude_y1 = -1;
};

// Measures everything: whole-frame rows / columns, then the picture statistics.
FrameStats measure_frame(const AnalysisImage &img, const MeasureOptions &opt = {});
// Measures (again) only the picture statistics, e.g. once the bars are known.
void measure_picture(const AnalysisImage &img, const MeasureOptions &opt, FrameStats &st);

} // namespace kestrel
