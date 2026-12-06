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

TEST(choose_refresh_without_mode_list)
{
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 0, {}), 24000.0 / 1001, 1e-9);
    CHECK_NEAR(choose_refresh(24000.0 / 1001, 120, {}), 5 * 24000.0 / 1001, 1e-9);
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
