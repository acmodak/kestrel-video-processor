// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/peak_tracker.hpp"
#include "analysis/tone_curve.hpp"
#include "core/color.hpp"
#include "test.hpp"

#include <cmath>
#include <vector>

using namespace kestrel;

static float curve_nits(float nits, float peak, const CurveParams &p)
{
    return nits_from_pq(tone_curve_pq(pq_from_nits(nits), peak, p));
}

// A frame with `share[i]` of its pixels at `nits[i]` (the rest black).
static FrameStats frame(uint64_t idx, std::vector<std::pair<float, float>> levels)
{
    AnalysisImage im;
    im.width = 200;
    im.height = 100;
    im.rgba.assign(size_t(im.width) * im.height * 4, 0.0f);
    const int total = im.width * im.height;
    int at = 0;
    for (auto [nits, share] : levels) {
        int n = int(share * total + 0.5f);
        for (int i = 0; i < n && at < total; i++, at++) {
            float v = pq_from_nits(nits);
            im.rgba[size_t(at) * 4] = im.rgba[size_t(at) * 4 + 1] = im.rgba[size_t(at) * 4 + 2] = v;
        }
    }
    FrameStats st = measure_frame(im);
    st.index = idx;
    return st;
}

TEST(tone_curve_untouched_below_knee)
{
    CurveParams p;
    p.display_peak_nits = 100;
    p.knee = 0.5f;
    for (float n : {0.01f, 1.0f, 10.0f, 30.0f, 49.0f})
        CHECK_NEAR(curve_nits(n, 1000, p), n, n * 1e-3 + 1e-4);
}

TEST(tone_curve_reaches_display_peak_at_content_peak)
{
    for (float peak : {150.0f, 1000.0f, 4000.0f, 10000.0f})
        for (float s : {0.0f, 0.5f, 1.0f}) {
            CurveParams p;
            p.display_peak_nits = 100;
            p.steepness = s;
            CHECK_NEAR(curve_nits(peak, peak, p), 100.0, 0.5);
            CHECK(curve_nits(peak * 2, peak, p) <= 100.0f + 0.01f);
        }
}

TEST(tone_curve_monotonic_and_smooth_at_knee)
{
    for (float peak : {200.0f, 1000.0f, 4000.0f})
        for (float knee : {0.2f, 0.5f, 0.9f})
            for (float s : {0.0f, 0.25f, 1.0f})
                for (float gain : {1.0f, 0.5f}) {
                    CurveParams p;
                    p.display_peak_nits = 120;
                    p.knee = knee;
                    p.steepness = s;
                    p.gain = gain;
                    float prev = -1;
                    for (int i = 0; i <= 1000; i++) {
                        float y = tone_curve_pq(i / 1000.0f, peak, p);
                        CHECK(y >= prev - 1e-6f);
                        prev = y;
                    }
                    // No corner at the knee: the slope just below and just above match.
                    if (gain * peak > p.display_peak_nits) {
                        const float a = pq_from_nits(knee * 120.0f / gain);
                        const float e = 2e-4f;
                        const float below = (tone_curve_pq(a, peak, p) - tone_curve_pq(a - e, peak, p)) / e;
                        const float above = (tone_curve_pq(a + e, peak, p) - tone_curve_pq(a, peak, p)) / e;
                        CHECK_NEAR(above / below, 1.0, 0.1);
                    }
                }
}

TEST(tone_curve_shallow_keeps_gradation_at_the_top)
{
    CurveParams shallow, steep;
    shallow.display_peak_nits = steep.display_peak_nits = 100;
    shallow.steepness = 0;
    steep.steepness = 1;
    // Near the content peak the shallow curve still separates levels.
    float d_shallow = curve_nits(3800, 4000, shallow) - curve_nits(3000, 4000, shallow);
    float d_steep = curve_nits(3800, 4000, steep) - curve_nits(3000, 4000, steep);
    CHECK(d_shallow > d_steep * 2);
    CHECK(d_shallow > 0.3f);
}

TEST(tone_curve_gain_scales_the_picture)
{
    CurveParams p;
    p.display_peak_nits = 100;
    p.gain = 0.5f;
    CHECK_NEAR(curve_nits(40, 1000, p), 20.0, 0.05);
    // Content that fits the display after scaling is not compressed at all.
    CHECK_NEAR(curve_nits(180, 180, p), 90.0, 0.2);
}

