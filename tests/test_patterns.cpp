// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/color.hpp"
#include "io/setup_patterns.hpp"
#include "test.hpp"

#include <cmath>

using namespace kestrel;

TEST(patterns_all_render)
{
    for (const auto &n : setup_pattern_names()) {
        PatternImage img;
        CHECK(render_setup_pattern(n, false, 50, 320, 180, img));
        CHECK(img.w == 320 && img.h == 180 && img.rgba.size() == size_t(320 * 180 * 4));
        for (size_t i = 3; i < img.rgba.size(); i += 4)
            if (img.rgba[i] != 0xffff) { CHECK(false); break; }
    }
    PatternImage img;
    CHECK(!render_setup_pattern("nope", false, 50, 320, 180, img));
}

TEST(patterns_code_values)
{
    CHECK(video_code(0) == 64);
    CHECK(video_code(1) == 940);
    CHECK(video_code(0.5f) == 502);
    CHECK(video_code(-1) == 4 && video_code(2) == 1019);

    PatternImage f;
    render_setup_pattern("full_field", false, 50, 64, 36, f);
    CHECK(f.code(10, 10, 0) == 502 && f.code(63, 35, 2) == 502);
    CHECK((f.rgba[0] & 0x3f) == 0); // code values sit in the top 10 bits

    // Black clipping: background is black (64), the first bar below black.
    PatternImage b;
    render_setup_pattern("black_clipping", false, 0, 1920, 1080, b);
    CHECK(b.code(2, 540, 1) == 64);
    const float bw = 1920 / 15.5f;
    CHECK(b.code(int(bw * 1.0f), 500, 0) == 56);
    CHECK(b.code(int(bw * 2.5f) + 2, 500, 0) == 60);

    // Grey steps: 21 columns 0..100 %.
    PatternImage g;
    render_setup_pattern("grey_steps", false, 0, 2100, 100, g);
    CHECK(g.code(50, 10, 0) == 64);
    CHECK(g.code(2050, 10, 0) == 940);
    CHECK(g.code(1050, 10, 0) == 502);
}

TEST(patterns_signal_and_hdr)
{
    PatternImage s, h;
    render_setup_pattern("colour_bars", false, 0, 700, 300, s);
    render_setup_pattern("colour_bars", true, 0, 700, 300, h);
    CHECK(!s.hdr && h.hdr);
    // 75 % SDR white bar; in HDR the same white sits at 203-nit reference white x 0.75^2.4.
    CHECK(s.code(50, 50, 0) == video_code(0.75f));
    const int want = video_code(pq_from_nits(std::pow(0.75f, 2.4f) * 203.0f));
    CHECK(std::abs(h.code(50, 50, 1) - want) <= 1);
    // Red bar has no green or blue in SDR.
    CHECK(s.code(550, 50, 1) == 64 && s.code(550, 50, 0) == video_code(0.75f));
    // HDR highlights are always HDR, with boxes at fixed nits.
    PatternImage hl;
    render_setup_pattern("hdr_highlights", false, 0, 1920, 1080, hl);
    CHECK(hl.hdr);
    const float bw = 1920 / 7.0f;
    const int box1000 = hl.code(int(bw * 5.5f) + 4, int(1080 * 0.1f) + 4, 0);
    CHECK(std::abs(box1000 - video_code(pq_from_nits(1000))) <= 1);
}

TEST(patterns_sharpness_one_pixel_lines)
{
    PatternImage p;
    render_setup_pattern("sharpness", false, 0, 1920, 1080, p);
    const int x0 = 1920 / 20, y = 1080 / 8 + 10;
    // One-pixel line pairs alternate every pixel.
    for (int x = x0; x < x0 + 8; x++)
        CHECK(p.code(x, y, 0) != p.code(x + 1, y, 0));
}
