// SPDX-License-Identifier: GPL-3.0-or-later
// Frame synthesis: builds the picture at time t between frames A and B, at full
// resolution, from motion estimated at low resolution.
#pragma once

#include "gpu/gpu_context.hpp"
#include "interp/flow.hpp"

namespace kestrel {

// Motion fields uploaded to the GPU for one frame pair.
struct GpuFlow {
    pl_tex fwd = nullptr, bwd = nullptr;
    // Midpoint motion and occlusion mask (RIFE); has_mid when uploaded.
    pl_tex mid0 = nullptr, mid1 = nullptr, mask = nullptr;
    bool has_mid = false;
    int width = 0, height = 0;
    void destroy(pl_gpu gpu)
    {
        pl_tex_destroy(gpu, &fwd);
        pl_tex_destroy(gpu, &bwd);
        pl_tex_destroy(gpu, &mid0);
        pl_tex_destroy(gpu, &mid1);
        pl_tex_destroy(gpu, &mask);
        has_mid = false;
    }
};

bool upload_flow(GpuContext &ctx, const FlowField &f, GpuFlow &out);

struct SynthParams {
    float t = 0.5f;
    float confidence = 0.5f; // consistency below this falls back to the nearest frame (RIFE too; there 0 = off)
    bool use_flow = true;    // false: plain cross-fade
    // Where motion at and around a pixel (both directions) is below this many
    // flow pixels, show the nearer real frame: still titles, logos and grain
    // stay as filmed. 0: off (output identical to before).
    float still = 0.0f;
    bool use_mask = true; // the estimator's occlusion mask and midpoint motion, when it has them
};

class Synthesizer {
public:
    explicit Synthesizer(GpuContext &ctx) : ctx_(ctx) {}
    ~Synthesizer();
    // Writes into `out` (created/resized as needed, working format).
    bool run(const WorkingFrame &a, const WorkingFrame &b, const GpuFlow *flow,
             const SynthParams &p, WorkingFrame &out);

private:
    GpuContext &ctx_;
    // Stand-ins for motion textures a run doesn't use. Every descriptor gets
    // its own texture: newer libplacebo (7.x) refuses one texture bound to two
    // descriptors of a pass ("Validation failed: db.object != ...").
    pl_tex spare_[5] = {};
    pl_tex spare(int i);
};

} // namespace kestrel
