// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/synth.hpp"

#include "core/log.hpp"

#include <libplacebo/shaders/custom.h>

#include <algorithm>

namespace kestrel {

bool upload_flow(GpuContext &ctx, const FlowField &f, GpuFlow &out, bool want_mid, int max_parts, int *uploaded)
{
    if (uploaded)
        *uploaded = 0;
    if (!f.valid())
        return false;
    const bool mid = want_mid && f.has_mid();
    if (out.mid_set != mid || out.width != f.width || out.height != f.height) {
        out.mid_set = mid;
        out.parts_done = 0;
        out.complete = false;
        out.has_mid = false;
        out.width = f.width;
        out.height = f.height;
    }
    if (out.complete)
        return true;
    pl_gpu gpu = ctx.gpu();
    auto mk = [&](pl_tex *t, pl_fmt fmt) {
        return tex_ensure(gpu, t, tex_desc(f.width, f.height, fmt, false, false, true));
    };
    const int parts = mid ? 3 : 2;
    int sent = 0;
    while (out.parts_done < parts && (max_parts <= 0 || sent < max_parts)) {
        bool ok;
        if (!mid) {
            pl_tex *t = out.parts_done == 0 ? &out.fwd : &out.bwd;
            const std::vector<float> &d = out.parts_done == 0 ? f.fwd : f.bwd;
            ok = mk(t, ctx.fmt_flow()) && tex_upload(gpu, *t, d.data());
        } else if (out.parts_done < 2) {
            pl_tex *t = out.parts_done == 0 ? &out.mid0 : &out.mid1;
            const std::vector<float> &d = out.parts_done == 0 ? f.mid0 : f.mid1;
            ok = mk(t, ctx.fmt_flow()) && tex_upload(gpu, *t, d.data());
        } else if (ctx.fmt_mask()->num_components == 1) {
            ok = mk(&out.mask, ctx.fmt_mask()) && tex_upload(gpu, out.mask, f.mask.data());
        } else {
            // No one-channel float format: a two-channel one, second channel unused.
            std::vector<float> m2(f.mask.size() * 2, 0.0f);
            for (size_t i = 0; i < f.mask.size(); i++)
                m2[i * 2] = f.mask[i];
            ok = mk(&out.mask, ctx.fmt_mask()) && tex_upload(gpu, out.mask, m2.data());
        }
        if (!ok)
            return false;
        out.parts_done++;
        sent++;
    }
    if (uploaded)
        *uploaded = sent;
    out.complete = out.parts_done == parts;
    out.has_mid = out.complete && mid;
    return out.complete;
}

// Backward-warp both frames to time t under a locally-linear motion model,
// weight each by its forward/backward consistency, and fall back to the nearer
// real frame where neither side is trustworthy (occlusions, text, cuts).
static const char *kSynthHeader = R"(
const float MID_SMOOTH = 8.0; // flow pixels: reach of the motion averaged where it is unreliable
vec2 fwd_at(vec2 uv) { return texture(flow_fwd, uv).xy * flow_inv; }
vec2 bwd_at(vec2 uv) { return texture(flow_bwd, uv).xy * flow_inv; }
// PQ and back (1.0 = 10,000 nits): two film frames mix as light, as the eye would.
vec3 to_light(vec3 v) {
    v = pow(max(v, vec3(0.0)), vec3(1.0 / 78.84375));
    return pow(max(v - vec3(0.8359375), vec3(0.0)) / (vec3(18.8515625) - 18.6875 * v), vec3(1.0 / 0.1593017578125));
}
vec3 from_light(vec3 v) {
    v = pow(max(v, vec3(0.0)), vec3(0.1593017578125));
    return pow((vec3(0.8359375) + 18.8515625 * v) / (vec3(1.0) + 18.6875 * v), vec3(78.84375));
}
bool inside(vec2 p) { return all(greaterThanEqual(p, vec2(0.0))) && all(lessThanEqual(p, vec2(1.0))); }
)";

