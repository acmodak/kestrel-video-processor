// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/cadence.hpp"
#include "test.hpp"

#include <cmath>

using namespace kestrel;

TEST(cadence_24_to_120_is_five_even_steps)
{
    CadenceParams p;
    p.mode = InterpMode::Flow;
    double src = snap_frame_rate(23.976), hz = snap_frame_rate(119.88);
    auto steps = ideal_cadence(src, hz, 20, p);
    for (int k = 0; k < 20; k++) {
        int phase = k % 5;
        if (phase == 0) {
            CHECK(!steps[k].synthesize());
            CHECK(steps[k].a == k / 5);
        } else {
            CHECK(steps[k].synthesize());
            CHECK(steps[k].a == k / 5);
            CHECK(steps[k].b == k / 5 + 1);
            CHECK_NEAR(steps[k].t, phase * 0.2, 1e-4);
        }
    }
}

TEST(cadence_repeat_mode_never_synthesises)
{
    CadenceParams p;
    p.mode = InterpMode::Repeat;
    auto steps = ideal_cadence(24, 60, 30, p);
    for (auto &s : steps)
        CHECK(!s.synthesize());
}

TEST(cadence_strength_pulls_toward_nearest)
{
    CadenceParams p;
    p.mode = InterpMode::Flow;
    p.strength = 0.5f;
    auto steps = ideal_cadence(24, 120, 5, p);
    CHECK_NEAR(steps[1].t, 0.1, 1e-4); // 0.2 -> halfway to 0
    CHECK_NEAR(steps[4].t, 0.9, 1e-4); // 0.8 -> halfway to 1
}

TEST(choose_refresh_prefers_exact_multiples)
{
    std::vector<double> modes = {23.976, 24, 50, 59.94, 60, 100, 119.88, 120};
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 120, modes), 119.88, 1e-6);
    CHECK_NEAR(choose_refresh(24, 120, modes), 120, 1e-6);
    CHECK_NEAR(choose_refresh(25, 120, modes), 100, 1e-6);
    // Without interpolation film plays at its own rate, never with a 3:2 cadence.
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 0, modes), 23.976, 1e-6);
}

TEST(output_size_follows_the_source_unless_upscaling)
{
    // An LG 4K TV's sizes.
    const std::vector<OutputSize> tv = {{3840, 2160}, {4096, 2160}, {2560, 1440}, {1920, 1080},
                                        {1280, 720},  {720, 576},   {720, 480}};
    const OutputSize uhd{3840, 2160};
    // Upscaling on: the configured size, whatever the source.
    CHECK(choose_output_size(1920, 1080, uhd, true, tv) == uhd);
    CHECK(choose_output_size(720, 480, uhd, true, tv) == uhd);
    // Off: the source's own size...
    CHECK(choose_output_size(1920, 1080, uhd, false, tv) == (OutputSize{1920, 1080}));
    CHECK(choose_output_size(3840, 2160, uhd, false, tv) == uhd);
    CHECK(choose_output_size(1280, 720, uhd, false, tv) == (OutputSize{1280, 720}));
    CHECK(choose_output_size(720, 576, uhd, false, tv) == (OutputSize{720, 576}));
    // ...or the smallest mode that holds it (cropped scope remux, odd sizes).
    CHECK(choose_output_size(1920, 800, uhd, false, tv) == (OutputSize{1920, 1080}));
    CHECK(choose_output_size(1440, 1080, uhd, false, tv) == (OutputSize{1920, 1080}));
    CHECK(choose_output_size(3840, 1600, uhd, false, tv) == uhd);
    // Never above the configured size (4096 wide is a mode, but not chosen).
    CHECK(choose_output_size(4096, 2160, uhd, false, tv) == uhd);
    CHECK(choose_output_size(3840, 2160, OutputSize{1920, 1080}, false, tv) == (OutputSize{1920, 1080}));
    // Unknown source size (idle, capture without a signal), or no mode list.
    CHECK(choose_output_size(0, 0, uhd, false, tv) == uhd);
    CHECK(choose_output_size(1920, 1080, uhd, false, {}) == uhd);
}

