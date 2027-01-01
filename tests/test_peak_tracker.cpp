// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/peak_tracker.hpp"
#include "core/color.hpp"
#include "test.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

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

TEST(peak_tracker_shorter_lookahead_lets_the_held_frames_go)
{
    // Seen on the box: game mode on after a look-ahead of 2, and every picture
    // stayed two frames behind, half of them never shown.
    PeakTrackerParams p;
    p.lookahead = 8;
    PeakTracker t(p);
    uint64_t next = 0;
    auto feed = [&](int i) {
        for (auto d = t.push(synth(i, 200)); d; d = t.overdue())
            CHECK(d->index == next++); // every frame, in order
    };
    for (int i = 0; i < 20; i++)
        feed(i);
    CHECK(next == 12);
    p.lookahead = 0;
    t.set_params(p);
    feed(20);
    CHECK(next == 21 && t.pending() == 0);
    p.lookahead = 3; // longer again: held back again
    t.set_params(p);
    for (int i = 21; i < 30; i++)
        feed(i);
    CHECK(next == 27 && t.pending() == 3);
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

// Cuts are judged against the last half second, not the (slow) release time:
// light drifting over seconds must not be taken for partial scene changes,
// each of which pulls the curve toward the frame.
static float change_in_drift(float scene_window)
{
    PeakTrackerParams p;
    p.lookahead = 0;
    p.smoothing_frames = 60;
    p.scene_window_frames = scene_window;
    PeakTracker t(p);
    float sum = 0;
    for (int i = 0; i < 120; i++) {
        float nits = 10.0f * std::pow(10.0f, i / 119.0f); // 10 -> 100 nits over 5 s at 24p
        if (auto d = t.push(synth(i, nits)); d && i > 0) {
            CHECK(!d->scene_cut);
            sum += d->scene_change;
        }
    }
    return sum;
}

TEST(peak_tracker_scene_window_separate_from_release)
{
    // Measured: 12 frames ~6.6, 60 frames (the release time) ~12.
    CHECK(change_in_drift(12) < 0.6f * change_in_drift(60));

    // A real cut is still found at once.
    PeakTrackerParams p;
    p.lookahead = 0;
    p.smoothing_frames = 60;
    p.scene_window_frames = 12;
    PeakTracker t(p);
    bool cut = false;
    for (int i = 0; i < 30; i++)
        if (auto d = t.push(synth(i, i < 20 ? 10.0f : 200.0f)); d && i == 20)
            cut = d->scene_cut;
    CHECK(cut);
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

// ---- picture measurement --------------------------------------------------------

// A 2.39:1 picture letterboxed in a 16:9 frame: 100x56 with 12-row bars and a
// picture at pic_nits (a share hl_share of it at hl_nits), optionally with
// white subtitle text in the bottom bar.
static AnalysisImage letterboxed(float pic_nits, float hl_nits, float hl_share, bool subtitles = false)
{
    AnalysisImage im;
    im.width = 100;
    im.height = 56;
    im.rgba.assign(size_t(im.width) * im.height * 4, 0.0f);
    auto set = [&](int x, int y, float nits) {
        float *p = &im.rgba[(size_t(y) * im.width + x) * 4];
        p[0] = p[1] = p[2] = pq_from_nits(nits);
    };
    int n_hl = int(hl_share * im.width * 32), k = 0;
    for (int y = 12; y < 44; y++)
        for (int x = 0; x < im.width; x++)
            set(x, y, (y >= 20 && k++ < n_hl) ? hl_nits : pic_nits);
    if (subtitles)
        for (int y = 48; y < 51; y++)
            for (int x = 30; x < 70; x += 2)
                set(x, y, 250);
    return im;
}

TEST(measure_leaves_bars_out)
{
    // A dark scene with subtitles in the bottom bar.
    AnalysisImage im = letterboxed(15, 0, 0, true);
    FrameStats all = measure_frame(im);
    MeasureOptions mo;
    mo.bar_top = mo.bar_bottom = 12.0f / 56.0f;
    FrameStats pic = measure_frame(im, mo);
    // One more row dropped inside each bar: 30 picture rows.
    CHECK(pic.pixels == uint64_t(100 * 30));
    CHECK(all.pixels == uint64_t(100 * 56));
    // The subtitles set the whole-frame peak; the picture's peak is the picture's.
    CHECK(nits_from_pq(all.percentile_pq(99.9f)) > 200.0f);
    CHECK_NEAR(nits_from_pq(pic.percentile_pq(99.9f)), 15.0, 1.5);
    CHECK_NEAR(pic.lit_fraction, 1.0, 1e-6);
    CHECK(all.lit_fraction < 0.6f);
    // Whole-frame rows are still there for the bar detector.
    CHECK(pic.row_max.size() == 56);
    CHECK(pic.row_max[0] == 0.0f);
    CHECK(pic.row_bright[49] > 0.0f);
    // Zones cover the picture only: all lit.
    for (float z : pic.zones)
        CHECK(z > 0.1f);
}

TEST(measure_histogram_resolution)
{
    // 1000 and 1100 nits land in different bins, and the coarse copy sums up.
    AnalysisImage im = letterboxed(1000, 1100, 0.5f);
    MeasureOptions mo;
    mo.bar_top = mo.bar_bottom = 12.0f / 56.0f;
    FrameStats st = measure_frame(im, mo);
    int used = 0;
    for (uint32_t c : st.hist)
        used += c > 0;
    CHECK(used == 2);
    auto c = st.coarse_hist(128);
    CHECK(c.size() == 128);
    uint64_t sum = 0;
    for (uint32_t v : c)
        sum += v;
    CHECK(sum == st.pixels);
    CHECK_NEAR(nits_from_pq(st.percentile_pq(100)), 1100.0, 40.0);
}

// ---- shot memory ----------------------------------------------------------------

// A shot with a recognisable layout: the left and right halves at different
// levels, a tint, and a share of highlight pixels at hl_nits.
static FrameStats shot_frame(uint64_t idx, float left_nits, float right_nits, float hl_nits, float hl_share,
                             float tint = 0.0f)
{
    AnalysisImage im;
    im.width = 96;
    im.height = 54;
    im.rgba.assign(size_t(im.width) * im.height * 4, 0.0f);
    int n_hl = int(hl_share * im.width * im.height), k = 0;
    for (int y = 0; y < im.height; y++)
        for (int x = 0; x < im.width; x++) {
            float nits = k++ < n_hl ? hl_nits : (x < im.width / 2 ? left_nits : right_nits);
            float v = pq_from_nits(nits);
            float *p = &im.rgba[(size_t(y) * im.width + x) * 4];
            p[0] = v;
            p[1] = v;
            p[2] = std::max(v - tint, 0.0f);
        }
    FrameStats st = measure_frame(im);
    st.index = idx;
    return st;
}

// Shot A: a window on the left (bright, 2000-nit highlights). Shot B: a face on
// the right, nothing above 200 nits.
static FrameStats shot_a(uint64_t i) { return shot_frame(i, 300, 30, 2000, 0.02f); }
static FrameStats shot_b(uint64_t i) { return shot_frame(i, 5, 120, 0, 0, 0.03f); }

static std::vector<ToneDecision> run(PeakTracker &t, const std::vector<FrameStats> &frames)
{
    std::vector<ToneDecision> out;
    for (const auto &f : frames)
        if (auto d = t.push(f))
            out.push_back(*d);
    while (auto d = t.flush())
        out.push_back(*d);
    return out;
}

static PeakTrackerParams memory_params(int memory_frames)
{
    PeakTrackerParams p;
    p.lookahead = 4;
    p.percentile = 99.5f;
    p.memory_frames = memory_frames;
    return p;
}

// A, B, A, B, B... 30 frames each: a conversation.
static std::vector<FrameStats> conversation(int shots)
{
    std::vector<FrameStats> v;
    uint64_t i = 0;
    for (int s = 0; s < shots; s++)
        for (int f = 0; f < 30; f++, i++)
            v.push_back(s % 2 ? shot_b(i) : shot_a(i));
    return v;
}

TEST(shot_memory_off_follows_every_shot)
{
    PeakTracker t(memory_params(0));
    auto out = run(t, conversation(4));
    CHECK(out.size() == 120);
    CHECK(out[90].scene_cut);
    CHECK(!out[90].shot_return);
    CHECK(out[100].target_peak_nits < 300.0f); // the face shot gets its own curve
    CHECK(out[100].scene_floor_nits == 0.0f);
}

TEST(shot_memory_keeps_the_conversation_together)
{
    PeakTracker t(memory_params(24 * 20));
    auto out = run(t, conversation(5));
    // The first B is new: nothing to remember yet.
    CHECK(out[30].scene_cut);
    CHECK(!out[30].shot_return);
    CHECK(out[45].target_peak_nits < 300.0f);
    // Back to A: recognised.
    CHECK(out[60].scene_cut && out[60].shot_return);
    // Back to B: recognised, and fitted to the conversation's peak (A's highlights)
    // from its first frame to its last, without relaxing toward the face's level.
    CHECK(out[90].scene_cut && out[90].shot_return);
    for (int i = 90; i < 120; i++)
        CHECK(out[size_t(i)].target_peak_nits > 1500.0f);
    CHECK(out[119].scene_floor_nits > 1500.0f);
    // A and B now get the same curve.
    CHECK_NEAR(out[100].target_peak_nits, out[75].target_peak_nits, 0.1 * out[75].target_peak_nits);
}

TEST(shot_memory_new_scene_starts_fresh)
{
    PeakTracker t(memory_params(24 * 20));
    auto frames = conversation(4);
    // Then a new place: an even, dim room with a blue cast.
    for (uint64_t i = 120; i < 160; i++)
        frames.push_back(shot_frame(i, 60, 60, 0, 0, -0.05f));
    auto out = run(t, frames);
    CHECK(out[120].scene_cut);
    CHECK(!out[120].shot_return);
    CHECK(out[120].scene_floor_nits == 0.0f);
    CHECK(out[130].target_peak_nits < 150.0f);
}

TEST(shot_memory_forgets_old_shots)
{
    PeakTracker t(memory_params(40)); // remember 40 frames only
    std::vector<FrameStats> v;
    uint64_t i = 0;
    for (; i < 30; i++) v.push_back(shot_a(i));
    for (; i < 130; i++) v.push_back(shot_b(i)); // 100 frames on B
    for (; i < 160; i++) v.push_back(shot_a(i));
    for (; i < 190; i++) v.push_back(shot_b(i));
    auto out = run(t, v);
    CHECK(out[130].scene_cut);
    CHECK(!out[130].shot_return); // A ended 100 frames ago
    CHECK(out[160].shot_return);  // B ended 30 frames ago
}

TEST(shot_memory_joins_only_shots_of_similar_brightness)
{
    // A room, something else for two seconds, the room again.
    auto there_and_back = [](float other) {
        PeakTrackerParams p = memory_params(24 * 20);
        p.target_strength = 50.0f;
        PeakTracker t(p);
        std::vector<FrameStats> v;
        for (uint64_t i = 0; i < 150; i++)
            v.push_back(i >= 50 && i < 100 ? shot_frame(i, other, other * 0.5f, other * 4, 0.1f)
                                           : shot_frame(i, 4, 20, 300, 0.03f));
        return run(t, v);
    };
    auto day = there_and_back(300); // outside: far brighter
    CHECK(day[60].scene_target_nits > 2.2f * day[49].scene_target_nits);
    CHECK(day[100].shot_return);
    for (size_t i = 100; i < 150; i++) {
        CHECK_NEAR(day[i].scene_target_nits, day[49].scene_target_nits, 2.0);
        CHECK_NEAR(day[i].target_peak_nits, day[49].target_peak_nits, 15.0); // shot levels come in 256 steps
    }
    auto lamp = there_and_back(45); // the other side of the room: somewhat brighter
    CHECK(lamp[60].scene_target_nits > 1.1f * lamp[49].scene_target_nits);
    CHECK(lamp[60].scene_target_nits < 2.0f * lamp[49].scene_target_nits);
    CHECK_NEAR(lamp[120].scene_target_nits, lamp[60].scene_target_nits, 0.12 * lamp[60].scene_target_nits);
}

TEST(shot_memory_ignores_black)
{
    PeakTracker t(memory_params(24 * 20));
    std::vector<FrameStats> v;
    uint64_t i = 0;
    for (; i < 30; i++) v.push_back(shot_frame(i, 0, 0, 0, 0));
    for (; i < 60; i++) v.push_back(shot_a(i));
    for (; i < 90; i++) v.push_back(shot_frame(i, 0, 0, 0, 0));
    auto out = run(t, v);
    for (const auto &d : out)
        CHECK(!d.shot_return);
}

TEST(shot_memory_a_flash_does_not_darken_the_shot_after_it)
{
    // Lightning: three frames 30x as bright. It is cut out as a shot of its
    // own, and the scene coming back must look as it did before.
    PeakTrackerParams p = memory_params(24 * 20);
    p.target_strength = 50.0f;
    PeakTracker t(p);
    std::vector<FrameStats> v;
    for (uint64_t i = 0; i < 160; i++) {
        const bool flash = i >= 60 && i < 63;
        v.push_back(synth(i, flash ? 180.0f : 6.0f, flash ? 1200.0f : 40.0f, 0.1f));
    }
    auto out = run(t, v);
    CHECK(out[60].scene_target_nits > 1.5f * out[59].scene_target_nits); // the flash itself is seen
    CHECK(out[63].shot_return);
    for (size_t i = 63; i < out.size(); i++) {
        CHECK_NEAR(out[i].scene_target_nits, out[59].scene_target_nits, 1.0);
        CHECK_NEAR(out[i].target_peak_nits, out[59].target_peak_nits, 1.0);
    }
}

// A daylight scene: bright sky above, mixed ground below; `dark` is the share
// of the width covered by a dark object, up to just under the sky.
static FrameStats street(uint64_t idx, float dark, float light = 1.0f)
{
    AnalysisImage im;
    im.width = 160;
    im.height = 68;
    im.rgba.assign(size_t(im.width) * im.height * 4, 0.0f);
    for (int y = 0; y < im.height; y++)
        for (int x = 0; x < im.width; x++) {
            float n = y < 24 ? 300.0f + x : 20.0f + float((x * 7 + y * 13) % 50) * 1.2f;
            if (y > 12 && x < dark * im.width)
                n = 0.5f;
            float *p = &im.rgba[(size_t(y) * im.width + x) * 4];
            p[0] = p[1] = p[2] = pq_from_nits(n * light);
        }
    FrameStats st = measure_frame(im);
    st.index = idx;
    return st;
}

TEST(steady_background_ignores_an_object_but_not_a_cut)
{
    std::vector<FrameStats> v;
    for (int i = 0; i < 170; i++) {
        // A dark car comes in over six frames, stays, and leaves; then a cut to
        // the same street at night.
        float in = std::clamp((i - 48) / 6.0f, 0.0f, 1.0f) * std::clamp((100 - i) / 6.0f, 0.0f, 1.0f);
        v.push_back(street(uint64_t(i), 0.5f * in, i < 140 ? 1.0f : 0.05f));
    }
    auto stops = [&](float hold, size_t a, size_t b) { // how far the target moves over [a, b)
        PeakTrackerParams p = memory_params(24 * 20);
        p.target_strength = 50.0f;
        p.target_hold_stops = hold;
        PeakTracker t(p);
        auto out = run(t, v);
        float lo = 1e9f, hi = 0;
        for (size_t i = a; i < b; i++) {
            lo = std::min(lo, out[i].scene_target_nits);
            hi = std::max(hi, out[i].scene_target_nits);
        }
        return std::log2(hi / lo);
    };
    CHECK(stops(0.0f, 30, 130) > 0.25f);  // off: the street brightens around the car
    CHECK(stops(0.5f, 30, 130) < 0.02f);  // on: it stays
    CHECK_NEAR(stops(0.5f, 139, 141), stops(0.0f, 139, 141), 0.05); // a cut still jumps at once
    CHECK(stops(0.5f, 139, 141) > 1.0f);
}