static const char *kSynthBody = R"(
    vec2 uv = (vec2(gl_GlobalInvocationID.xy) + vec2(0.5)) / out_size;
    vec4 near_c = t_val < 0.5 ? texture(tex_a, uv) : texture(tex_b, uv);
    if (use_flow < 0.5 && in_light > 0.5) {
        color.rgb = from_light(mix(to_light(texture(tex_a, uv).rgb), to_light(texture(tex_b, uv).rgb), t_val));
    } else if (use_flow < 0.5) {
        color = mix(texture(tex_a, uv), texture(tex_b, uv), t_val);
    } else if (use_mid > 0.5) {
        // RIFE's own model: motion from the in-between picture back to A and on
        // to B (estimated at the midpoint, scaled to t), and its occlusion mask
        // choosing, per pixel, which frame the picture comes from. Where one
        // side is covered the mask hands it to the other: no double image.
        vec2 m0 = texture(flow_mid0, uv).xy * flow_inv;
        vec2 m1 = texture(flow_mid1, uv).xy * flow_inv;
        float mk = texture(flow_mask, uv).x;
        if (mid_conf > 0.0) {
            // Where the motion can't be trusted (the CPU path's check, in
            // RIFE's terms): the motion A -> B should be the same at both ends
            // of this pixel's path. Blurred, fast motion that RIFE can't follow
            // fails it and would tear. Fast motion gets a little more slack,
            // and where the mask already chose one side (an occlusion RIFE saw)
            // the difference is expected, so it counts much less.
            vec2 v = texture(flow_mid1, uv).xy - texture(flow_mid0, uv).xy;
            vec2 pa = uv + m0, pb = uv + m1;
            vec2 va = texture(flow_mid1, pa).xy - texture(flow_mid0, pa).xy;
            vec2 vb = texture(flow_mid1, pb).xy - texture(flow_mid0, pb).xy;
            float e = length(va - vb) / (1.0 + 0.1 * length(v));
            e *= mix(0.3, 1.0, 1.0 - abs(2.0 * mk - 1.0));
            float trust = smoothstep(0.5 * mid_conf, mid_conf, exp(-e * e));
            // There, follow the motion of the neighbourhood (5x5 taps over
            // MID_SMOOTH flow pixels each way) instead of this pixel's own.
            // Not the nearer real frame: that is from another moment, so
            // patches of it beside made pixels put a moving object in two
            // places at once (a see-through double on fast pans).
            if (trust < 0.999) {
                vec2 s0 = vec2(0.0), s1 = vec2(0.0);
                float sk = 0.0;
                for (int j = -2; j <= 2; j++)
                    for (int i = -2; i <= 2; i++) {
                        vec2 o = uv + vec2(float(i), float(j)) * (0.5 * MID_SMOOTH) * flow_inv;
                        s0 += texture(flow_mid0, o).xy;
                        s1 += texture(flow_mid1, o).xy;
                        sk += texture(flow_mask, o).x;
                    }
                m0 = mix(s0 * flow_inv / 25.0, m0, trust);
                m1 = mix(s1 * flow_inv / 25.0, m1, trust);
                mk = mix(sk / 25.0, mk, trust);
            }
        }
        vec2 xa = uv + 2.0 * t_val * m0;
        vec2 xb = uv + 2.0 * (1.0 - t_val) * m1;
        float wa = (1.0 - t_val) * mk * float(inside(xa));
        float wb = t_val * (1.0 - mk) * float(inside(xb));
        color = wa + wb > 1e-4 ? (texture(tex_a, xa) * wa + texture(tex_b, xb) * wb) / (wa + wb) : near_c;
        if (still_px > 0.0) {
            float m = length(texture(flow_mid1, uv).xy - texture(flow_mid0, uv).xy);
            color = mix(near_c, color, smoothstep(still_px, 2.0 * still_px, m));
        }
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

Synthesizer::~Synthesizer()
{
    for (pl_tex &t : spare_)
        pl_tex_destroy(ctx_.gpu(), &t);
}

pl_tex Synthesizer::spare(int i)
{
    if (!spare_[i]) {
        tex_ensure(ctx_.gpu(), &spare_[i], tex_desc(1, 1, ctx_.fmt_flow(), false, false, true));
        if (spare_[i]) {
            const float zero[2] = {0.0f, 0.0f};
            tex_upload(ctx_.gpu(), spare_[i], zero);
        }
    }
    return spare_[i];
}

bool Synthesizer::run(const WorkingFrame &a, const WorkingFrame &b, const GpuFlow *flow,
                      const SynthParams &p, WorkingFrame &out)
{
    pl_gpu gpu = ctx_.gpu();
    if (!tex_ensure(gpu, &out.tex, tex_desc(a.width, a.height, ctx_.fmt_working(), true, true)))
        return false;
    out.width = a.width;
    out.height = a.height;
    out.scale = a.scale;
    out.gamut = a.gamut;

    // Either set of motion textures will do, whichever was uploaded.
    const bool have = flow && flow->complete;
    const bool use_mid = p.use_flow && have && flow->has_mid && p.use_mask;
    const bool use_flow = use_mid || (p.use_flow && have && flow->fwd && flow->bwd && !flow->has_mid);
    // Unused samplers get their own stand-ins: never one texture twice.
    // In the midpoint path fwd and bwd are not read (nor uploaded): stand-ins.
    const bool use_vec = use_flow && !use_mid;
    pl_tex ff = use_vec ? flow->fwd : spare(0), fb = use_vec ? flow->bwd : spare(1);
    pl_tex fm0 = use_mid ? flow->mid0 : spare(2), fm1 = use_mid ? flow->mid1 : spare(3),
           fmk = use_mid ? flow->mask : spare(4);
    {
        const pl_tex all[7] = {a.tex, b.tex, ff, fb, fm0, fm1, fmk};
        for (int i = 0; i < 7; i++)
            for (int j = i + 1; j < 7; j++)
                if (!all[i] || all[i] == all[j]) {
                    static bool said = false;
                    if (!said) {
                        said = true;
                        KLOGE("synth", "a texture is missing or bound twice (%d, %d); not synthesising", i, j);
                    }
                    return false;
                }
    }
    const auto flow_sample = use_flow && !ctx_.flow_linear() ? PL_TEX_SAMPLE_NEAREST
                                                             : PL_TEX_SAMPLE_LINEAR;

    float flow_inv[2] = {use_flow ? 1.0f / flow->width : 0.0f, use_flow ? 1.0f / flow->height : 0.0f};
    float out_size[2] = {float(a.width), float(a.height)};
    float t = p.t, conf = std::max(p.confidence, 1e-3f), uf = use_flow ? 1.0f : 0.0f;
    float still = use_flow ? std::max(p.still, 0.0f) : 0.0f;
    float um = use_mid ? 1.0f : 0.0f;

    pl_shader_desc descs[7] = {};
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
    descs[4].desc = {.name = "flow_mid0", .type = PL_DESC_SAMPLED_TEX};
    descs[4].binding = {.object = fm0, .address_mode = PL_TEX_ADDRESS_CLAMP, .sample_mode = flow_sample};
    descs[5].desc = {.name = "flow_mid1", .type = PL_DESC_SAMPLED_TEX};
    descs[5].binding = {.object = fm1, .address_mode = PL_TEX_ADDRESS_CLAMP, .sample_mode = flow_sample};
    descs[6].desc = {.name = "flow_mask", .type = PL_DESC_SAMPLED_TEX};
    descs[6].binding = {.object = fmk, .address_mode = PL_TEX_ADDRESS_CLAMP, .sample_mode = flow_sample};

    // The midpoint path's fallback is off at 0 (the vector path never is).
    float mid_conf = use_mid ? std::clamp(p.confidence, 0.0f, 1.0f) : 0.0f;
    float in_light = p.linear ? 1.0f : 0.0f;
    pl_shader_var vars[9] = {
        {.var = pl_var_vec2("flow_inv"), .data = flow_inv},
        {.var = pl_var_vec2("out_size"), .data = out_size},
        {.var = pl_var_float("t_val"), .data = &t, .dynamic = true},
        {.var = pl_var_float("conf"), .data = &conf},
        {.var = pl_var_float("use_flow"), .data = &uf},
        {.var = pl_var_float("still_px"), .data = &still},
        {.var = pl_var_float("use_mid"), .data = &um},
        {.var = pl_var_float("mid_conf"), .data = &mid_conf},
        {.var = pl_var_float("in_light"), .data = &in_light},
    };

    pl_shader sh = pl_dispatch_begin(ctx_.dispatch());
    pl_custom_shader cs{};
    cs.description = "kestrel frame synthesis";
    cs.header = kSynthHeader;
    cs.body = kSynthBody;
    cs.input = PL_SHADER_SIG_NONE;
    cs.output = PL_SHADER_SIG_COLOR;
    cs.descriptors = descs;
    cs.num_descriptors = 7;
    cs.variables = vars;
    cs.num_variables = 9;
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
