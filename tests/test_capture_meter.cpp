// SPDX-License-Identifier: GPL-3.0-or-later
// Capture figures: arrival rate, missed frames, signal losses, and why a
// detected signal gives no picture.
#include "io/capture_meter.hpp"
#include "test.hpp"

using namespace kestrel;

static double feed(CaptureMeter &m, double t, double fps, int n)
{
    for (int i = 0; i < n; i++, t += 1 / fps)
        m.frame(t, t);
    return t;
}

TEST(capture_meter_steady)
{
    CaptureMeter m;
    m.format(24, 0);
    CaptureStats s;
    m.read(s, 0.1);
    CHECK(s.fps_in < 0 && !s.lost && s.losses == 0 && s.loss_ago < 0);
    double t = feed(m, 0.2, 24, 240);
    m.read(s, t);
    CHECK_NEAR(s.fps_in, 24, 0.01);
    CHECK(s.frames == 240 && s.missed == 0 && s.losses == 0);
}

TEST(capture_meter_missed_frames)
{
    CaptureMeter m;
    m.format(60000.0 / 1001, 0);
    const double d = 1001.0 / 60000;
    double t = 0.1;
    for (int i = 0; i < 600; i++, t += d)
        if (i % 100 != 50) // one in a hundred never comes
            m.frame(t, t);
    CaptureStats s;
    m.read(s, t);
    CHECK(s.missed == 6 && s.missed_lately && s.losses == 0);
    m.skip(t); // thrown away by us
    t = feed(m, t, 60000.0 / 1001, 700);
    m.read(s, t);
    CHECK(s.missed == 6 && s.skipped == 1 && !s.missed_lately);
    // Late callbacks alone are not missed frames: the card's stamps are even.
    CaptureMeter j;
    j.format(24, 0);
    for (int i = 0; i < 48; i++)
        j.frame(1 + i / 24.0 + (i % 5 == 0 ? 0.1 : 0), 1 + i / 24.0);
    j.read(s, 3.2);
    CHECK(s.missed == 0 && s.losses == 0);
}

TEST(capture_meter_signal_losses)
{
    CaptureMeter m;
    m.format(24, 0);
    double t = feed(m, 0, 24, 48); // the last frame at t - 1/24
    const double last = t - 1 / 24.0;
    CaptureStats s;
    m.read(s, last + 3);
    CHECK(s.lost && s.losses == 1 && s.fps_in == 0);
    CHECK_NEAR(s.loss_s, 3, 1e-6);
    t = feed(m, last + 5, 24, 48);
    m.read(s, t);
    CHECK(!s.lost && s.losses == 1 && s.missed == 0); // a loss, not 120 missed frames
    CHECK_NEAR(s.loss_s, 5, 1e-6);
    // The source changes from 24 to 60 Hz: a gap, but not a loss.
    m.format(60, t + 1);
    m.read(s, t + 2);
    CHECK(s.lost && s.losses == 1);
    t = feed(m, t + 3, 60, 120);
    m.read(s, t);
    CHECK(!s.lost && s.losses == 1 && s.missed == 0);
    CHECK_NEAR(s.fps_in, 60, 0.01);
}

TEST(capture_no_picture_reason)
{
    CaptureMeter m;
    m.format(60, 10);
    CHECK(!m.nothing_since_format(2, 11) && m.nothing_since_format(2, 13));
    m.frame(13, 13);
    CHECK(!m.nothing_since_format(2, 20));
    const auto has = [](const std::string &s, const char *w) { return s.find(w) != std::string::npos; };
    // 8K60 on four PCIe 3.0 lanes: more than fits. On eight lanes, and 4K60: not the slot.
    const std::string r = no_picture_reason(7680, 4320, 60, 8.0 / 3, 3, 4);
    CHECK(has(r, "7680x4320 at 60 Hz") && has(r, "5.3 GB/s") && has(r, "PCIe 3.0 x4"));
    CHECK(has(no_picture_reason(7680, 4320, 60, 8.0 / 3, 3, 8), "HDCP"));
    CHECK(has(no_picture_reason(3840, 2160, 60000.0 / 1001, 4.5, 3, 4), "59.94 Hz, but no picture"));
    CHECK(has(no_picture_reason(7680, 4320, 60, 8.0 / 3, 0, 0), "HDCP"));
}
