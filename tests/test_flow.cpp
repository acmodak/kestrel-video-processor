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

static FlowField uniform_field(int w, int h, float dx, float dy)
{
    FlowField f;
    f.width = w;
    f.height = h;
    f.fwd.resize(size_t(w) * h * 2);
    f.bwd.resize(size_t(w) * h * 2);
    for (size_t i = 0; i < size_t(w) * h; i++) {
        f.fwd[i * 2] = dx;
        f.fwd[i * 2 + 1] = dy;
        f.bwd[i * 2] = -dx;
        f.bwd[i * 2 + 1] = -dy;
    }
    return f;
}

TEST(measure_flow_trusts_consistent_motion)
{
    FlowStats st = measure_flow(uniform_field(160, 90, 4.0f, -3.0f));
    CHECK_NEAR(st.inconsistent, 0.0, 1e-6);
    CHECK_NEAR(st.speed, 5.0, 1e-4);
    FlowStats still = measure_flow(uniform_field(160, 90, 0, 0));
    CHECK_NEAR(still.inconsistent, 0.0, 1e-6);
    CHECK_NEAR(still.speed, 0.0, 1e-6);
}

TEST(measure_flow_spots_disagreement)
{
    // Forward says right, backward says right too (should be left): all wrong.
    FlowField f = uniform_field(160, 90, 4.0f, 0.0f);
    for (size_t i = 0; i < f.bwd.size(); i += 2)
        f.bwd[i] = 4.0f;
    CHECK(measure_flow(f).inconsistent > 0.99f);

    // Half the picture disagrees.
    FlowField g = uniform_field(160, 90, 2.0f, 0.0f);
    for (int y = 0; y < 90; y++)
        for (int x = 80; x < 160; x++)
            g.bwd[(size_t(y) * 160 + x) * 2 + 1] = 6.0f;
    float inc = measure_flow(g).inconsistent;
    CHECK(inc > 0.4f && inc < 0.6f);
}

TEST(measure_flow_does_not_count_pixels_leaving_the_picture)
{
    // A fast pan: the right edge leaves the picture; the rest agrees.
    FlowStats st = measure_flow(uniform_field(160, 90, 30.0f, 0.0f));
    CHECK_NEAR(st.inconsistent, 0.0, 1e-6);
    CHECK_NEAR(st.speed, 30.0, 1e-3);
    CHECK(!measure_flow(FlowField{}).inconsistent);
}

TEST(cpu_flow_on_a_real_shift_is_consistent)
{
    auto est = make_cpu_flow();
    FlowField f;
    CHECK(est->estimate(pattern(160, 90, 0, 0), pattern(160, 90, 3.0f, -2.0f), f));
    FlowStats st = measure_flow(f);
    CHECK(st.inconsistent < 0.2f);
    CHECK_NEAR(st.speed, std::hypot(3.0, 2.0), 0.6);
}

TEST(flow_auto_without_models_uses_cpu)
{
    InterpSettings s;
    CHECK(s.flow_backend == "auto");
    auto e = make_flow_estimator(s, 480, 270);
    CHECK(e != nullptr);
    CHECK(std::string(e->name()) == "cpu-lk");
}

TEST(ncnn_backend_without_plugin_names_its_package)
{
    std::string why;
    CHECK(load_flow_plugin("libkestrel-rife-ncnn-none.so", "m.ncnn.param", 32, 18, &why) == nullptr);
    CHECK(why.find("kestrel-ncnn") != std::string::npos);
    InterpSettings s;
    s.flow_backend = "ncnn";
    s.ncnn_model_path = "/nonexistent.ncnn.param";
    auto e = make_flow_estimator(s, 480, 270);
    CHECK(e != nullptr); // the CPU estimator, or the plugin refusing the model and falling back
    CHECK(std::string(e->name()) == "cpu-lk");
}