TEST(choose_refresh_half_steps_when_interpolating)
{
    // 4K over HDMI 2.0 (GTX 1070 + LG): nothing above 60 Hz.
    std::vector<double> modes = {23.976, 24, 25, 29.97, 30, 50, 59.94, 60};
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 120, modes), 59.94, 1e-6); // 2.5x, not 1:1
    CHECK_NEAR(choose_refresh(24, 120, modes), 60, 1e-6);
    CHECK_NEAR(choose_refresh(30000.0 / 1001, 120, modes), 59.94, 1e-6); // whole 2x still
    CHECK_NEAR(choose_refresh(25, 120, modes), 50, 1e-6);
    // Without interpolation: 1:1.
    CHECK_NEAR(choose_refresh(24, 0, {23.976, 24, 59.94}), 24, 1e-6);
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 0, modes), 23.976, 1e-6);
    // A whole multiple as close to the target is preferred to a half step.
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 60, {23.976, 47.952, 59.94}), 59.94, 1e-6);
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 48, {23.976, 47.952, 59.94}), 47.952, 1e-6);
}

TEST(choose_refresh_any_standard_rate_when_interpolating)
{
    // An LG 4K monitor that offers 60.000 but not 59.94 at 4K.
    std::vector<double> lg = {23.976, 24, 25, 29.97, 30, 50, 60};
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 64, lg), 60, 1e-6);
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 120, lg), 60, 1e-6);
    CHECK_NEAR(choose_refresh(25, 64, lg), 50, 1e-6); // whole 2x, nearly as close
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 0, lg), 23.976, 1e-6); // no interpolation: 1:1
    // Odd rates are never chosen, even nearest the target.
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 64, {23.976, 56, 64}), 23.976, 1e-6);
    // Less than 2x the source isn't worth it (30 -> 50).
    CHECK_NEAR(choose_refresh(30, 64, {30, 50}), 30, 1e-6);
    // A rate a hair off a multiple is a clock mismatch, not a target.
    CHECK_NEAR(choose_refresh(24, 120, {119.88, 60}), 60, 1e-6);
    // Same distance: the half step (same clock) beats the other clock.
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 60, {59.94, 60}), 59.94, 1e-6);
    CHECK(standard_rate(59.94) && standard_rate(119.88) && standard_rate(23.976) && standard_rate(144));
    CHECK(!standard_rate(56) && !standard_rate(64) && !standard_rate(75.5));
}

TEST(phase_lock_puts_real_frames_on_refreshes)
{
    CHECK(cadence_points(24000.0 / 1001, 60000.0 / 1001) == 5);
    CHECK(cadence_points(24, 120) == 5 && cadence_points(30000.0 / 1001, 60000.0 / 1001) == 2);
    CHECK(cadence_points(24000.0 / 1001, 60) == 0); // drifts; nothing to lock
    // 23.976 fps, MKV millisecond timestamps; refreshes at 59.94 Hz starting
    // 0.15 of a frame late (what kestrel2 showed).
    const double fps = 24000.0 / 1001, hz = 60000.0 / 1001;
    std::vector<double> ft;
    std::vector<int64_t> idx;
    for (int i = 0; i < 200; i++) {
        ft.push_back(std::round(i / fps * 1000.0) / 1000.0);
        idx.push_back(i);
    }
    CadenceParams cp;
    cp.mode = InterpMode::Flow;
    double off = 0;
    int real = 0, n = 0;
    float worst = 0;
    for (int k = 0; k < 400; k++) {
        const double t = 1.0 + (0.15 + k * fps / hz) / fps;
        const double grid = 1.0 / (fps * 5);
        off = track_phase(off, phase_residual(t, ft, 5), grid);
        CHECK(std::fabs(off) <= 0.5 * grid + 1e-9);
        CadenceStep s = plan_step(t + off, ft, idx, cp);
        if (k < 60)
            continue; // settling (~1 s)
        n++;
        if (!s.synthesize())
            real++;
        else
            worst = std::max(worst, std::fabs(s.t * 5 - std::round(s.t * 5)));
    }
    CHECK(real == n / 5);  // one refresh in five is a real frame
    CHECK(worst < 0.05f);  // the others sit on 0.2, 0.4, 0.6, 0.8
    CHECK(phase_residual(0.5, {}, 5) == 0 && phase_residual(5.0, ft, 0) == 0);
}

