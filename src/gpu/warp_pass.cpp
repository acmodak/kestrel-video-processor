// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/warp_pass.hpp"

#include "core/log.hpp"

#include <libplacebo/shaders/custom.h>

namespace kestrel {

WarpParams warp_params_for(const GeometrySettings &g, bool hdr_output)
{
    WarpParams w;
    if (g.enabled) {
        w.red_px[0] = g.red_x;
        w.red_px[1] = g.red_y;
        w.blue_px[0] = g.blue_x;
        w.blue_px[1] = g.blue_y;
    }
    w.pattern = g.pattern == "grid" ? 1 : g.pattern == "points" ? 2 : g.pattern == "convergence" ? 3 : 0;
    w.focus = g.pattern_focus;
    w.grid_cols = g.enabled ? g.grid_cols : 0;
    w.grid_rows = g.enabled ? g.grid_rows : 0;
    // Zone points are kept for the pattern (to mark the selected one) even
    // when correction is off; their shifts only apply when it is on.
    w.conv_cols = g.conv_cols;
    w.conv_rows = g.conv_rows;
    if (g.enabled)
        w.conv = g.conv;
    else
        w.conv.assign(g.conv.size(), 0.0f);
    // Pattern white: about 200 nits on an HDR10 output (PQ 0.58), near full
    // white on SDR, so thin lines are easy to see without glare.
    w.white = hdr_output ? 0.58f : 0.9f;
    return w;
}

WarpPass::~WarpPass()
{
    pl_tex_destroy(ctx_.gpu(), &map_);
    pl_tex_destroy(ctx_.gpu(), &conv_);
    pl_tex_destroy(ctx_.gpu(), &sub_);
    pl_tex_destroy(ctx_.gpu(), &osd_);
}

bool WarpPass::upload_overlay(pl_tex *t, const SubImage &img, float rect[4])
{
    if (img.empty())
        return false;
    pl_fmt f = pl_find_named_fmt(ctx_.gpu(), "rgba8");
    if (!f || !tex_ensure(ctx_.gpu(), t, tex_desc(img.w, img.h, f, false, false, true)) ||
        !tex_upload(ctx_.gpu(), *t, img.rgba.data())) {
        KLOGE("warp", "cannot upload an overlay");
        return false;
    }
    rect[0] = float(img.x);
    rect[1] = float(img.y);
    rect[2] = float(img.x + img.w);
    rect[3] = float(img.y + img.h);
    return true;
}

void WarpPass::set_subtitles(const SubImage &img) { sub_on_ = upload_overlay(&sub_, img, sub_rect_); }
void WarpPass::set_osd(const SubImage &img) { osd_on_ = upload_overlay(&osd_, img, osd_rect_); }

void WarpPass::set_map(const WarpMap &m, const WarpParams &wp)
{
    wp_ = wp;
    if (!tex_ensure(ctx_.gpu(), &map_, tex_desc(m.grid_w, m.grid_h, ctx_.fmt_flow(), false, false, true))) {
        KLOGE("warp", "cannot create the warp map texture");
        return;
    }
    gw_ = m.grid_w;
    gh_ = m.grid_h;
    tex_upload(ctx_.gpu(), map_, m.uv.data());

    // Zone convergence points (a 1 x 1 zero stand-in when there are none).
    const bool zones = wp.conv_cols >= 2 && wp.conv_rows >= 2 && wp.conv.size() == size_t(wp.conv_cols) * wp.conv_rows * 4;
    std::vector<float> want = zones ? wp.conv : std::vector<float>(4, 0.0f);
    const int cw = zones ? wp.conv_cols : 1, ch = zones ? wp.conv_rows : 1;
    conv_any_ = false;
    for (float f : want)
        conv_any_ = conv_any_ || f != 0.0f;
    if (!conv_ || want != conv_up_ || conv_->params.w != cw || conv_->params.h != ch) {
        pl_fmt f = pl_find_named_fmt(ctx_.gpu(), "rgba32f");
        if (!f || !tex_ensure(ctx_.gpu(), &conv_, tex_desc(cw, ch, f, false, false, true)) ||
            !tex_upload(ctx_.gpu(), conv_, want.data())) {
            KLOGE("warp", "cannot upload the convergence zones");
            conv_any_ = false;
            return;
        }
        conv_up_ = want;
    }
}

static const char *kWarpHeader = R"(
// Catmull-Rom bicubic sampling of the intermediate, so the warp adds no blur
// beyond what the geometry demands.
vec4 cubic_w(float f) {
    float f2 = f * f, f3 = f2 * f;
    return vec4(-0.5 * f3 + f2 - 0.5 * f,
                 1.5 * f3 - 2.5 * f2 + 1.0,
                -1.5 * f3 + 2.0 * f2 + 0.5 * f,
                 0.5 * f3 - 0.5 * f2);
}
vec3 sample_bicubic(vec2 uv) {
    vec2 px = uv * src_size - 0.5;
    vec2 base = floor(px);
    vec2 f = px - base;
    vec4 wx = cubic_w(f.x), wy = cubic_w(f.y);
    vec3 acc = vec3(0.0);
    for (int j = 0; j < 4; j++) {
        vec3 row = vec3(0.0);
        for (int i = 0; i < 4; i++) {
            ivec2 c = clamp(ivec2(base) + ivec2(i - 1, j - 1), ivec2(0), ivec2(src_size) - 1);
            row += texelFetch(src_tex, c, 0).rgb * wx[i];
        }
        acc += row * wy[j];
    }
    return acc;
}

// The warp map, interpolated by hand (float textures are not linearly
// filterable on every GPU).
vec2 map_at(vec2 o) {
    vec2 g = clamp(o / out_size, 0.0, 1.0) * (grid_size - 1.0);
    ivec2 i0 = min(ivec2(floor(g)), ivec2(grid_size) - 2);
    vec2 f = g - vec2(i0);
    vec2 a = texelFetch(warp_map, i0, 0).xy;
    vec2 b = texelFetch(warp_map, i0 + ivec2(1, 0), 0).xy;
    vec2 c = texelFetch(warp_map, i0 + ivec2(0, 1), 0).xy;
    vec2 d = texelFetch(warp_map, i0 + ivec2(1, 1), 0).xy;
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

bool in_rect(vec2 p, vec4 r) { return p.x >= r.x && p.y >= r.y && p.x < r.z && p.y < r.w; }

// Zone convergence at output position o: {red dx, red dy, blue dx, blue dy},
// bilinear between the zone points (which span the whole output).
vec4 conv_at(vec2 o) {
    if (conv_cols < 2 || conv_rows < 2)
        return vec4(0.0);
    vec2 n = vec2(conv_cols - 1, conv_rows - 1);
    vec2 g = clamp(o / out_size, 0.0, 1.0) * n;
    ivec2 i0 = min(ivec2(floor(g)), ivec2(n) - 1);
    vec2 f = g - vec2(i0);
    vec4 a = texelFetch(conv_tex, i0, 0), b = texelFetch(conv_tex, i0 + ivec2(1, 0), 0);
    vec4 c = texelFetch(conv_tex, i0 + ivec2(0, 1), 0), d = texelFetch(conv_tex, i0 + ivec2(1, 1), 0);
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// ---- alignment patterns (drawn in intermediate pixels, then warped) ----
float aaline(float d, float w) { return clamp(0.5 * w + 0.5 - abs(d), 0.0, 1.0); }
float gridlines(vec2 P, float sp, vec2 origin, float w) {
    vec2 r = P - origin;
    vec2 d = r - sp * floor(r / sp + 0.5);
    return max(aaline(d.x, w), aaline(d.y, w));
}
float ring(vec2 P, vec2 c, float r, float w) { return aaline(length(P - c) - r, w); }
float crossmark(vec2 P, vec2 c, float r, float w) {
    vec2 d = abs(P - c);
    return (d.x < r && d.y < r) ? max(aaline(d.x, w), aaline(d.y, w)) : 0.0;
}

vec3 pattern(vec2 q) {
    if (any(lessThan(q, vec2(0.0))) || any(greaterThan(q, vec2(1.0))))
        return vec3(0.0);
    vec2 S = src_size, P = q * S, C = 0.5 * S;
    float W = pattern_white;
    if (pattern_mode == 3) { // convergence: 1-pixel white crosshatch
        vec3 col = vec3(gridlines(P, 64.0, C, 1.0) * W);
        // The zone point being adjusted.
        if (focus >= 1000 && conv_cols >= 2 && conv_rows >= 2) {
            int k = focus - 1000;
            vec2 fp = vec2(k % conv_cols, k / conv_cols) / vec2(conv_cols - 1, conv_rows - 1);
            col = mix(col, vec3(1.0, 0.82, 0.2) * W, ring(P, fp * S, 44.0, 5.0));
        }
        return col;
    }

    float dim = pattern_mode == 2 ? 0.18 : 0.35;
    float minor = gridlines(P, S.y / 16.0, C, 1.0) * dim;
    vec2 e = min(P, S - P);
    float major = max(max(aaline(P.x - C.x, 3.0), aaline(P.y - C.y, 3.0)),
                      max(aaline(e.x - 1.5, 3.0), aaline(e.y - 1.5, 3.0)));
    major = max(major, ring(P, C, 0.4 * S.y, 2.0)); // must look round on the screen
    vec3 col = vec3(max(minor, major * (pattern_mode == 2 ? 0.6 : 1.0)));
    if (pattern_mode != 2)
        return col * W;

    // Keystone points: corners and edge centres.
    vec2 kn = floor(q * 2.0 + 0.5) * 0.5;
    if (kn != vec2(0.5))
        col = max(col, vec3(max(ring(P, kn * S, 26.0, 4.0), ring(P, kn * S, 6.0, 4.0))));
    // Fine grid points.
    if (grid_cols >= 2 && grid_rows >= 2) {
        vec2 n = vec2(grid_cols - 1, grid_rows - 1);
        vec2 gp = floor(q * n + 0.5) / n;
        col = max(col, vec3(0.25, 0.85, 0.8) * crossmark(P, gp * S, 14.0, 3.0));
    }
    // The point being adjusted.
    if (focus >= 0) {
        vec2 fp = vec2(-1.0);
        if (focus < 8) {
            vec2 k8[8] = vec2[8](vec2(0, 0), vec2(0.5, 0), vec2(1, 0), vec2(1, 0.5),
                                 vec2(1, 1), vec2(0.5, 1), vec2(0, 1), vec2(0, 0.5));
            fp = k8[focus];
        } else if (focus >= 100 && grid_cols >= 2) {
            int k = focus - 100;
            fp = vec2(k % grid_cols, k / grid_cols) / vec2(grid_cols - 1, grid_rows - 1);
        }
        if (fp.x >= 0.0) {
            float f = max(ring(P, fp * S, 44.0, 5.0), crossmark(P, fp * S, 60.0, 2.0));
            col = mix(col, vec3(1.0, 0.82, 0.2), f);
        }
    }
    return col * W;
}

// Subtitles: straight-alpha sRGB-like BT.709 code values, turned into the
// output's encoding at the chosen brightness, over the picture.
vec3 pq_oetf(vec3 l) {
    const float m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;
    const float c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
    vec3 y = pow(max(l, 0.0), vec3(m1));
    return pow((c1 + c2 * y) / (1.0 + c3 * y), vec3(m2));
}
vec3 encode_overlay(vec4 s, float scale) {
    vec3 lin = sub_mat * pow(s.rgb, vec3(2.2)) * scale;
    return sub_pq != 0 ? pq_oetf(lin) : pow(clamp(lin, 0.0, 1.0), vec3(1.0 / sub_gamma));
}
vec3 over_subs(vec2 P, vec3 c) {
    if (sub_on == 0 || !in_rect(P, sub_rect))
        return c;
    vec4 s = texture(sub_tex, (P - sub_rect.xy) / (sub_rect.zw - sub_rect.xy));
    return s.a > 0.0 ? mix(c, encode_overlay(s, sub_scale), s.a) : c;
}
vec3 over_osd(vec2 P, vec3 c) {
    if (osd_on == 0 || !in_rect(P, osd_rect))
        return c;
    vec4 s = texture(osd_tex, (P - osd_rect.xy) / (osd_rect.zw - osd_rect.xy));
    return s.a > 0.0 ? mix(c, encode_overlay(s, osd_scale), s.a) : c;
}

// Picture (or pattern) at output position o, with edge coverage.
vec3 shade(vec2 o) {
    vec2 q = map_at(o);
    vec2 qx = map_at(o + vec2(1.0, 0.0)) - q;  // change of q per output pixel
    vec2 qy = map_at(o + vec2(0.0, 1.0)) - q;
    // Anti-aliased picture edge: distance to the edge of the intermediate in
    // output pixels.
    vec2 dsrc = min(q, 1.0 - q) * src_size;
    vec2 per = max(vec2(length(vec2(qx.x, qy.x)), length(vec2(qx.y, qy.y))) * src_size, vec2(1e-4));
    vec2 dout = dsrc / per;
    float cov = clamp(min(dout.x, dout.y) + 0.5, 0.0, 1.0);
    if (cov <= 0.0)
        return vec3(0.0);
    if (pattern_mode > 0)
        return pattern(q) * cov;
    // Where the warp shrinks the picture, average several taps over the
    // pixel's footprint so fine detail does not alias.
    float s = max(length(qx * src_size), length(qy * src_size));
    int n = s > 2.25 ? 3 : (s > 1.25 ? 2 : 1);
    vec3 pic;
    if (n == 1) {
        pic = sample_bicubic(q);
    } else {
        vec3 acc = vec3(0.0);
        for (int j = 0; j < n; j++)
            for (int i = 0; i < n; i++) {
                vec2 t = (vec2(i, j) + 0.5) / float(n) - 0.5;
                acc += sample_bicubic(q + t.x * qx + t.y * qy);
            }
        pic = acc / float(n * n);
    }
    // Subtitles sit on the picture before the warp, so they follow the screen.
    return over_subs(q * src_size, pic) * cov;
}
)";

static const char *kWarpBody = R"(
    vec2 opx = vec2(gl_GlobalInvocationID.xy) + vec2(0.5);
    vec3 c;
    if (conv_on != 0) {
        // Each colour is drawn shifted by its convergence offset: the whole-
        // picture shift plus the zone shift at this point of the screen.
        vec4 z = conv_at(opx);
        c.r = shade(opx - red_px - z.xy).r;
        c.g = shade(opx).g;
        c.b = shade(opx - blue_px - z.zw).b;
    } else {
        c = shade(opx);
    }
    color = vec4(c, 1.0);
    if (in_rect(opx, mask0) || in_rect(opx, mask1) || in_rect(opx, mask2) || in_rect(opx, mask3))
        color.rgb = vec3(0.0);
    color.rgb = over_osd(opx, color.rgb); // the menu sits on top of everything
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
    int conv_on = (wp_.red_px[0] != 0 || wp_.red_px[1] != 0 || wp_.blue_px[0] != 0 || wp_.blue_px[1] != 0) ||
                  conv_any_;
    int conv_cols = conv_ && conv_->params.w >= 2 ? wp_.conv_cols : 0;
    int conv_rows = conv_ && conv_->params.h >= 2 ? wp_.conv_rows : 0;
    if (!conv_)
        return false;

    pl_shader_desc descs[5] = {};
    descs[0].desc = {.name = "src_tex", .type = PL_DESC_SAMPLED_TEX};
    descs[0].binding = {.object = src, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = PL_TEX_SAMPLE_NEAREST};
    descs[1].desc = {.name = "warp_map", .type = PL_DESC_SAMPLED_TEX};
    descs[1].binding = {.object = map_, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = PL_TEX_SAMPLE_NEAREST};
    // Overlay textures (1x1 stand-ins when there are none).
    for (pl_tex *t : {&sub_, &osd_}) {
        if (*t)
            continue;
        pl_fmt f = pl_find_named_fmt(ctx_.gpu(), "rgba8");
        static const uint8_t zero[4] = {0, 0, 0, 0};
        if (f && tex_ensure(ctx_.gpu(), t, tex_desc(1, 1, f, false, false, true)))
            tex_upload(ctx_.gpu(), *t, zero);
    }
    descs[4].desc = {.name = "conv_tex", .type = PL_DESC_SAMPLED_TEX};
    descs[4].binding = {.object = conv_, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = PL_TEX_SAMPLE_NEAREST};
    descs[3].desc = {.name = "osd_tex", .type = PL_DESC_SAMPLED_TEX};
    descs[3].binding = {.object = osd_, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = PL_TEX_SAMPLE_LINEAR};
    int osd_on = osd_on_;
    descs[2].desc = {.name = "sub_tex", .type = PL_DESC_SAMPLED_TEX};
    descs[2].binding = {.object = sub_, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = PL_TEX_SAMPLE_LINEAR};
    int sub_on = sub_on_ && wp_.pattern == 0, sub_pq = subc_.pq;
    // GLSL mat3 is column-major: pass the transpose of our row-major matrix.
    float mat[9];
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++)
            mat[k * 3 + r] = subc_.mat[r * 3 + k];

