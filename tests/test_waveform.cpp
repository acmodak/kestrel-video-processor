// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/waveform.hpp"
#include "core/color.hpp"
#include "test.hpp"

using namespace kestrel;

// A 4 x 2 image: left half pure red at 100 nits, right half black.
static AnalysisImage two_halves()
{
    AnalysisImage img;
    img.width = 4;
    img.height = 2;
    img.rgba.assign(4 * 2 * 4, 0.0f);
    for (int y = 0; y < 2; y++)
        for (int x = 0; x < 2; x++)
            img.rgba[(y * 4 + x) * 4] = pq_from_nits(100);
    return img;
}

static int level_with_data(const std::vector<uint8_t> &t, int cols, int levels, int col)
{
    for (int l = levels - 1; l >= 0; l--)
        if (t[size_t(l) * cols + col])
            return l;
    return -1;
}

TEST(waveform_axis_round_trip)
{
    CHECK_NEAR(waveform_level(10000, 10000), 1.0, 1e-6);
    CHECK_NEAR(waveform_nits(waveform_level(100, 10000), 10000), 100, 0.01);
    CHECK_NEAR(waveform_level(150, 150), 1.0, 1e-6);
}

TEST(waveform_modes)
{
    AnalysisImage img = two_halves();
    WaveformParams p;
    p.columns = 8; // the smallest allowed: pixel x lands in column 2x
    p.levels = 100;
    Waveform w = compute_waveform(img, p);
    CHECK(w.traces.size() == 1);
    const int want = int(waveform_level(100, 10000) * 100);
    CHECK(level_with_data(w.traces[0], 8, 100, 0) == want); // brightest channel = red
    CHECK(w.black[6] == 2 && w.black[0] == 0);

    p.mode = "luma";
    w = compute_waveform(img, p);
    // Luminance of pure red is 26 % of its value.
    CHECK(level_with_data(w.traces[0], 8, 100, 0) == int(waveform_level(26.27f, 10000) * 100));

    p.mode = "parade";
    w = compute_waveform(img, p);
    CHECK(w.traces.size() == 3);
    CHECK(level_with_data(w.traces[0], 8, 100, 0) == want);
    CHECK(level_with_data(w.traces[1], 8, 100, 0) == 0); // green at zero
}

TEST(waveform_display_scale_clips_at_the_peak)
{
    AnalysisImage img = two_halves();
    WaveformParams p;
    p.columns = 8; // the smallest allowed: pixel x lands in column 2x
    p.levels = 50;
    p.scale = "display";
    p.display_peak_nits = 80;
    p.tone = [](float n) { return std::min(n, 80.0f); }; // a hard clip at the display peak
    p.colour = true;
    Waveform w = compute_waveform(img, p);
    CHECK_NEAR(w.top_nits, 80, 1e-6);
    CHECK(level_with_data(w.traces[0], 8, 50, 0) == 49); // at the top
    CHECK(w.clipped[0] == 2 && w.clipped[2] == 2 && w.clipped[6] == 0);
    // Drawn in the picture's colour: red.
    const size_t cell = size_t(49) * 8 + 0;
    CHECK(w.colour[cell * 3] == 255 && w.colour[cell * 3 + 1] == 0 && w.colour[cell * 3 + 2] == 0);
}