TEST(phase_lock_takes_out_small_offsets_and_follows_drift)
{
    // The box: +0.025 of a frame left many "real" frames at t ~ 0.03.
    const double fps = 24000.0 / 1001, hz = 60000.0 / 1001, grid = 1.0 / (fps * 5);
    std::vector<double> ft;
    std::vector<int64_t> idx;
    for (int i = 0; i < 2000; i++) {
        ft.push_back(i / fps);
        idx.push_back(i);
    }
    CadenceParams cp;
    cp.mode = InterpMode::Flow;
    for (double start : {0.025, 0.099, -0.099}) {
        double off = 0;
        int real = 0, n = 0;
        for (int k = 0; k < 600; k++) {
            const double t = 1.0 + (start + k * fps / hz) / fps;
            off = track_phase(off, phase_residual(t, ft, 5), grid);
            if (k < 60)
                continue;
            n++;
            real += !plan_step(t + off, ft, idx, cp).synthesize();
        }
        CHECK(real == n / 5);
    }
    // A slow drift (display clock 50 ppm fast) is followed: still 1 in 5, no jumps.
    double off = 0, prev = 0;
    int real = 0, n = 0;
    float worst = 0;
    for (int k = 0; k < 3000; k++) {
        const double t = 1.0 + (0.02 + k * fps / hz) / fps * (1.0 + 50e-6 * k / 3000.0 * 40);
        prev = off;
        off = track_phase(off, phase_residual(t, ft, 5), grid);
        if (k < 60)
            continue;
        CHECK(std::fabs(off - prev) < 0.1 * grid || std::fabs(std::fabs(off - prev) - grid) < 0.1 * grid);
        CadenceStep s = plan_step(t + off, ft, idx, cp);
        n++;
        if (!s.synthesize())
            real++;
        else
            worst = std::max(worst, std::fabs(s.t * 5 - std::round(s.t * 5)));
    }
    CHECK(std::abs(real - n / 5) <= 3);
    CHECK(worst < 0.1f);
    CHECK(track_phase(0.4, 0.0, 1.0) > 0.3 && track_phase(0.45, -0.45, 1.0) > 0.45); // wraps the short way
}

TEST(choose_refresh_without_mode_list)
{
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 0, {}), 24000.0 / 1001, 1e-9);
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 120, {}), 5 * 24000.0 / 1001, 1e-9);
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 59.94, {}), 60000.0 / 1001, 1e-3); // a half step when asked for
}

TEST(snap_rates)
{
    CHECK_NEAR(snap_frame_rate(23.976), 24000.0 / 1001, 1e-9);
    CHECK_NEAR(snap_frame_rate(59.94), 60000.0 / 1001, 1e-9);
    CHECK_NEAR(snap_frame_rate(25.0), 25.0, 1e-9);
}

TEST(cadence_millisecond_timestamps_neither_skip_nor_repeat)
{
    // MKV-style rounded timestamps for 23.976 fps, shown at 23.976 Hz (and 119.88 Hz).
    std::vector<double> ft;
    std::vector<int64_t> idx;
    for (int i = 0; i < 200; i++) {
        ft.push_back(std::round(i * 1001.0 / 24000.0 * 1000.0) / 1000.0);
        idx.push_back(i);
    }
    for (int mult : {1, 5}) {
        CadenceParams p;
        p.mode = mult == 1 ? InterpMode::Repeat : InterpMode::Flow;
        double hz = 24000.0 / 1001.0 * mult;
        int64_t last = -1;
        int skips = 0, repeats = 0;
        for (int k = 0; k < 150 * mult; k++) {
            CadenceStep s = plan_step(k / hz, ft, idx, p);
            if (s.synthesize())
                continue;
            if (last >= 0 && s.a == last) repeats++;
            if (last >= 0 && s.a > last + 1) skips++;
            last = s.a;
        }
        CHECK(skips == 0);
        CHECK(repeats == 0);
    }
}

// Motion-adaptive smoothness re-plans a full-strength step: it must land where
// planning at that strength directly would.
TEST(cadence_with_strength_matches_planning_at_that_strength)
{
    CadenceParams full;
    full.mode = InterpMode::Flow;
    for (float s : {0.0f, 0.1f, 0.35f, 0.5f, 0.8f, 1.0f}) {
        CadenceParams p = full;
        p.strength = s;
        auto direct = ideal_cadence(24, 120, 40, p);
        auto raw = ideal_cadence(24, 120, 40, full);
        for (size_t k = 0; k < raw.size(); k++) {
            CadenceStep re = with_strength(raw[k], s);
            CHECK(re.a == direct[k].a);
            CHECK(re.b == direct[k].b);
            CHECK_NEAR(re.t, direct[k].t, 1e-6);
        }
    }
}

