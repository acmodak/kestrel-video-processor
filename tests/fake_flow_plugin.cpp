// SPDX-License-Identifier: GPL-3.0-or-later
// A stand-in flow plugin for the loader tests: same entry points as the RIFE /
// TensorRT plugin, no NVIDIA libraries. Reports a constant motion of (+2, -1).
// Built twice: libkestrel-fake-flow.so and, with FAKE_ABI=999, a copy from
// "another version" that the loader must refuse.
#include "core/log.hpp"
#include "interp/flow.hpp"

#ifndef FAKE_ABI
#define FAKE_ABI kestrel::KESTREL_PLUGIN_ABI
#endif

namespace {
class FakeFlow final : public kestrel::FlowEstimator {
public:
    const char *name() const override { return "fake-plugin"; }
    bool estimate(const kestrel::FlowImage &a, const kestrel::FlowImage &, kestrel::FlowField &out) override
    {
        out.width = a.width;
        out.height = a.height;
        out.fwd.assign(size_t(a.width) * a.height * 2, 0.f);
        out.bwd = out.fwd;
        for (size_t i = 0; i < out.fwd.size(); i += 2) {
            out.fwd[i] = 2.f, out.fwd[i + 1] = -1.f;
            out.bwd[i] = -2.f, out.bwd[i + 1] = 1.f;
        }
        return true;
    }
};
} // namespace

extern "C" __attribute__((visibility("default"))) int kestrel_plugin_abi() { return FAKE_ABI; }

extern "C" __attribute__((visibility("default"))) kestrel::FlowEstimator *
kestrel_make_flow(const char *model, int, int)
{
    if (!model || std::string(model) != "good.model")
        return nullptr;
    // Resolved from the host program (kestreld exports its symbols), like the
    // real plugin's logging.
    KLOGI("fake-plugin", "loaded model %s", model);
    return new FakeFlow;
}
