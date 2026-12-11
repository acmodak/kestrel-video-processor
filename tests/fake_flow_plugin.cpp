// SPDX-License-Identifier: GPL-3.0-or-later
// A stand-in flow plugin for the loader tests: same entry points as the RIFE /
// TensorRT plugin, no NVIDIA libraries. Reports a constant motion of (+2, -1);
// with model "mask.model" also RIFE-style midpoint motion and an occlusion mask
// (left half from A, right half from B) to exercise that synthesis path.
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
    explicit FakeFlow(bool mask) : mask_(mask) {}
    bool mask_;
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
        if (mask_) {
            const size_t px = size_t(a.width) * a.height;
            out.mid0.assign(px * 2, 0.f);
            out.mid1.assign(px * 2, 0.f);
            out.mask.assign(px, 0.f);
            for (size_t p = 0; p < px; p++) {
                out.mid0[p * 2] = -1.f, out.mid0[p * 2 + 1] = 0.5f; // midpoint -> A: half the motion back
                out.mid1[p * 2] = 1.f, out.mid1[p * 2 + 1] = -0.5f; // midpoint -> B: half forward
                const int x = int(p % size_t(a.width)), y = int(p / size_t(a.width));
                out.mask[p] = x < a.width / 2 ? 1.f : (x < a.width * 3 / 4 ? 0.f : 0.3f);
                // The bottom quarter: motion that flips every few columns, like
                // RIFE on a blurred whip pan (the per-pixel fallback's case).
                if (y >= a.height * 3 / 4) {
                    const float s = (x / 3) % 2 ? 1.f : -1.f;
                    out.mid0[p * 2] = -4.f * s, out.mid0[p * 2 + 1] = 0.f;
                    out.mid1[p * 2] = 4.f * s, out.mid1[p * 2 + 1] = 0.f;
                }
            }
        }
        return true;
    }
};
} // namespace

extern "C" __attribute__((visibility("default"))) int kestrel_plugin_abi() { return FAKE_ABI; }

extern "C" __attribute__((visibility("default"))) kestrel::FlowEstimator *
kestrel_make_flow(const char *model, int, int)
{
    if (!model || (std::string(model) != "good.model" && std::string(model) != "mask.model"))
        return nullptr;
    // Resolved from the host program (kestreld exports its symbols), like the
    // real plugin's logging.
    KLOGI("fake-plugin", "loaded model %s", model);
    return new FakeFlow(std::string(model) == "mask.model");
}
