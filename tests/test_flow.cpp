// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/flow.hpp"
#include "interp/flow_pad.hpp"
#include "test.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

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

TEST(flow_plugin_built_for_the_installed_libraries_is_used)
{
    std::string why;
    // Not installed, then built for a library this box has not: the third is used.
    auto e = load_first_flow_plugin({"libkestrel-nonexistent.so", "libkestrel-fake-flow-missing.so",
                                     "libkestrel-fake-flow.so"}, "good.model", 32, 18, &why);
    CHECK(e != nullptr);
    // None fits: the reason is the missing library, not "not installed".
    e = load_first_flow_plugin({"libkestrel-nonexistent.so", "libkestrel-fake-flow-missing.so"},
                               "good.model", 32, 18, &why);
    CHECK(e == nullptr);
    CHECK(why.find("libkestrel-missing.so.99") != std::string::npos);
    // The one that fits cannot load the model: that is the answer, others are not tried.
    e = load_first_flow_plugin({"libkestrel-fake-flow.so", "libkestrel-fake-flow-missing.so"},
                               "bad.model", 32, 18, &why);
    CHECK(e == nullptr);
    CHECK(why.find("could not load model") != std::string::npos);
    e = load_first_flow_plugin({"libkestrel-nonexistent.so"}, "good.model", 32, 18, &why);
    CHECK(e == nullptr);
    CHECK(why.find("not installed") != std::string::npos);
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

// A broken estimator (a model run at the wrong size, uninitialised GPU memory)
// can hand back NaN motion. NaN fails every comparison, so it once slipped past
// the "left the picture" test and was turned into an index: a crash on the
// flow thread (kestreld SIGSEGV on the box, 2026-12-11). NaN pixels count as
// disagreeing, so a field full of them fails interp.flow_fail.
TEST(measure_flow_survives_nan_motion)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    FlowField f = uniform_field(160, 90, 2.0f, 0.0f);
    for (float &v : f.fwd)
        v = nan;
    CHECK_NEAR(measure_flow(f).inconsistent, 1.0, 1e-6);

    // NaN only in the backward field: those pixels disagree too.
    FlowField g = uniform_field(160, 90, 2.0f, 0.0f);
    for (float &v : g.bwd)
        v = nan;
    CHECK_NEAR(measure_flow(g).inconsistent, 1.0, 1e-6);

    // A few NaN pixels in good motion: counted against it, nothing more.
    FlowField h = uniform_field(160, 90, 2.0f, 0.0f);
    for (size_t i = 0; i < h.fwd.size(); i += 2 * 97)
        h.fwd[i] = nan;
    FlowStats st = measure_flow(h);
    CHECK(st.inconsistent > 0.0f && st.inconsistent < 0.05f);
    CHECK_NEAR(st.speed, 2.0, 1e-4);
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

// ---- motion_match: is a brightness jump a cut, or only light? ----------------

// A field of constant motion (dx, dy), without midpoint motion.
static FlowField constant_field(int w, int h, float dx, float dy)
{
    FlowField f;
    f.width = w;
    f.height = h;
    f.fwd.resize(size_t(w) * h * 2);
    f.bwd.resize(f.fwd.size());
    for (size_t i = 0; i < f.fwd.size(); i += 2) {
        f.fwd[i] = dx;
        f.fwd[i + 1] = dy;
        f.bwd[i] = -dx;
        f.bwd[i + 1] = -dy;
    }
    return f;
}

// Another shot: an unrelated texture.
static FlowImage other_shot(int w, int h)
{
    FlowImage im;
    im.width = w;
    im.height = h;
    im.channels = 1;
    im.data.resize(size_t(w) * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            im.data[size_t(y) * w + x] = 0.45f + 0.25f * std::sin(x * 0.53f + 1.3f) * std::sin(y * 0.41f + 0.4f) +
                                         0.05f * std::cos((x - 2 * y) * 0.31f);
    return im;
}

static FlowImage scaled(FlowImage im, float gain, float offset)
{
    for (float &v : im.data)
        v = std::clamp(v * gain + offset, 0.0f, 1.0f);
    return im;
}

TEST(motion_match_ignores_a_flash)
{
    FlowImage a = pattern(160, 90, 0, 0);
    FlowField f = constant_field(160, 90, 0, 0);
    // Same picture, brighter (a light switched on): a near perfect match.
    float m = motion_match(a, scaled(a, 1.2f, 0.08f), f);
    CHECK(std::isfinite(m));
    CHECK(m > 0.99f);
    // A flash that clips much of the picture to white loses some of it, and a
    // dark scene lit up the same way too, but both stay above the default.
    const float need = InterpSettings{}.cut_match;
    CHECK(motion_match(a, scaled(a, 2.2f, 0.08f), f) > need + 0.05f);
    CHECK(motion_match(scaled(a, 0.3f, 0.0f), scaled(a, 2.2f, 0.0f), f) > need + 0.05f);
}

// Motion tests at the usual estimation width: the coarse check judges motion
// relative to the picture, and 4 pixels of 480 is ordinary motion.
TEST(motion_match_follows_the_motion)
{
    FlowImage a = pattern(480, 270, 0, 0), b = scaled(pattern(480, 270, 4.0f, -3.0f), 1.4f, 0.0f);
    // With the right motion the moved, brighter picture matches...
    float right = motion_match(a, b, constant_field(480, 270, 4.0f, -3.0f));
    CHECK(right > InterpSettings{}.cut_match + 0.2f);
    // ...and better than if the motion were ignored.
    CHECK(right > motion_match(a, b, constant_field(480, 270, 0, 0)));
}

TEST(motion_match_survives_nan_motion)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    FlowImage a = pattern(160, 90, 0, 0);
    FlowField f = constant_field(160, 90, 0, 0);
    for (float &v : f.fwd)
        v = nan;
    CHECK(!(motion_match(a, a, f) > InterpSettings{}.cut_match)); // NaN or low: no motion to trust
    // The midpoint path too.
    FlowField g = constant_field(160, 90, 0, 0);
    g.mid0.assign(g.fwd.size(), nan);
    g.mid1.assign(g.fwd.size(), nan);
    g.mask.assign(g.fwd.size() / 2, 0.5f);
    CHECK(g.has_mid());
    CHECK(!(motion_match(a, a, g) > InterpSettings{}.cut_match));
}

TEST(motion_match_does_not_trust_a_whip_pan)
{
    // Far too much motion for the coarse picture to stay put: even with the
    // motion right, a brightness jump here stays a cut (the safe side).
    FlowImage a = pattern(480, 270, 0, 0), b = pattern(480, 270, 40.0f, 0.0f);
    CHECK(motion_match(a, b, constant_field(480, 270, 40.0f, 0.0f)) < InterpSettings{}.cut_match);
}

TEST(motion_match_uses_midpoint_motion)
{
    // RIFE style: bwd is just -fwd, the midpoint fields carry the motion.
    FlowImage a = pattern(480, 270, 0, 0), b = pattern(480, 270, 4.0f, 2.0f);
    FlowField f = constant_field(480, 270, 0, 0); // fwd deliberately useless
    f.mid0.assign(size_t(480) * 270 * 2, 0.0f);
    f.mid1.assign(f.mid0.size(), 0.0f);
    f.mask.assign(size_t(480) * 270, 0.5f);
    for (size_t i = 0; i < f.mid0.size(); i += 2) {
        f.mid0[i] = -2.0f;
        f.mid0[i + 1] = -1.0f;
        f.mid1[i] = 2.0f;
        f.mid1[i + 1] = 1.0f;
    }
    CHECK(f.has_mid());
    CHECK(motion_match(a, b, f) > InterpSettings{}.cut_match + 0.2f);
}

TEST(motion_match_sees_a_cut)
{
    FlowImage a = pattern(160, 90, 0, 0), b = other_shot(160, 90);
    // Whatever motion the estimator came up with, another shot does not match.
    const float need = InterpSettings{}.cut_match;
    CHECK(std::fabs(motion_match(a, b, constant_field(160, 90, 0, 0))) < need / 2);
    CHECK(std::fabs(motion_match(a, b, constant_field(160, 90, 2.5f, 1.0f))) < need / 2);
    // Also when the new shot is much brighter.
    CHECK(std::fabs(motion_match(a, scaled(b, 1.5f, 0.1f), constant_field(160, 90, 0, 0))) < need / 2);
}

TEST(motion_match_cannot_judge_flat_pictures)
{
    FlowImage a = pattern(160, 90, 0, 0);
    FlowImage white = scaled(a, 0.0f, 1.0f); // a full-screen flash: no picture left
    CHECK(std::isnan(motion_match(a, white, constant_field(160, 90, 0, 0))));
    // Sizes that don't match the field: no answer rather than a wrong one.
    CHECK(std::isnan(motion_match(a, a, constant_field(80, 45, 0, 0))));
}

// A fixed-size engine (RIFE/TensorRT) gets a shorter picture centred, edges
// repeated; cropping gives the picture back exactly.
TEST(flow_pad_centres_repeats_edges_and_crops_back)
{
    const int w = 4, h = 2, pw = 6, ph = 5, planes = 2;
    std::vector<float> src(size_t(planes) * w * h);
    for (size_t i = 0; i < src.size(); i++)
        src[i] = float(i);
    std::vector<float> pad(size_t(planes) * pw * ph, -1.0f);
    pad_planes(src.data(), planes, w, h, pad.data(), pw, ph);
    const PadOffset o = pad_offset(w, h, pw, ph);
    CHECK(o.x == 1 && o.y == 1);
    for (int c = 0; c < planes; c++)
        for (int y = 0; y < ph; y++)
            for (int x = 0; x < pw; x++) {
                const int sx = std::clamp(x - o.x, 0, w - 1), sy = std::clamp(y - o.y, 0, h - 1);
                CHECK(pad[size_t(c) * pw * ph + size_t(y) * pw + x] == src[size_t(c) * w * h + size_t(sy) * w + sx]);
            }
    std::vector<float> back(src.size(), -1.0f);
    crop_planes(pad.data(), planes, pw, ph, back.data(), w, h);
    CHECK(back == src);
}

// A picture that doesn't fit the engine is shrunk keeping its shape; one that
// fits is left alone (never enlarged).
TEST(flow_fit_size_shrinks_only_what_does_not_fit)
{
    auto eq = [](FitSize f, int w, int h) { return f.w == w && f.h == h; };
    CHECK(eq(fit_size(960, 540, 960, 540), 960, 540)); // 16:9, exact
    CHECK(eq(fit_size(960, 520, 960, 540), 960, 520)); // 1.85: padded, not scaled
    CHECK(eq(fit_size(960, 640, 960, 540), 810, 540)); // NTSC DVD 720x480
    CHECK(eq(fit_size(960, 768, 960, 540), 675, 540)); // PAL DVD 720x576
    CHECK(eq(fit_size(960, 720, 960, 540), 720, 540)); // 4:3
    CHECK(eq(fit_size(1280, 536, 960, 540), 960, 402)); // too wide: fit the width
}

// Bilinear resizing keeps a plane's linear ramp a ramp (so motion vectors
// resampled from it stay smooth), and a constant plane constant.
TEST(flow_resize_planes_keeps_ramps_and_constants)
{
    const int w = 16, h = 12, dw = 12, dh = 9;
    std::vector<float> src(size_t(2) * w * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            src[size_t(y) * w + x] = float(x); // plane 0: ramp in x
            src[size_t(w) * h + size_t(y) * w + x] = 3.5f; // plane 1: constant
        }
    std::vector<float> dst(size_t(2) * dw * dh, -1.0f);
    resize_planes(src.data(), 2, w, h, dst.data(), dw, dh);
    const float s = float(w) / dw;
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++) {
            const float want = std::clamp((x + 0.5f) * s - 0.5f, 0.0f, float(w - 1));
            CHECK(std::fabs(dst[size_t(y) * dw + x] - want) < 1e-4f);
            CHECK(std::fabs(dst[size_t(dw) * dh + size_t(y) * dw + x] - 3.5f) < 1e-6f);
        }
    // Same size back and forth is the identity.
    std::vector<float> same(src.size(), -1.0f);
    resize_planes(src.data(), 2, w, h, same.data(), w, h);
    CHECK(same == src);
}
