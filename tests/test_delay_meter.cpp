// SPDX-License-Identifier: GPL-3.0-or-later
// The delay from the source to the display: parts that add up, pictures made
// between two frames, averages, the longest, and nothing when nothing is new.
#include "core/delay_meter.hpp"
#include "test.hpp"

using namespace kestrel;

TEST(delay_parts_add_up)
{
    const FrameTimes f{10.0, 10.003, 10.010, 10.016};
    const DelayParts d = delay_parts(f, 10.400, 0.002, 1 / 24.0, 2 / 60.0);
    CHECK_NEAR(d.s[DelayParts::Capture], 0.003, 1e-9);
    CHECK_NEAR(d.s[DelayParts::Pickup], 0.007, 1e-9);
    CHECK_NEAR(d.s[DelayParts::Intake], 0.006, 1e-9);
    CHECK_NEAR(d.s[DelayParts::Hold], 0.382, 1e-9);
    CHECK_NEAR(d.s[DelayParts::Draw], 0.002, 1e-9);
    CHECK_NEAR(d.total(), 0.400 + 1 / 24.0 + 2 / 60.0, 1e-9);
    // Drawing timed longer than the wait: still no negative part.
    const DelayParts e = delay_parts(f, 10.017, 0.005, 0, 0);
    CHECK_NEAR(e.s[DelayParts::Hold], 0, 1e-9);
    CHECK_NEAR(e.total(), 0.017, 1e-9);
}

TEST(delay_between_frames)
{
    const FrameTimes a{1.0, 1.1, 1.2, 1.3}, b{2.0, 2.1, 2.2, 2.3};
    CHECK_NEAR(between(a, b, 0.25).arrived, 1.25, 1e-9);
    CHECK_NEAR(between(a, b, 0.25).ingested, 1.55, 1e-9);
    CHECK_NEAR(between(a, b, 0).arrived, 1.0, 1e-9);
    CHECK_NEAR(between(a, FrameTimes{}, 0.5).arrived, 1.0, 1e-9); // the other one's times not known
}

TEST(delay_meter_average_and_worst)
{
    DelayMeter m;
    DelayParts avg;
    double worst = 0;
    CHECK(!m.read(0, &avg, &worst));
    DelayParts d;
    auto feed = [&](double from, double to, double hold) {
        d.s[DelayParts::Hold] = hold;
        for (double t = from; t < to; t += 0.05)
            m.add(d, t);
    };
    feed(100.0, 101.0, 0.6);
    feed(101.0, 130.0, 0.4);
    CHECK(m.read(130.0, &avg, &worst));
    CHECK_NEAR(avg.total(), 0.4, 1e-6);
    CHECK_NEAR(worst, 0.6, 1e-6); // within the last minute
    feed(130.0, 165.0, 0.4);
    CHECK(m.read(165.0, &avg, &worst));
    CHECK_NEAR(worst, 0.4, 1e-6); // and forgotten after it
    CHECK(!m.read(168.0, &avg, &worst)); // paused, no signal, another input
    m.reset();
    CHECK(!m.read(165.0, &avg, &worst));
}