TEST(cadence_with_strength_zero_shows_real_frames)
{
    CadenceParams full;
    full.mode = InterpMode::Flow;
    for (auto &st : ideal_cadence(24, 120, 20, full)) {
        CadenceStep re = with_strength(st, 0.0f);
        CHECK(!re.synthesize());
        CHECK(re.a == re.b);
    }
}

TEST(adapt_factor_ramps_with_speed)
{
    // Off: always full.
    CHECK_NEAR(adapt_factor(0.0f, 0.0f), 1.0, 1e-6);
    // Crossing the screen in 8 s = 0.125 widths/s gives full smoothness...
    CHECK_NEAR(adapt_factor(0.125f, 8.0f), 1.0, 1e-6);
    CHECK_NEAR(adapt_factor(0.5f, 8.0f), 1.0, 1e-6);
    // ...a quarter of that speed or slower, none...
    CHECK_NEAR(adapt_factor(0.03125f, 8.0f), 0.0, 1e-6);
    CHECK_NEAR(adapt_factor(0.0f, 8.0f), 0.0, 1e-6);
    // ...and it rises smoothly in between.
    float lo = adapt_factor(0.05f, 8.0f), mid = adapt_factor(0.078125f, 8.0f), hi = adapt_factor(0.11f, 8.0f);
    CHECK(lo > 0 && lo < mid && mid < hi && hi < 1);
    CHECK_NEAR(mid, 0.5, 1e-5);
}

TEST(ramp_factor_starts_before_and_ends_after)
{
    // A pan starts two pairs ahead: smoothing already partly on.
    CHECK_NEAR(ramp_factor({0, 0, 0, 0, 0, 1, 1}, 3), 0.5, 1e-6);
    // Inside the pan: full.
    CHECK_NEAR(ramp_factor({1, 1, 1, 1, 1, 1, 1}, 3), 1.0, 1e-6);
    // The pan ended three pairs ago: a quarter left.
    CHECK_NEAR(ramp_factor({1, 0, 0, 0, 0, 0, 0}, 3), 0.25, 1e-6);
    // Unknown pairs (unmeasured or across a cut) count for nothing.
    CHECK_NEAR(ramp_factor({-1, -1, -1, 0.2f, -1, -1, -1}, 3), 0.2, 1e-6);
    CHECK_NEAR(ramp_factor({-1, -1, -1, -1, -1, -1, -1}, 3), 0.0, 1e-6);
}

TEST(snap_keeps_24_000_and_23_976_apart)
{
    // They differ by 0.1 %: a 24.000 fps film must not be treated as 23.976.
    CHECK_NEAR(snap_frame_rate(24.0), 24.0, 1e-9);
    CHECK_NEAR(snap_frame_rate(24000.0 / 1001), 24000.0 / 1001, 1e-9);
    CHECK_NEAR(snap_frame_rate(23.98), 24000.0 / 1001, 1e-9); // a container's rounding
    CHECK_NEAR(snap_frame_rate(29.97), 30000.0 / 1001, 1e-9);
    CHECK_NEAR(snap_frame_rate(30.0), 30.0, 1e-9);
}

TEST(rate_slips_only_for_near_misses)
{
    CHECK(rate_slips(24.0, 24000.0 / 1001));          // 24.000 film on a 23.976 Hz screen
    CHECK(rate_slips(24000.0 / 1001, 24.0));
    CHECK(rate_slips(24.0, 2 * 24000.0 / 1001));      // near 2:1
    CHECK(rate_slips(24000.0 / 1001, 24000.0 / 1001));  // 1:1: nothing to make, even exact
    CHECK(rate_slips(25.0, 25.0));
    CHECK(!rate_slips(24000.0 / 1001, 120000.0 / 1001)); // exact 5:1
    CHECK(!rate_slips(24000.0 / 1001, 60000.0 / 1001));  // 2.5:1 is real cadence work
    CHECK(!rate_slips(25.0, 24.0));                   // 4 %: interpolation's job
    CHECK(!rate_slips(0, 60));
}

