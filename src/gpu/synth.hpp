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
    // Upload progress (upload_flow): which set is wanted, how many of its
    // textures are on the GPU, and whether all of them are.
    bool mid_set = false;
    int parts_done = 0;
    bool complete = false;
    void destroy(pl_gpu gpu)
    {
        pl_tex_destroy(gpu, &fwd);
        pl_tex_destroy(gpu, &bwd);
        pl_tex_destroy(gpu, &mid0);
        pl_tex_destroy(gpu, &mid1);
        pl_tex_destroy(gpu, &mask);
        has_mid = false;
        parts_done = 0;
        complete = false;
    }
};

// Puts a pair's motion on the GPU, only what the synthesis will read: with
// `want_mid` and a field that has them, the midpoint motion and occlusion mask
// (mid0, mid1, mask; fwd and bwd are not needed); otherwise fwd and bwd. At
// most `max_parts` textures per call (0: all that are left), so the work can be
// spread over several refreshes; `uploaded` gets how many this call sent.
// Asking for the other set starts over. Returns true once complete.
bool upload_flow(GpuContext &ctx, const FlowField &f, GpuFlow &out, bool want_mid, int max_parts = 0,
                 int *uploaded = nullptr);

struct SynthParams {
    float t = 0.5f;
    float confidence = 0.5f; // consistency below this falls back to the nearest frame (RIFE too; there 0 = off)
    bool use_flow = true;    // false: plain cross-fade
    bool linear = false;     // the cross-fade is of light, not of PQ values (which comes out too dark)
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
