// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/peak_tracker.hpp"
#include "core/color.hpp"
#include "test.hpp"

using namespace kestrel;

// A frame whose pixels are all at `nits`, except a `hl_share` of highlight pixels.
static FrameStats synth(uint64_t idx, float nits, float hl_nits = 0, float hl_share = 0)
{
    AnalysisImage im;
    im.width = 100;
    im.height = 50;
    im.rgba.assign(size_t(im.width) * im.height * 4, 0.0f);
    int n_hl = int(hl_share * im.width * im.height);
    for (int i = 0; i < im.width * im.height; i++) {
        float v = pq_from_nits(i < n_hl ? hl_nits : nits);
        im.rgba[i * 4] = im.rgba[i * 4 + 1] = im.rgba[i * 4 + 2] = v;
    }
    FrameStats st = measure_frame(im);
    st.index = idx;
    return st;
}

TEST(peak_tracker_delays_by_lookahead)
{
    PeakTrackerParams p;
    p.lookahead = 3;
    PeakTracker t(p);
    int emitted = 0;
    for (int i = 0; i < 10; i++)
        if (auto d = t.push(synth(i, 200))) {
            CHECK(d->index == uint64_t(i - 3));
            emitted++;
        }
    CHECK(emitted == 7);
    while (t.flush())
        emitted++;
    CHECK(emitted == 10);
}

TEST(peak_tracker_resets_on_cut_first_frame)
{
    PeakTrackerParams p;
    p.lookahead = 4;
    p.percentile = 100;
    p.smoothing_frames = 50;
    PeakTracker t(p);
    std::vector<ToneDecision> out;
    for (int i = 0; i < 40; i++) {
        float n = i < 20 ? 150.0f : 3000.0f; // hard cut at frame 20
        if (auto d = t.push(synth(i, n)))
            out.push_back(*d);
    }
    while (auto d = t.flush())
        out.push_back(*d);
    // Before the cut: about 150 nits, not raised by the next scene's brightness.
    CHECK_NEAR(out[19].target_peak_nits, 150.0, 15.0);
    CHECK(!out[19].scene_cut);
    // On the cut's first frame: the new scene's level at once.
    CHECK(out[20].scene_cut);
    CHECK_NEAR(out[20].target_peak_nits, 3000.0, 300.0);
}

TEST(peak_tracker_prepares_for_highlight)
{
    PeakTrackerParams p;
    p.lookahead = 6;
    p.percentile = 99.0f;
    p.scene_low = 50; // no scene changes in this test
    p.scene_high = 60;
    PeakTracker t(p);
    std::vector<ToneDecision> out;
    for (int i = 0; i < 30; i++) {
        // A 5 % highlight at 2000 nits from frame 15 on, inside one scene.
        FrameStats st = i < 15 ? synth(i, 120) : synth(i, 120, 2000, 0.05f);
        if (auto d = t.push(st))
            out.push_back(*d);
    }
    while (auto d = t.flush())
        out.push_back(*d);
    // Ramps up before frame 15, monotonic, and is there on frame 15.
    CHECK(out[12].target_peak_nits > out[8].target_peak_nits);
    for (int i = 9; i <= 15; i++)
        CHECK(out[i].target_peak_nits >= out[i - 1].target_peak_nits - 1e-3);
    CHECK(out[15].target_peak_nits > 1500.0f);
}

TEST(peak_tracker_slow_release)
{
    PeakTrackerParams p;
    p.lookahead = 0;
    p.percentile = 100;
    p.scene_low = 50;
    p.scene_high = 60;
    p.smoothing_frames = 20;
    PeakTracker t(p);
    std::vector<ToneDecision> out;
    for (int i = 0; i < 40; i++)
        if (auto d = t.push(synth(i, 100, i < 10 ? 1000.0f : 0.0f, i < 10 ? 0.5f : 0.0f)))
            out.push_back(*d);
    // After the highlight goes away the target decays gradually, not at once.
    CHECK(out[11].target_peak_nits > 500.0f);
    CHECK(out[39].target_peak_nits < out[11].target_peak_nits);
}

TEST(peak_tracker_brightness_and_limits)
{
    PeakTrackerParams p;
    p.lookahead = 0;
    p.percentile = 100;
    p.min_peak_nits = 100;
    p.brightness_stops = 1.0f; // one stop brighter: treat content as half as bright
    PeakTracker t(p);
    auto d = t.push(synth(0, 1000));
    CHECK(d.has_value());
    CHECK_NEAR(d->target_peak_nits, 500.0, 40.0);
    PeakTracker t2(p);
    auto d2 = t2.push(synth(0, 20));
    CHECK_NEAR(d2->target_peak_nits, 100.0, 1e-3); // floor
}
