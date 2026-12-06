// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/cadence.hpp"
#include "test.hpp"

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

TEST(snap_rates)
{
    CHECK_NEAR(snap_frame_rate(23.976), 24000.0 / 1001, 1e-9);
    CHECK_NEAR(snap_frame_rate(59.94), 60000.0 / 1001, 1e-9);
    CHECK_NEAR(snap_frame_rate(25.0), 25.0, 1e-9);
}
