// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/warp_pass.hpp"

#include "core/log.hpp"

#include <libplacebo/shaders/custom.h>

namespace kestrel {

WarpPass::~WarpPass() { pl_tex_destroy(ctx_.gpu(), &map_); }

void WarpPass::set_map(const WarpMap &m)
{
    if (!tex_ensure(ctx_.gpu(), &map_, tex_desc(m.grid_w, m.grid_h, ctx_.fmt_flow(), false, false, true))) {
        KLOGE("warp", "cannot create the warp map texture");
        return;
    }
    gw_ = m.grid_w;
    gh_ = m.grid_h;
    tex_upload(ctx_.gpu(), map_, m.uv.data());
}

// Catmull-Rom bicubic sampling of the intermediate, so the warp adds no blur
// beyond what the geometry demands.
static const char *kWarpHeader = R"(
vec4 cubic_w(float f) {
    float f2 = f * f, f3 = f2 * f;
    return vec4(-0.5 * f3 + f2 - 0.5 * f,
                 1.5 * f3 - 2.5 * f2 + 1.0,
                -1.5 * f3 + 2.0 * f2 + 0.5 * f,
                 0.5 * f3 - 0.5 * f2);
}
vec4 sample_bicubic(vec2 uv) {
    vec2 px = uv * src_size - 0.5;
    vec2 base = floor(px);
    vec2 f = px - base;
    vec4 wx = cubic_w(f.x), wy = cubic_w(f.y);
    vec4 acc = vec4(0.0);
    for (int j = 0; j < 4; j++) {
        vec4 row = vec4(0.0);
        for (int i = 0; i < 4; i++) {
            ivec2 c = clamp(ivec2(base) + ivec2(i - 1, j - 1), ivec2(0), ivec2(src_size) - 1);
            row += texelFetch(src_tex, c, 0) * wx[i];
        }
        acc += row * wy[j];
    }
    return acc;
}
bool in_rect(vec2 p, vec4 r) { return p.x >= r.x && p.y >= r.y && p.x < r.z && p.y < r.w; }
)";

static const char *kWarpBody = R"(
    vec2 opx = vec2(gl_GlobalInvocationID.xy) + vec2(0.5);
    vec2 o = opx / out_size;
    // Grid lookup (linear between grid points).
    vec2 g = (o * (grid_size - 1.0) + 0.5) / grid_size;
    vec2 q = texture(warp_map, g).xy;
    if (any(lessThan(q, vec2(0.0))) || any(greaterThan(q, vec2(1.0))))
        color = vec4(0.0, 0.0, 0.0, 1.0);
    else
        color = vec4(sample_bicubic(q).rgb, 1.0);
    if (in_rect(opx, mask0) || in_rect(opx, mask1) || in_rect(opx, mask2) || in_rect(opx, mask3))
        color.rgb = vec3(0.0);
)";

bool WarpPass::run(pl_tex src, pl_tex dst, const Placement &p)
{
    if (!map_)
        return false;
    float out_size[2] = {float(dst->params.w), float(dst->params.h)};
    float src_size[2] = {float(src->params.w), float(src->params.h)};
    float grid[2] = {float(gw_), float(gh_)};
    float masks[4][4] = {};
    for (int i = 0; i < p.num_masks && i < 4; i++) {
        masks[i][0] = p.masks[i].x0;
        masks[i][1] = p.masks[i].y0;
        masks[i][2] = p.masks[i].x1;
        masks[i][3] = p.masks[i].y1;
    }

    pl_shader_desc descs[2] = {};
    descs[0].desc = {.name = "src_tex", .type = PL_DESC_SAMPLED_TEX};
    descs[0].binding = {.object = src, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = PL_TEX_SAMPLE_NEAREST};
    descs[1].desc = {.name = "warp_map", .type = PL_DESC_SAMPLED_TEX};
    descs[1].binding = {.object = map_, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = ctx_.flow_linear() ? PL_TEX_SAMPLE_LINEAR : PL_TEX_SAMPLE_NEAREST};

    pl_shader_var vars[7] = {
        {.var = pl_var_vec2("out_size"), .data = out_size},
        {.var = pl_var_vec2("src_size"), .data = src_size},
        {.var = pl_var_vec2("grid_size"), .data = grid},
        {.var = pl_var_vec4("mask0"), .data = masks[0]},
        {.var = pl_var_vec4("mask1"), .data = masks[1]},
        {.var = pl_var_vec4("mask2"), .data = masks[2]},
        {.var = pl_var_vec4("mask3"), .data = masks[3]},
    };

    pl_shader sh = pl_dispatch_begin(ctx_.dispatch());
    pl_custom_shader cs{};
    cs.description = "kestrel warp";
    cs.header = kWarpHeader;
    cs.body = kWarpBody;
    cs.input = PL_SHADER_SIG_NONE;
    cs.output = PL_SHADER_SIG_COLOR;
    cs.descriptors = descs;
    cs.num_descriptors = 2;
    cs.variables = vars;
    cs.num_variables = 7;
    cs.compute = true;
    cs.output_w = dst->params.w;
    cs.output_h = dst->params.h;
    if (!pl_shader_custom(sh, &cs)) {
        pl_dispatch_abort(ctx_.dispatch(), &sh);
        return false;
    }
    return dispatch_run(ctx_.dispatch(), &sh, dst);
}

} // namespace kestrel
