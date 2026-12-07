// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/flow.hpp"

#include "core/log.hpp"

#include <dlfcn.h>
#include <unistd.h>

#include <climits>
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
    *why = file + " is not installed (package kestrel-tensorrt, or build with -DKESTREL_WITH_TENSORRT=ON)";
    return nullptr;
}

std::unique_ptr<FlowEstimator> make_flow_estimator(const InterpSettings &s, int w, int h)
{
    if (s.flow_backend == "tensorrt") {
        std::string why;
        if (auto e = load_flow_plugin("libkestrel-rife-trt.so", s.model_path, w, h, &why))
            return e;
        KLOGW("flow", "RIFE on TensorRT unavailable: %s; using the CPU estimator", why.c_str());
    }
    if (s.flow_backend == "nvof")
        KLOGW("flow", "Nvidia optical flow backend not built yet; using the CPU estimator");
    return make_cpu_flow();
}

} // namespace kestrel
