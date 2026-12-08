// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/bars.hpp"
#include "core/color.hpp"
#include "test.hpp"

using namespace kestrel;

// 16:9 frame (192x108) with letterbox bars of `bar` rows top and bottom, and an
// optional subtitle line of sparse white pixels inside the bottom bar.
static FrameStats letterbox(int bar, bool subtitle = false, int pillar = 0, float pic_nits = 80)
{
    AnalysisImage im;
    im.width = 192;
    im.height = 108;
    im.rgba.assign(size_t(im.width) * im.height * 4, 0.0f);
    float pic = pq_from_nits(pic_nits);
    for (int y = bar; y < im.height - bar; y++)
        for (int x = pillar; x < im.width - pillar; x++) {
            float *p = &im.rgba[(size_t(y) * im.width + x) * 4];
            p[0] = p[1] = p[2] = pic * (0.6f + 0.4f * ((x * 7 + y * 3) % 10) / 10.0f);
        }
    if (subtitle) {
        int y = im.height - bar / 2;
        for (int x = 60; x < 130; x += 9) // ~5 % lit: sparse text
            for (int k = 0; k < 1; k++) {
                float *p = &im.rgba[(size_t(y) * im.width + x + k) * 4];
                p[0] = p[1] = p[2] = pq_from_nits(200);
            }
    }
    return measure_frame(im);
}

TEST(bars_detect_scope_letterbox)
{
    BarDetector d;
    // 2.40:1 inside 16:9: bars of (108 - 192/2.4) / 2 = 14 rows.
    ActiveArea a = d.detect(letterbox(14));
    CHECK_NEAR(a.top, 14.0 / 108, 1e-6);
    CHECK_NEAR(a.bottom, 14.0 / 108, 1e-6);
    CHECK_NEAR(a.aspect(16.0f / 9.0f), 2.4, 0.02);
    CHECK(!a.has_subtitles);
}

TEST(bars_subtitle_in_bar_not_picture)
{
    BarDetector d;
    ActiveArea a = d.detect(letterbox(14, true));
    // The subtitle row must not shrink the bottom bar...
    CHECK_NEAR(a.bottom, 14.0 / 108, 1e-6);
    // ...but it is reported.
    CHECK(a.has_subtitles);
    CHECK(a.sub_top > 1.0f - 14.0f / 108);
}

TEST(bars_pillarbox)
{
    BarDetector d;
    ActiveArea a = d.detect(letterbox(0, false, 24));
    CHECK_NEAR(a.left, 24.0 / 192, 1e-6);
    CHECK_NEAR(a.right, 24.0 / 192, 1e-6);
}

TEST(bars_hysteresis_grow_now_shrink_later)
{
    BarDetectorParams p;
    p.hold_frames = 5;
    BarDetector d(p);
    d.update(letterbox(14)); // scope
    // IMAX-style opening to full frame: adopted on the first frame.
    const ActiveArea &a = d.update(letterbox(0));
    CHECK_NEAR(a.top, 0.0, 1e-6);
    // Back to scope: only after 5 frames.
    for (int i = 0; i < 4; i++)
        d.update(letterbox(14));
    CHECK_NEAR(d.current().top, 0.0, 1e-6);
    d.update(letterbox(14));
    CHECK_NEAR(d.current().top, 14.0 / 108, 1e-6);
}

TEST(bars_dark_frames_keep_shape)
{
    // A night scene: the picture's dark edges look like bars, so the picture
    // seems narrower. Below the dark-frame level that must not change the shape.
    BarDetectorParams p;
    p.hold_frames = 3;
    BarDetector d(p);
    d.update(letterbox(0)); // full frame
    for (int i = 0; i < 10; i++)
        d.update(letterbox(14, false, 0, 3.0f)); // brightest pixel 3 nits
    CHECK_NEAR(d.current().top, 0.0, 1e-6);
    // The same shape in a normal scene is followed after the hold.
    for (int i = 0; i < 3; i++)
        d.update(letterbox(14));
    CHECK_NEAR(d.current().top, 14.0 / 108, 1e-6);

    // Off: dark frames count like any other.
    p.min_peak_pq = 0;
    BarDetector off(p);
    off.update(letterbox(0));
    for (int i = 0; i < 3; i++)
        off.update(letterbox(14, false, 0, 3.0f));
    CHECK_NEAR(off.current().top, 14.0 / 108, 1e-6);
}
