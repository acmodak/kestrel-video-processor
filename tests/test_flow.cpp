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

// The plugin loader: kestrel_tests sits next to the fake plugins in the build tree.
TEST(flow_plugin_loads_and_estimates)
{
    std::string why;
    auto e = load_flow_plugin("libkestrel-fake-flow.so", "good.model", 32, 18, &why);
    CHECK(e != nullptr);
    if (!e)
        return;
    CHECK(std::string(e->name()) == "fake-plugin");
    FlowImage a = pattern(32, 18, 0, 0);
    FlowField f;
    CHECK(e->estimate(a, a, f));
    CHECK(f.valid());
    CHECK_NEAR(f.fwd[0], 2.0, 1e-6);
    CHECK_NEAR(f.bwd[1], 1.0, 1e-6);
}

TEST(flow_plugin_failures_are_explained)
{
    std::string why;
    CHECK(load_flow_plugin("libkestrel-nonexistent.so", "good.model", 32, 18, &why) == nullptr);
    CHECK(why.find("not installed") != std::string::npos);
    why.clear();
    CHECK(load_flow_plugin("libkestrel-fake-flow.so", "bad.model", 32, 18, &why) == nullptr);
    CHECK(why.find("could not load model") != std::string::npos);
    why.clear();
    CHECK(load_flow_plugin("libkestrel-fake-flow-old.so", "good.model", 32, 18, &why) == nullptr);
    CHECK(why.find("another Kestrel version") != std::string::npos);
}

TEST(tensorrt_backend_without_plugin_falls_back_to_cpu)
{
    InterpSettings s;
    s.flow_backend = "tensorrt";
    s.model_path = "/nonexistent.engine";
    auto e = make_flow_estimator(s, 480, 270);
    CHECK(e != nullptr);
    CHECK(std::string(e->name()) == "cpu-lk");
}