TEST(shot_latch_turns_a_shot_to_film_and_holds_it)
{
    using V = ShotLatch::Verdict;
    ShotLatch l;
    const float fail = 0.50f;
    // Ordinary motion stays smooth.
    CHECK(l.feed(false, 0.20f, fail) == V::Smooth);
    CHECK(l.feed(false, 0.44f, fail) == V::Smooth);
    // Within 5 points of the limit, and the next pair not clearly fine: film from here on.
    CHECK(l.feed(false, 0.47f, fail) == V::Film);
    CHECK(l.feed(false, 0.40f, fail) == V::Film);
    // Straddling the limit doesn't flick back.
    CHECK(l.feed(false, 0.38f, fail) == V::Film);
    CHECK(l.feed(false, 0.48f, fail) == V::Film);
    // Nor does a lone bad pair inside a film shot count as a cut.
    CHECK(l.feed(false, 0.20f, fail) == V::Film);
    // Only a long run clearly below the limit lets go, and a borderline pair restarts it.
    for (int i = 0; i < ShotLatch::release_pairs - 2; i++)
        CHECK(l.feed(false, 0.20f, fail) == V::Film);
    CHECK(l.feed(false, 0.40f, fail) == V::Film);
    for (int i = 0; i < ShotLatch::release_pairs - 1; i++)
        CHECK(l.feed(false, 0.20f, fail) == V::Film);
    CHECK(l.feed(false, 0.20f, fail) == V::Smooth);
    // Two bad pairs in a row: film.
    CHECK(l.feed(false, 0.60f, fail) == V::Film);
    CHECK(l.feed(false, 0.60f, fail) == V::Film);
    // A cut starts the next shot smooth.
    CHECK(l.feed(true, 0.10f, fail) == V::Smooth);
    // ...unless it starts bad and stays bad. A broken measurement counts as bad.
    CHECK(l.feed(true, 0.70f, fail) == V::Film);
    CHECK(l.feed(false, std::nanf(""), fail) == V::Film);
    CHECK(l.film);
    // 100 %: off.
    CHECK(l.feed(false, 0.99f, 1.0f) == V::Smooth);
}

TEST(shot_latch_takes_a_lone_bad_pair_for_a_cut)
{
    using V = ShotLatch::Verdict;
    ShotLatch l;
    const float fail = 0.50f;
    bool prev_cut = true;
    CHECK(l.feed(false, 0.03f, fail, &prev_cut) == V::Smooth);
    CHECK(!prev_cut);
    // Motion across a cut the brightness check missed: bad for one pair...
    CHECK(l.feed(false, 0.53f, fail, &prev_cut) == V::Film);
    CHECK(!prev_cut);
    // ...then fine at once: that pair was a cut, and the new shot stays smooth.
    CHECK(l.feed(false, 0.00f, fail, &prev_cut) == V::Smooth);
    CHECK(prev_cut);
    for (int i = 0; i < 10; i++)
        CHECK(l.feed(false, 0.02f, fail, &prev_cut) == V::Smooth);
    CHECK(!prev_cut);
    // A bad pair followed by a borderline one is hard motion, not a cut.
    CHECK(l.feed(false, 0.47f, fail, &prev_cut) == V::Film);
    CHECK(l.feed(false, 0.41f, fail, &prev_cut) == V::Film);
    CHECK(!prev_cut);
    CHECK(l.film);
}

