// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/synth.hpp"

#include "core/log.hpp"

#include <libplacebo/shaders/custom.h>

#include <algorithm>

namespace kestrel {

bool upload_flow(GpuContext &ctx, const FlowField &f, GpuFlow &out)
{
    pl_gpu gpu = ctx.gpu();
    auto mk = [&](pl_tex *t) {
        return tex_ensure(gpu, t, tex_desc(f.width, f.height, ctx.fmt_flow(), false, false, true));
    };
    if (!mk(&out.fwd) || !mk(&out.bwd))
        return false;
    out.width = f.width;
    out.height = f.height;
    bool ok = tex_upload(gpu, out.fwd, f.fwd.data());
    ok = ok && tex_upload(gpu, out.bwd, f.bwd.data());
    return ok;
}

// Backward-warp both frames to time t under a locally-linear motion model,
// weight each by its forward/backward consistency, and fall back to the nearer
// real frame where neither side is trustworthy (occlusions, text, cuts).
static const char *kSynthHeader = R"(
vec2 fwd_at(vec2 uv) { return texture(flow_fwd, uv).xy * flow_inv; }
vec2 bwd_at(vec2 uv) { return texture(flow_bwd, uv).xy * flow_inv; }
)";

static const char *kSynthBody = R"(
    vec2 uv = (vec2(gl_GlobalInvocationID.xy) + vec2(0.5)) / out_size;
    vec4 near_c = t_val < 0.5 ? texture(tex_a, uv) : texture(tex_b, uv);
    if (use_flow < 0.5) {
        color = mix(texture(tex_a, uv), texture(tex_b, uv), t_val);
    } else {
        // Where was this pixel in A? x = xa + t * V(xa)  ->  xa = x - t * V(xa)
        vec2 xa = uv;
        for (int i = 0; i < 4; i++)
            xa = uv - t_val * fwd_at(xa);
        // ...and in B? x = xb + (1 - t) * U(xb), U = B -> A motion
        vec2 xb = uv;
        for (int i = 0; i < 4; i++)
            xb = uv - (1.0 - t_val) * bwd_at(xb);

        vec2 va = fwd_at(xa);
        float ea = length((va + bwd_at(xa + va)) / flow_inv);
        vec2 ub = bwd_at(xb);
        float eb = length((ub + fwd_at(xb + ub)) / flow_inv);
        float ca = exp(-ea * ea);
        float cb = exp(-eb * eb);
        // Pixels that moved outside the frame are not trusted either.
        ca *= float(all(greaterThanEqual(xa, vec2(0.0))) && all(lessThanEqual(xa, vec2(1.0))));
        cb *= float(all(greaterThanEqual(xb, vec2(0.0))) && all(lessThanEqual(xb, vec2(1.0))));

        float wa = (1.0 - t_val) * ca;
        float wb = t_val * cb;
        vec4 warped = near_c;
        if (wa + wb > 1e-4)
            warped = (texture(tex_a, xa) * wa + texture(tex_b, xb) * wb) / (wa + wb);
        float trust = smoothstep(0.5 * conf, conf, max(ca, cb));
        color = mix(near_c, warped, trust);

        if (still_px > 0.0) {
            // Largest motion here and one flow pixel around, either direction.
            float m = 0.0;
            for (int i = 0; i < 5; i++) {
                vec2 o = i == 0 ? vec2(0.0) : i == 1 ? vec2(1.0, 0.0) : i == 2 ? vec2(-1.0, 0.0)
                       : i == 3 ? vec2(0.0, 1.0) : vec2(0.0, -1.0);
                vec2 q = uv + o * flow_inv;
                m = max(m, max(length(texture(flow_fwd, q).xy), length(texture(flow_bwd, q).xy)));
            }
            color = mix(near_c, color, smoothstep(still_px, 2.0 * still_px, m));
        }
    }
    color.a = 1.0;
)";

bool Synthesizer::run(const WorkingFrame &a, const WorkingFrame &b, const GpuFlow *flow,
                      const SynthParams &p, WorkingFrame &out)
{
    pl_gpu gpu = ctx_.gpu();
    if (!tex_ensure(gpu, &out.tex, tex_desc(a.width, a.height, ctx_.fmt_working(), true, true)))
        return false;
    out.width = a.width;
    out.height = a.height;

    const bool use_flow = p.use_flow && flow && flow->fwd;
    // Bind something valid for the flow samplers even without flow.
    pl_tex ff = use_flow ? flow->fwd : a.tex, fb = use_flow ? flow->bwd : a.tex;
    const auto flow_sample = use_flow && !ctx_.flow_linear() ? PL_TEX_SAMPLE_NEAREST
                                                             : PL_TEX_SAMPLE_LINEAR;

    float flow_inv[2] = {use_flow ? 1.0f / flow->width : 0.0f, use_flow ? 1.0f / flow->height : 0.0f};
    float out_size[2] = {float(a.width), float(a.height)};
    float t = p.t, conf = std::max(p.confidence, 1e-3f), uf = use_flow ? 1.0f : 0.0f;
    float still = use_flow ? std::max(p.still, 0.0f) : 0.0f;

    pl_shader_desc descs[4] = {};
    descs[0].desc = {.name = "tex_a", .type = PL_DESC_SAMPLED_TEX};
    descs[0].binding = {.object = a.tex, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = PL_TEX_SAMPLE_LINEAR};
    descs[1].desc = {.name = "tex_b", .type = PL_DESC_SAMPLED_TEX};
    descs[1].binding = {.object = b.tex, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = PL_TEX_SAMPLE_LINEAR};
    descs[2].desc = {.name = "flow_fwd", .type = PL_DESC_SAMPLED_TEX};
    descs[2].binding = {.object = ff, .address_mode = PL_TEX_ADDRESS_CLAMP, .sample_mode = flow_sample};
    descs[3].desc = {.name = "flow_bwd", .type = PL_DESC_SAMPLED_TEX};
    descs[3].binding = {.object = fb, .address_mode = PL_TEX_ADDRESS_CLAMP, .sample_mode = flow_sample};

    pl_shader_var vars[6] = {
        {.var = pl_var_vec2("flow_inv"), .data = flow_inv},
        {.var = pl_var_vec2("out_size"), .data = out_size},
        {.var = pl_var_float("t_val"), .data = &t, .dynamic = true},
        {.var = pl_var_float("conf"), .data = &conf},
        {.var = pl_var_float("use_flow"), .data = &uf},
        {.var = pl_var_float("still_px"), .data = &still},
    };

    pl_shader sh = pl_dispatch_begin(ctx_.dispatch());
    pl_custom_shader cs{};
    cs.description = "kestrel frame synthesis";
    cs.header = kSynthHeader;
    cs.body = kSynthBody;
    cs.input = PL_SHADER_SIG_NONE;
    cs.output = PL_SHADER_SIG_COLOR;
    cs.descriptors = descs;
    cs.num_descriptors = 4;
    cs.variables = vars;
    cs.num_variables = 6;
    cs.compute = true;
    cs.output_w = a.width;
    cs.output_h = a.height;
    if (!pl_shader_custom(sh, &cs)) {
        pl_dispatch_abort(ctx_.dispatch(), &sh);
        KLOGE("synth", "failed to build the synthesis shader");
        return false;
    }
    return dispatch_run(ctx_.dispatch(), &sh, out.tex, ctx_.timer(GpuStage::Synth));
}

} // namespace kestrel