TEST(scene_target_dark_scene_keeps_display_peak)
{
    SceneTargetParams p;
    p.display_peak_nits = 100;
    auto m = measure_scene_target(frame(0, {{20, 1.0f}}), p);
    CHECK_NEAR(m.target_nits, 100.0, 0.01);
    CHECK_NEAR(m.average_nits, 20.0, 1.0);
}

TEST(scene_target_bright_scene_and_ceiling)
{
    SceneTargetParams p;
    p.display_peak_nits = 100;
    // Average 60 nits, highlights mean 300: target = 100 + 2 x 60 = 220 (< ceiling 600).
    auto m = measure_scene_target(frame(0, {{30, 0.875f}, {270, 0.125f}}), p);
    CHECK_NEAR(m.average_nits, 0.875 * 30 + 0.125 * 270, 3.0);
    CHECK_NEAR(m.target_nits, 100 + 2 * m.average_nits, 1.0);
    // All pixels at 150 nits: 100 + 300 = 400 is above 2 x 150, so the ceiling (300) holds.
    auto c = measure_scene_target(frame(1, {{150, 1.0f}}), p);
    CHECK_NEAR(c.target_nits, 300.0, 5.0);
    // Strength 0: off.
    p.strength = 0;
    CHECK_NEAR(measure_scene_target(frame(2, {{150, 1.0f}}), p).target_nits, 100.0, 0.01);
}

TEST(scene_target_bright_area_limit)
{
    // Half the frame is a flat 400-nit sky, the rest spread over darker levels.
    std::vector<std::pair<float, float>> lv = {{400, 0.5f}};
    for (int i = 0; i < 10; i++)
        lv.push_back({2.0f + 8.0f * i, 0.05f});
    SceneTargetParams p;
    p.display_peak_nits = 100;
    p.bright_area_limit = 0;
    auto full = measure_scene_target(frame(0, lv), p);
    p.bright_area_limit = 1.5f;
    auto lim = measure_scene_target(frame(0, lv), p);
    CHECK(lim.average_nits < full.average_nits * 0.6f);
    CHECK(lim.target_nits < full.target_nits);
}

TEST(peak_tracker_scene_target_jumps_at_cut_and_moves_slowly_within)
{
    PeakTrackerParams p;
    p.lookahead = 4;
    p.percentile = 100;
    p.target_strength = 50;
    p.display_peak_nits = 100;
    p.target_speed_stops = 0.05f;
    PeakTracker t(p);
    std::vector<ToneDecision> out;
    for (int i = 0; i < 60; i++) {
        FrameStats st = i < 20 ? frame(i, {{20, 1.0f}}) : frame(i, {{30, 0.875f}, {270, 0.125f}});
        if (auto d = t.push(st))
            out.push_back(*d);
    }
    while (auto d = t.flush())
        out.push_back(*d);
    CHECK_NEAR(out[19].scene_target_nits, 100.0, 1.0); // dark scene: no scaling
    CHECK(out[20].scene_cut);
    CHECK(out[20].scene_target_nits > 200.0f);          // the new scene's target at once

    // No cuts (thresholds out of reach): the same change is spread out.
    p.scene_low = 90;
    p.scene_high = 95;
    PeakTracker u(p);
    out.clear();
    for (int i = 0; i < 80; i++) {
        FrameStats st = i < 20 ? frame(i, {{20, 1.0f}}) : frame(i, {{30, 0.875f}, {270, 0.125f}});
        if (auto d = u.push(st))
            out.push_back(*d);
    }
    for (size_t i = 1; i < out.size(); i++) {
        float step = std::fabs(std::log2(out[i].scene_target_nits) - std::log2(out[i - 1].scene_target_nits));
        CHECK(step <= 0.05f + 1e-4f);
    }
    CHECK(out.back().scene_target_nits > 200.0f);
}

TEST(peak_tracker_scene_target_never_beyond_content_peak)
{
    PeakTrackerParams p;
    p.lookahead = 0;
    p.percentile = 100;
    p.min_peak_nits = 50;
    p.target_strength = 100;
    p.display_peak_nits = 100;
    PeakTracker t(p);
    // Everything at 120 nits: a peak of 120 needs at most a 120-nit target.
    for (int i = 0; i < 5; i++)
        if (auto d = t.push(frame(i, {{120, 1.0f}}))) {
            CHECK(d->scene_target_nits <= d->target_peak_nits + 0.5f);
            CHECK(d->scene_target_nits >= 100.0f);
        }
    // Off: no target reported.
    p.target_strength = 0;
    PeakTracker off(p);
    auto d = off.push(frame(0, {{120, 1.0f}}));
    CHECK(d && d->scene_target_nits == 0.0f);
}