TEST(shot_latch_shows_mismatched_pairs_as_real_frames_without_film)
{
    using V = ShotLatch::Verdict;
    ShotLatch l;
    const float fail = 0.50f;
    bool prev_cut = false;
    CHECK(l.feed(false, 0.20f, fail, &prev_cut, 0.95f) == V::Smooth);
    // Street scene on a traced film: a brightness cut, then two pairs whose
    // frames don't match (0.21, 0.16) though their motion checks out. Each is a
    // cut: real frames, and neither starts film...
    CHECK(l.feed(false, 0.44f, fail, &prev_cut, 0.21f) == V::Cut);
    CHECK(!prev_cut);
    CHECK(l.feed(false, 0.33f, fail, &prev_cut, 0.16f) == V::Cut);
    CHECK(!l.film);
    // ...so the shot after them stays smooth.
    CHECK(l.feed(false, 0.32f, fail, &prev_cut, 0.60f) == V::Smooth);
    for (int i = 0; i < 10; i++)
        CHECK(l.feed(false, 0.30f, fail, &prev_cut, 0.80f) == V::Smooth);
    CHECK(!l.film);
    // Three in a row doesn't start film either.
    for (int i = 0; i < 3; i++)
        CHECK(l.feed(false, 0.10f, fail, &prev_cut, 0.05f) == V::Cut);
    CHECK(l.feed(false, 0.10f, fail, &prev_cut, 0.90f) == V::Smooth);
    CHECK(!l.film);
    // A bad pair keeps today's rule whatever its match: film until the next tells.
    CHECK(l.feed(false, 0.53f, fail, &prev_cut, 0.10f) == V::Film);
    // A lone bad pair then a clear but mismatched one: the bad pair was a cut,
    // and this one is shown as real frames too; the shot stays smooth.
    CHECK(l.feed(false, 0.02f, fail, &prev_cut, 0.20f) == V::Cut);
    CHECK(prev_cut);
    CHECK(!l.film);
    CHECK(l.feed(false, 0.02f, fail, &prev_cut, 0.95f) == V::Smooth);
}

TEST(shot_latch_low_match_changes_nothing_in_a_film_shot)
{
    using V = ShotLatch::Verdict;
    ShotLatch l;
    const float fail = 0.50f;
    CHECK(l.feed(false, 0.47f, fail, nullptr, 0.90f) == V::Film);
    CHECK(l.feed(false, 0.40f, fail, nullptr, 0.90f) == V::Film);
    CHECK(l.film);
    // Film stays film, never Cut, and the release count isn't disturbed.
    CHECK(l.feed(false, 0.20f, fail, nullptr, 0.10f) == V::Film);
    for (int i = 0; i < ShotLatch::release_pairs - 2; i++)
        CHECK(l.feed(false, 0.20f, fail, nullptr, i % 2 ? 0.10f : 0.90f) == V::Film);
    CHECK(l.feed(false, 0.20f, fail, nullptr, 0.90f) == V::Smooth);
    CHECK(!l.film);
}

TEST(shot_latch_unknown_match_never_counts_as_low)
{
    using V = ShotLatch::Verdict;
    ShotLatch l;
    const float fail = 0.50f;
    CHECK(l.feed(false, 0.20f, fail, nullptr, std::nanf("")) == V::Smooth);
    CHECK(l.feed(false, 0.20f, fail) == V::Smooth); // no match given
    CHECK(l.feed(false, 0.20f, fail, nullptr, std::numeric_limits<float>::infinity()) == V::Smooth);
    CHECK(!l.film);
    // Off (100 %): nothing, low match included.
    CHECK(l.feed(false, 0.20f, 1.0f, nullptr, 0.05f) == V::Smooth);
}

TEST(shot_latch_keeps_a_real_fast_pan_smooth)
{
    using V = ShotLatch::Verdict;
    // Street scene on a traced film: 38 pairs in a row
    // at 1.5-2.9 (speed), {inconsistent, match} as measured.
    const float pan[][2] = {
        {0.13f, 0.89f}, {0.14f, 0.88f}, {0.15f, 0.87f}, {0.16f, 0.88f}, {0.15f, 0.89f}, {0.22f, 0.90f},
        {0.21f, 0.89f}, {0.19f, 0.87f}, {0.22f, 0.85f}, {0.24f, 0.81f}, {0.26f, 0.77f}, {0.25f, 0.78f},
        {0.21f, 0.78f}, {0.23f, 0.82f}, {0.26f, 0.85f}, {0.21f, 0.86f}, {0.18f, 0.92f}, {0.18f, 0.93f},
        {0.22f, 0.96f}, {0.20f, 0.96f}, {0.27f, 0.95f}, {0.26f, 0.94f}, {0.28f, 0.93f}, {0.31f, 0.89f},
        {0.29f, 0.86f}, {0.29f, 0.80f}, {0.29f, 0.76f}, {0.31f, 0.74f}, {0.31f, 0.74f}, {0.31f, 0.75f},
        {0.38f, 0.76f}, {0.30f, 0.75f}, {0.32f, 0.82f}, {0.34f, 0.78f}, {0.40f, 0.73f}, {0.35f, 0.61f},
        {0.25f, 0.64f}, {0.34f, 0.61f},
        // and the lowest-matching fast pairs seen (speed 1.8 and 1.5)
        {0.44f, 0.53f}, {0.37f, 0.58f},
    };
    ShotLatch l;
    for (const auto &p : pan)
        CHECK(l.feed(false, p[0], 0.50f, nullptr, p[1]) == V::Smooth);
    CHECK(!l.film);
}

