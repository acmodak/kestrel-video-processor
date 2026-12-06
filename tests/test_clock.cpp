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
