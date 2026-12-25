// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/capture_image.hpp"
#include "test.hpp"

#include <cmath>

using namespace kestrel;

TEST(capture_sdr_becomes_srgb)
{
    // White, black, out of range (clips), mid grey, NaN.
    const float mid = 0.5f;
    std::vector<float> px = {1, 1, 1, 1, 0, 0, 0, 1, 4.5f, -1, 1, 1, mid, mid, mid, 1, NAN, 0, 0, 1};
    CaptureImage a = capture_image(px, 5, 1, {false, false, 2.4f});
    CHECK(a.bits == 8 && !a.pq && a.rgb.size() == 15);
    CHECK(a.rgb[0] == 255 && a.rgb[1] == 255 && a.rgb[2] == 255);
    CHECK(a.rgb[3] == 0);
    CHECK(a.rgb[6] == 255 && a.rgb[7] == 0 && a.rgb[8] == 255);
    const float l = std::pow(mid, 2.4f), s = 1.055f * std::pow(l, 1 / 2.4f) - 0.055f;
    CHECK_NEAR(a.rgb[9], s * 255, 1.0);
    CHECK(a.rgb[12] == 0);
    // BT.2020: greys stay grey, white stays white.
    CaptureImage b = capture_image(px, 5, 1, {false, true, 2.4f});
    CHECK(b.rgb[0] == 255 && b.rgb[1] == 255 && b.rgb[2] == 255);
    CHECK(std::abs(int(b.rgb[9]) - int(b.rgb[10])) <= 1 && std::abs(int(b.rgb[9]) - int(b.rgb[11])) <= 1);
}

TEST(capture_hdr10_keeps_its_levels)
{
    CaptureImage a = capture_image({0.5f, 1.0f, 0.0f, 1.0f}, 1, 1, {true, true, 2.4f});
    CHECK(a.bits == 16 && a.pq && a.rgb.size() == 6);
    CHECK(a.rgb[0] == 0x80 && a.rgb[1] == 0x00);
    CHECK(a.rgb[2] == 0xff && a.rgb[3] == 0xff);
    CHECK(a.rgb[4] == 0 && a.rgb[5] == 0);
    CHECK(capture_image({}, 1, 1, {}).rgb.empty());
}