TEST(speed_latch_decides_at_each_cut)
{
    SpeedLatch l;
    const float on = 0.125f;
    CHECK(l.feed(true, {0.3f, 0.3f, 0.2f, 0.3f}, on));
    CHECK(l.feed(false, {0.02f, 0.3f}, on)); // one slow pair changes nothing
    CHECK(!l.feed(true, {0.02f, 0.01f, 0.02f, 0.02f}, on)); // the next shot is slow
    // One odd pair at the start doesn't decide; an unmeasured one doesn't count.
    CHECK(!l.feed(true, {0.9f, 0.01f, 0.02f, 0.02f}, on));
    CHECK(l.feed(true, {std::nanf(""), 0.3f, 0.3f}, on));
    // Nothing measured yet: stays as it was, and decides with the first speed.
    CHECK(l.feed(true, {std::nanf("")}, on));
    CHECK(!l.known);
    CHECK(!l.feed(false, {0.01f}, on));
}

TEST(speed_latch_changes_within_a_shot_only_when_it_lasts)
{
    SpeedLatch l;
    const float on = 0.125f;
    CHECK(!l.feed(true, {0.01f, 0.01f}, on));
    CHECK(!l.feed(false, {0.5f, 0.01f}, on)); // a lone fast pair
    CHECK(!l.feed(false, {0.10f, 0.12f}, on)); // near the limit, not over it
    CHECK(!l.feed(false, {0.5f}, on)); // the next pair isn't known yet
    CHECK(l.feed(false, {0.2f, 0.2f}, on)); // it speeds up
    // Speeds between the limits, and unmeasured pairs, keep it smooth.
    for (int i = 0; i < 100; i++)
        CHECK(l.feed(false, {i % 3 ? 0.07f : std::nanf(""), 0.07f}, on));
    // Slow for a second: film. A faster pair starts the count again.
    for (int i = 0; i < SpeedLatch::release_pairs - 1; i++)
        CHECK(l.feed(false, {0.01f, 0.01f}, on));
    CHECK(l.feed(false, {0.07f, 0.01f}, on));
    for (int i = 0; i < SpeedLatch::release_pairs - 1; i++)
        CHECK(l.feed(false, {0.01f, 0.01f}, on));
    CHECK(!l.feed(false, {0.01f, 0.01f}, on));
}

// The 12 Hz part (3:2 beat) of the distance from even motion at 24 -> 60.
static double beat_12hz(const std::vector<CadenceStep> &v)
{
    double re = 0, im = 0;
    for (int k = 0; k < 30; k++) {
        const double x = v[size_t(k)].a + (v[size_t(k)].synthesize() ? v[size_t(k)].t : 0) - k * 0.4;
        re += x * std::cos(2 * M_PI * k / 5);
        im += x * std::sin(2 * M_PI * k / 5);
    }
    return 2 * std::hypot(re, im) / 30;
}

TEST(even_rhythm_leaves_no_3_2_beat_at_reduced_strength)
{
    CadenceParams p;
    p.mode = InterpMode::Flow;
    for (float s : {0.9f, 0.8f, 0.65f, 0.5f, 0.4f, 0.1f}) {
        p.strength = s;
        p.even = false;
        const double before = beat_12hz(ideal_cadence(24, 60, 30, p));
        p.even = true;
        const auto v = ideal_cadence(24, 60, 30, p);
        CHECK_NEAR(before, 0.21 * (1 - s), 0.03);
        CHECK(beat_12hz(v) < 0.025); // what is left comes from showing film frames as they are
        double last = -1;
        for (const auto &c : v) { // never backwards
            const double x = c.a + (c.synthesize() ? c.t : 0);
            CHECK(x >= last);
            last = x;
        }
    }
    p.strength = 0.5f;
    CHECK(beat_12hz(ideal_cadence(24, 60, 30, p)) < 1e-4);
    p.strength = 0.4f; // 3 of 5 are film frames
    int real = 0;
    for (const auto &c : ideal_cadence(24, 60, 10, p))
        real += !c.synthesize();
    CHECK(real == 6);
}

