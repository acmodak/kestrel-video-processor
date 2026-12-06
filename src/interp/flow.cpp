// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/flow.hpp"

#include "core/log.hpp"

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

std::unique_ptr<FlowEstimator> make_flow_estimator(const InterpSettings &s, int w, int h)
{
#ifdef KESTREL_WITH_TENSORRT
    if (s.flow_backend == "tensorrt") {
        if (auto e = make_tensorrt_flow(s.model_path, w, h))
            return e;
        KLOGW("flow", "TensorRT engine '%s' unavailable; using the CPU estimator",
              s.model_path.c_str());
    }
#else
    if (s.flow_backend == "tensorrt")
        KLOGW("flow", "built without TensorRT; using the CPU estimator");
#endif
    if (s.flow_backend == "nvof")
        KLOGW("flow", "Nvidia optical flow backend not built yet; using the CPU estimator");
    return make_cpu_flow();
}

} // namespace kestrel
