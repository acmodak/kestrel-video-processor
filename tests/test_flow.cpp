// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/flow.hpp"
#include "test.hpp"

#include <cmath>

using namespace kestrel;

// Smooth textured image, shifted by (sx, sy) pixels.
static FlowImage pattern(int w, int h, float sx, float sy)
{
    FlowImage im;
    im.width = w;
    im.height = h;
    im.channels = 1;
    im.data.resize(size_t(w) * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float X = x - sx, Y = y - sy;
            im.data[size_t(y) * w + x] = 0.5f + 0.2f * std::sin(X * 0.21f) * std::cos(Y * 0.17f) +
                                          0.1f * std::sin((X + Y) * 0.09f);
        }
    return im;
}

TEST(cpu_flow_recovers_global_shift)
{
    auto est = make_cpu_flow();
    FlowImage a = pattern(160, 90, 0, 0), b = pattern(160, 90, 3.0f, -2.0f);
    FlowField f;
    CHECK(est->estimate(a, b, f));
    CHECK(f.valid());
    // Median-ish: average over the interior.
    double su = 0, sv = 0, bu = 0, bv = 0;
    int n = 0;
    for (int y = 15; y < 75; y++)
        for (int x = 20; x < 140; x++) {
            size_t i = (size_t(y) * 160 + x) * 2;
            su += f.fwd[i];
            sv += f.fwd[i + 1];
            bu += f.bwd[i];
            bv += f.bwd[i + 1];
            n++;
        }
    CHECK_NEAR(su / n, 3.0, 0.25);
    CHECK_NEAR(sv / n, -2.0, 0.25);
    CHECK_NEAR(bu / n, -3.0, 0.25);
    CHECK_NEAR(bv / n, 2.0, 0.25);
}

TEST(flow_factory_falls_back_to_cpu)
{
    InterpSettings s;
    s.flow_backend = "nvof";
    auto e = make_flow_estimator(s, 480, 270);
    CHECK(e != nullptr);
    CHECK(std::string(e->name()) == "cpu-lk");
}