TEST(even_rhythm_is_steady_with_times_rounded_to_milliseconds)
{
    std::vector<double> ft;
    std::vector<int64_t> idx;
    for (int i = 0; i < 202; i++) {
        ft.push_back(std::round(i * 1001.0 / 24.0) / 1000.0);
        idx.push_back(i);
    }
    CadenceParams p;
    p.mode = InterpMode::Flow;
    p.even = true;
    for (float s : {0.3f, 0.4f, 0.5f, 0.6f}) {
        p.strength = s;
        for (int k = 5; k < 495; k++) {
            const bool film = !plan_step(k * 1001.0 / 60000.0, ft, idx, p).synthesize();
            const int at = k % 5; // positions 0, 0.4, 0.8, 0.2, 0.6
            CHECK(film == (at == 0 || (s <= 0.4f && (at == 2 || at == 3))));
        }
    }
}

TEST(even_rhythm_changes_nothing_at_full_or_no_strength)
{
    CadenceParams p, e;
    p.mode = e.mode = InterpMode::Flow;
    e.even = true;
    for (float s : {1.0f, 0.0f}) {
        p.strength = e.strength = s;
        const auto a = ideal_cadence(24, 60, 40, p), b = ideal_cadence(24, 60, 40, e);
        for (size_t k = 0; k < a.size(); k++)
            CHECK(a[k].a == b[k].a && a[k].b == b[k].b && a[k].t == b[k].t);
    }
    CHECK(uneven_ratio(24, 60) && uneven_ratio(24000.0 / 1001, 60) && uneven_ratio(25, 60));
    CHECK(!uneven_ratio(24, 48) && !uneven_ratio(24, 120) && !uneven_ratio(24000.0 / 1001, 120));
    CHECK(!uneven_ratio(30, 50) && !uneven_ratio(0, 60));
}

TEST(film_share_gives_every_film_frame_the_same_time)
{
    for (double hz : {60.0, 50.0, 144.0 * 24 / 25}) {
        const double step = 24 / hz;
        std::vector<double> shown(40, 0.0);
        for (int k = 0; k * step < 30; k++) {
            const double x = k * step + 1e-6;
            const int a = int(x);
            const float w = film_share(float(x - a), step);
            shown[size_t(a)] += 1 - w;
            shown[size_t(a) + 1] += w;
        }
        for (int i = 2; i < 28; i++)
            CHECK_NEAR(shown[size_t(i)], 1 / step, 1e-3);
    }
    CHECK_NEAR(film_share(0.4f, 0.4), 0.25, 1e-5);
    CHECK_NEAR(film_share(0.6f, 0.4), 0.75, 1e-5);
    CHECK(film_share(0.2f, 0.4) == 0 && film_share(0.8f, 0.4) == 1);
}

TEST(distrust_ramp_spreads_to_neighbours)
{
    // All good: full strength.
    CHECK_NEAR(distrust_ramp({1, 1, 1, 1, 1}, 2), 1.0, 1e-6);
    // A bad pair next door pulls this one down to a third.
    CHECK_NEAR(distrust_ramp({1, 0, 1, 1, 1}, 2), 1.0 / 3, 1e-6);
    // Two away: two thirds.
    CHECK_NEAR(distrust_ramp({0, 1, 1, 1, 1}, 2), 2.0 / 3, 1e-6);
    // Two film pairs close by keep this one low.
    CHECK(distrust_ramp({0, 1, 0, 1, 0}, 2) < 0.34f);
    CHECK(distrust_ramp({1, 0, 1, 0, 1}, 2) < 0.34f);
    // Unknown pairs count for nothing.
    CHECK_NEAR(distrust_ramp({-1, -1, 1, -1, -1}, 2), 1.0, 1e-6);
    CHECK_NEAR(distrust_ramp({-1, -1, -1, -1, -1}, 2), 1.0, 1e-6);
}