    pl_shader_var vars[] = {
        {.var = pl_var_vec2("out_size"), .data = out_size},
        {.var = pl_var_vec2("src_size"), .data = src_size},
        {.var = pl_var_vec2("grid_size"), .data = grid},
        {.var = pl_var_vec4("mask0"), .data = masks[0]},
        {.var = pl_var_vec4("mask1"), .data = masks[1]},
        {.var = pl_var_vec4("mask2"), .data = masks[2]},
        {.var = pl_var_vec4("mask3"), .data = masks[3]},
        {.var = pl_var_vec2("red_px"), .data = wp_.red_px},
        {.var = pl_var_vec2("blue_px"), .data = wp_.blue_px},
        {.var = pl_var_int("conv_on"), .data = &conv_on},
        {.var = pl_var_int("conv_cols"), .data = &conv_cols},
        {.var = pl_var_int("conv_rows"), .data = &conv_rows},
        {.var = pl_var_int("pattern_mode"), .data = &wp_.pattern},
        {.var = pl_var_int("focus"), .data = &wp_.focus},
        {.var = pl_var_int("grid_cols"), .data = &wp_.grid_cols},
        {.var = pl_var_int("grid_rows"), .data = &wp_.grid_rows},
        {.var = pl_var_float("pattern_white"), .data = &wp_.white},
        {.var = pl_var_int("sub_on"), .data = &sub_on},
        {.var = pl_var_int("sub_pq"), .data = &sub_pq},
        {.var = pl_var_vec4("sub_rect"), .data = sub_rect_},
        {.var = pl_var_float("sub_scale"), .data = &subc_.scale},
        {.var = pl_var_float("sub_gamma"), .data = &subc_.gamma},
        {.var = pl_var_mat3("sub_mat"), .data = mat},
        {.var = pl_var_int("osd_on"), .data = &osd_on},
        {.var = pl_var_vec4("osd_rect"), .data = osd_rect_},
        {.var = pl_var_float("osd_scale"), .data = &subc_.osd_scale},
    };

    pl_shader sh = pl_dispatch_begin(ctx_.dispatch());
    pl_custom_shader cs{};
    cs.description = "kestrel warp";
    cs.header = kWarpHeader;
    cs.body = kWarpBody;
    cs.input = PL_SHADER_SIG_NONE;
    cs.output = PL_SHADER_SIG_COLOR;
    cs.descriptors = descs;
    cs.num_descriptors = 5;
    cs.variables = vars;
    cs.num_variables = int(sizeof(vars) / sizeof(vars[0]));
    cs.compute = true;
    cs.output_w = dst->params.w;
    cs.output_h = dst->params.h;
    if (!pl_shader_custom(sh, &cs)) {
        pl_dispatch_abort(ctx_.dispatch(), &sh);
        return false;
    }
    return dispatch_run(ctx_.dispatch(), &sh, dst, ctx_.timer(GpuStage::Warp));
}

} // namespace kestrel
