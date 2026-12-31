// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/clock_sync.hpp"
#include "test.hpp"

using namespace kestrel;

TEST(clock_virtual_steps_one_refresh)
{
    ClockSync c;
    c.reset(ClockMode::Virtual, 10.0, 0.0, 120.0);
    CHECK_NEAR(c.source_time(0), 10.0, 1e-12);
    for (int i = 0; i < 120; i++)
        c.advance_frame();
    CHECK_NEAR(c.source_time(0), 11.0, 1e-9);
}

TEST(clock_audio_holds_until_started)
{
    ClockSync c;
    c.reset(ClockMode::Audio, 0.0, 0.0, 120.0);
    CHECK_NEAR(c.source_time(5.0, -1), 0.0, 1e-12);
    CHECK_NEAR(c.source_time(5.0, 2.5), 2.5, 1e-12);
}

TEST(clock_live_follows_a_fast_source_without_buffer_creep)
{
    // Source runs 100 ppm fast relative to the local clock: frames arrive
    // slightly sooner than their pts suggests.
    ClockSync c;
    const double latency = 0.1;
    c.reset(ClockMode::Live, 0.0, 0.0, 120.0, latency);
    const double ratio = 1.0 + 100e-6;
    double now = 0;
    for (int i = 0; i < 24 * 600; i++) { // ten minutes of 24p
        double pts = i / 24.0;
        now = 1.0 + pts / ratio + ((i * 7) % 5) * 0.0004; // + jitter
        c.observe_arrival(pts, now);
    }
    // The shown source time stays `latency` behind the newest frame, i.e. the
    // buffer depth did not creep even though 60 ms of drift accumulated.
    double newest = (24 * 600 - 1) / 24.0;
    CHECK_NEAR(newest - c.source_time(now), latency, 0.005);
    CHECK_NEAR(c.status().drift_ppm, -100.0, 15.0);
}

TEST(clock_pause_freezes_and_resume_continues)
{
    ClockSync c;
    c.reset(ClockMode::Wall, 100.0, 0.0, 24.0);
    CHECK_NEAR(c.source_time(2.0), 102.0, 1e-9);
    c.pause(2.0);
    CHECK_NEAR(c.source_time(9.0), 102.0, 1e-9); // frozen while paused
    c.resume(9.0);
    CHECK_NEAR(c.source_time(10.0), 103.0, 1e-9); // continues, no jump
}

// ---- refresh clock ------------------------------------------------------------

TEST(refresh_clock_removes_loop_jitter)
{
    // The loop wakes up to ±1 ms off the refresh; frame times must not follow.
    const double P = 1.0 / 120;
    RefreshClock rc;
    uint32_t seed = 1;
    double worst_step = 0, prev = 0;
    for (int k = 0; k < 2000; k++) {
        seed = seed * 1664525u + 1013904223u;
        const double jitter = ((seed >> 8) / double(1 << 24) - 0.5) * 0.002;
        const double t = rc.next(10.0 + k * P + jitter, P);
        if (k > 200)
            worst_step = std::max(worst_step, std::fabs((t - prev) - P));
        prev = t;
    }
    CHECK(worst_step < 0.0001); // < 0.1 ms, against 1 ms of loop jitter
    CHECK(rc.late() == 0);
}

TEST(refresh_clock_follows_a_drifting_reference)
{
    // An audio clock 0.1 % fast: the frames keep up, within a fraction of a refresh.
    const double P = 1.0 / 120;
    RefreshClock rc;
    double t = 0, ref = 0;
    for (int k = 0; k < 12000; k++) {
        ref = 5.0 + k * P * 1.001;
        t = rc.next(ref, P);
    }
    CHECK(std::fabs(ref - t) < 0.1 * P);
    CHECK(rc.late() == 0);
}

TEST(refresh_clock_counts_a_missed_refresh_and_catches_up)
{
    const double P = 1.0 / 120;
    RefreshClock rc;
    double lag = 0;
    for (int k = 0; k < 400; k++) {
        const double ref = k * P + (k >= 100 ? P : 0.0); // from frame 100 the display is one refresh later
        const double t = rc.next(ref, P);
        lag = ref - t;
    }
    CHECK(rc.late() == 1);
    CHECK(std::fabs(lag) < 0.01 * P); // caught up smoothly, no skip
}

TEST(refresh_clock_catches_up_at_once_in_game_mode)
{
    const double P = 1.0 / 60;
    RefreshClock rc;
    for (int k = 0; k < 100; k++)
        rc.next(k * P, P, true);
    const double ref = 101 * P; // one refresh missed
    CHECK_NEAR(rc.next(ref, P, true), ref, 1e-9);
    CHECK(rc.late() == 1);
    CHECK_NEAR(rc.next(ref + P, P, true), ref + P, 1e-9);
    CHECK(rc.late() == 1);
}

TEST(refresh_clock_reports_how_far_behind_the_last_refresh_was)
{
    const double P = 1.0 / 60;
    RefreshClock rc;
    rc.next(0.0, P);
    CHECK_NEAR(rc.last_error(), 0.0, 1e-9);
    for (int k = 1; k < 20; k++)
        rc.next(k * P, P);
    CHECK_NEAR(rc.last_error(), 0.0, 1e-6);
    const int64_t before = rc.late();
    rc.next(21 * P, P); // the display skipped a refresh: one behind
    CHECK_NEAR(rc.last_error(), 1.0, 1e-6);
    CHECK(rc.late() == before + 1);
}

TEST(refresh_clock_jumps_on_a_seek)
{
    const double P = 1.0 / 60;
    RefreshClock rc;
    for (int k = 0; k < 50; k++)
        rc.next(k * P, P);
    const double t = rc.next(100.0, P); // seek
    CHECK_NEAR(t, 100.0, 1e-9);
    CHECK(rc.late() == 0);
}
