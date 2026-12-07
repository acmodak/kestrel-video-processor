// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/flow.hpp"

#include "core/log.hpp"

#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <vector>

#ifndef KESTREL_PLUGIN_DIR
#define KESTREL_PLUGIN_DIR "/usr/lib/kestrel"
#endif

namespace kestrel {

FlowImage to_luma(const FlowImage &in)
{
    if (in.channels == 1)
        return in;
    FlowImage out;
    out.width = in.width;
    out.height = in.height;
    out.channels = 1;
    size_t n = size_t(in.width) * in.height;
    out.data.resize(n);
    const float *r = in.plane(0), *g = in.plane(1), *b = in.plane(2);
    // BT.2020 luma weights on the (PQ) signal: fine for matching.
    for (size_t i = 0; i < n; i++)
        out.data[i] = 0.2627f * r[i] + 0.6780f * g[i] + 0.0593f * b[i];
    return out;
}

FlowStats measure_flow(const FlowField &f)
{
    FlowStats st;
    if (!f.valid() || f.bwd.size() != f.fwd.size())
        return st;
    const int w = f.width, h = f.height;
    // Bilinear sample of the backward field at (x, y), clamped to the edge,
    // like the synthesis shader's texture().
    auto bwd_at = [&](float x, float y, float &u, float &v) {
        x = std::clamp(x, 0.0f, float(w - 1));
        y = std::clamp(y, 0.0f, float(h - 1));
        int x0 = std::min(int(x), w - 2 < 0 ? 0 : w - 2), y0 = std::min(int(y), h - 2 < 0 ? 0 : h - 2);
        int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        float fx = x - x0, fy = y - y0;
        auto at = [&](int xx, int yy, int c) { return f.bwd[(size_t(yy) * w + xx) * 2 + c]; };
        for (int c = 0; c < 2; c++) {
            float top = at(x0, y0, c) + (at(x1, y0, c) - at(x0, y0, c)) * fx;
            float bot = at(x0, y1, c) + (at(x1, y1, c) - at(x0, y1, c)) * fx;
            (c == 0 ? u : v) = top + (bot - top) * fy;
        }
    };
    std::vector<float> speeds;
    speeds.reserve(size_t(w) * h);
    size_t counted = 0, bad = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const size_t i = (size_t(y) * w + x) * 2;
            const float dx = f.fwd[i], dy = f.fwd[i + 1];
            const float tx = x + dx, ty = y + dy;
            if (tx < 0 || ty < 0 || tx > w - 1 || ty > h - 1)
                continue; // moved out of the picture: nothing to compare with
            float bu, bv;
            bwd_at(tx, ty, bu, bv);
            const float mag = std::hypot(dx, dy);
            const float err = std::hypot(dx + bu, dy + bv);
            counted++;
            // One flow pixel, plus a little for fast motion (estimates of large
            // motion are less exact without being wrong).
            if (err > 1.0f + 0.1f * mag)
                bad++;
            else
                speeds.push_back(mag);
        }
    if (counted == 0)
        return st;
    st.inconsistent = float(double(bad) / double(counted));
    if (!speeds.empty()) {
        auto k = speeds.begin() + std::ptrdiff_t(speeds.size() * 9 / 10);
        if (k == speeds.end())
            --k;
        std::nth_element(speeds.begin(), k, speeds.end());
        st.speed = *k;
    }
    return st;
}

static std::vector<std::string> plugin_dirs()
{
    std::vector<std::string> dirs;
    if (const char *env = std::getenv("KESTREL_PLUGIN_DIR"); env && *env)
        dirs.push_back(env);
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) {
        std::string p(exe, size_t(n));
        dirs.push_back(p.substr(0, p.rfind('/')));
    }
    dirs.push_back(KESTREL_PLUGIN_DIR);
    return dirs;
}

std::unique_ptr<FlowEstimator> load_flow_plugin(const std::string &file, const std::string &model,
                                                int w, int h, std::string *why)
{
    std::string errors;
    for (const auto &dir : plugin_dirs()) {
        const std::string path = dir + "/" + file;
        if (access(path.c_str(), F_OK) != 0)
            continue;
        // Plugins stay loaded for the life of the process (an estimator's code
        // lives in them), so the handle is never closed.
        void *h_lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!h_lib) {
            // Usually a missing NVIDIA library, e.g. "libnvinfer.so.10: cannot open shared object file".
            *why = dlerror();
            return nullptr;
        }
        auto abi = reinterpret_cast<PluginAbiFn>(dlsym(h_lib, "kestrel_plugin_abi"));
        auto make = reinterpret_cast<MakeFlowFn>(dlsym(h_lib, "kestrel_make_flow"));
        if (!abi || !make) {
            *why = path + " is not a Kestrel plugin";
            return nullptr;
        }
        if (abi() != KESTREL_PLUGIN_ABI) {
            *why = path + " was built for another Kestrel version (reinstall it with the same version as kestreld)";
            return nullptr;
        }
        std::unique_ptr<FlowEstimator> e(make(model.c_str(), w, h));
        if (!e)
            *why = "the plugin could not load model '" + model + "' (see the messages above)";
        return e;
    }
    if (file.find("ncnn") != std::string::npos)
        *why = file + " is not installed (package kestrel-ncnn, or build with -DKESTREL_WITH_NCNN=ON)";
    else
        *why = file + " is not installed (package kestrel-tensorrt, or build with -DKESTREL_WITH_TENSORRT=ON)";
    return nullptr;
}

std::unique_ptr<FlowEstimator> make_flow_estimator(const InterpSettings &s, int w, int h)
{
    const bool any = s.flow_backend == "auto";
    // RIFE on TensorRT: RTX 20xx and newer (TensorRT 10 dropped GTX 9xx / 10xx).
    if (s.flow_backend == "tensorrt" || (any && !s.model_path.empty())) {
        std::string why;
        if (auto e = load_flow_plugin("libkestrel-rife-trt.so", s.model_path, w, h, &why))
            return e;
        KLOGW("flow", "RIFE on TensorRT unavailable: %s%s", why.c_str(),
              any ? "" : "; using the CPU estimator");
    }
    // RIFE on ncnn (Vulkan): any GPU with a Vulkan driver.
    if (s.flow_backend == "ncnn" || (any && !s.ncnn_model_path.empty())) {
        std::string why;
        if (auto e = load_flow_plugin("libkestrel-rife-ncnn.so", s.ncnn_model_path, w, h, &why))
            return e;
        KLOGW("flow", "RIFE on ncnn unavailable: %s%s", why.c_str(), any ? "" : "; using the CPU estimator");
    }
    if (any)
        KLOGI("flow", "%s: using the CPU estimator",
              s.model_path.empty() && s.ncnn_model_path.empty()
                  ? "no RIFE model set (interp.model_path / interp.ncnn_model_path)"
                  : "no RIFE back end could start");
    if (s.flow_backend == "nvof")
        KLOGW("flow", "Nvidia optical flow backend not built yet; using the CPU estimator");
    return make_cpu_flow();
}

} // namespace kestrel
