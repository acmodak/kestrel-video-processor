// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/pipeline.hpp"

#include "analysis/look.hpp"
#include "analysis/tone_curve.hpp"
#include "core/log.hpp"
#include "io/cube_lut.hpp"

#include <libplacebo/filters.h>
#include <libplacebo/shaders/custom.h>
#include <libplacebo/shaders/colorspace.h>
#include <libplacebo/shaders/sampling.h>
#include <libplacebo/tone_mapping.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

#ifndef PL_KESTREL_INTENSITY_TONE_MAP
#error "libplacebo without Kestrel's patch (highlights would change colour): run scripts/build-placebo.sh deps/placebo"
#endif

namespace kestrel {

Pipeline::Pipeline(GpuContext &ctx) : ctx_(ctx), ai_(ctx), warp_(std::make_unique<WarpPass>(ctx))
{
    look_hook_.stages = PL_HOOK_PRE_OUTPUT; // after tone/gamut mapping, before the calibration LUT and dither
    look_hook_.input = PL_HOOK_SIG_COLOR;
    look_hook_.priv = this;
    look_hook_.hook = &Pipeline::look_hook;
    look_hook_.signature = 0x6b65737472656c31ull; // "kestrel1": stable id (libplacebo disables hooks by it on error)
}

// Runs on the render thread inside pl_render_image: adds the look controls to
// the shader being built. `color` there is in the output colour space.
pl_hook_res Pipeline::look_hook(void *priv, const pl_hook_params *params)
{
    auto *self = static_cast<Pipeline *>(priv);
    const LookSettings &l = self->s_.look;
    pl_hook_res res{};
    res.output = PL_HOOK_SIG_COLOR;
    res.sh = params->sh;
    res.repr = params->repr;
    res.color = params->color;
    res.components = params->components;
    res.rect = params->rect;

    const pl_color_space &cs = params->color;
    pl_matrix3x3 xyz = pl_get_rgb2xyz_matrix(pl_raw_primaries_get(cs.primaries ? cs.primaries : PL_COLOR_PRIM_BT_709));
    float luma[3] = {xyz.m[1][0], xyz.m[1][1], xyz.m[1][2]};
    const LookDomain d = look_domain(self->s_.display.black_nits, self->s_.display.peak_nits);
    float dom[3] = {d.black_pq, d.white_pq, d.mid};
    float k[4] = {l.shadows, l.contrast, l.saturation, l.highlight_desat};
    // draw() may call the display's white by another number of nits: the
    // controls work on what the display really shows.
    float gain = cs.transfer != PL_COLOR_TRC_PQ && cs.hdr.max_luma > 0
                     ? self->s_.display.peak_nits / cs.hdr.max_luma : 1.0f;
    static const std::string body = "color.rgb *= look_gain;\n" + look_glsl_body() + "\ncolor.rgb /= look_gain;\n";
    pl_shader_var vars[] = {
        {.var = pl_var_float("look_gain"), .data = &gain, .dynamic = true},
        {.var = pl_var_vec3("look_luma"), .data = luma, .dynamic = true},
        {.var = pl_var_vec3("look_dom"), .data = dom, .dynamic = true},
        {.var = pl_var_vec4("look_k"), .data = k, .dynamic = true},
    };
    pl_custom_shader c{};
    c.description = "kestrel look";
    c.header = look_glsl_header().c_str();
    c.body = body.c_str();
    c.input = PL_SHADER_SIG_COLOR;
    c.output = PL_SHADER_SIG_COLOR;
    c.variables = vars;
    c.num_variables = 4;

    // A picture shown pixel for pixel without debanding comes with no size set,
    // which libplacebo takes for a resize: it then drops the hook for good.
    int sw = 0, sh = 0;
    if (!pl_shader_output_size(params->sh, &sw, &sh)) {
        c.output_w = std::abs(params->dst_rect.x1 - params->dst_rect.x0);
        c.output_h = std::abs(params->dst_rect.y1 - params->dst_rect.y0);
    }

    pl_shader_linearize(params->sh, &cs);
    if (!pl_shader_custom(params->sh, &c)) {
        res.failed = true;
        return res;
    }
    pl_shader_delinearize(params->sh, &cs);
    return res;
}

Pipeline::~Pipeline()
{
    pl_lut_free(&lut_);
    pl_tex_destroy(ctx_.gpu(), &inter_);
    pl_tex_destroy(ctx_.gpu(), &final_);
    pl_tex_destroy(ctx_.gpu(), &patch_tex_);
    drop_compare();
}

// Kestrel's own curve (analysis/tone_curve.hpp) as a libplacebo tone-map
// function. Its parameters travel in tone constants it does not otherwise
// use, because libplacebo keys its cached LUT on the constants (a `priv`
// pointer would not invalidate the cache): exposure = scene gain,
// linear_knee = knee, spline_contrast = steepness.
static void kestrel_map(float *lut, const pl_tone_map_params *p)
{
    CurveParams cp;
    cp.display_peak_nits = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, p->output_max);
    cp.gain = p->constants.exposure;
    cp.knee = p->constants.linear_knee;
    cp.steepness = p->constants.spline_contrast;
    const float peak = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, p->input_max);
    for (size_t i = 0; i < p->lut_size; i++)
        lut[i] = tone_curve_pq(lut[i], peak, cp);
}

static const pl_tone_map_function kestrel_curve = {
    .name = "kestrel",
    .description = "Kestrel",
    .scaling = PL_HDR_PQ,
    .map = kestrel_map,
};

static void set_kestrel_constants(pl_tone_map_constants &c, const ToneMapSettings &t, float display_nits,
                                  float scene_target_nits)
{
    c.exposure = scene_target_nits > display_nits ? display_nits / scene_target_nits : 1.0f;
    c.linear_knee = t.knee;
    c.spline_contrast = t.steepness;
}

static const pl_tone_map_function *curve_by_name(const std::string &n)
{
    if (n == "kestrel") return &kestrel_curve;
    if (n == "bt2390") return &pl_tone_map_bt2390;
    if (n == "bt2446a") return &pl_tone_map_bt2446a;
    if (n == "st2094_40") return &pl_tone_map_st2094_40;
    if (n == "reinhard") return &pl_tone_map_reinhard;
    if (n == "mobius") return &pl_tone_map_mobius;
    if (n == "hable") return &pl_tone_map_hable;
    if (n == "clip") return &pl_tone_map_clip;
    return &pl_tone_map_spline;
}

// The darkest level sent to the display. HDR10 names absolute levels, so black
// is sent as black and the display shows the darkest it can: sending the
// measured level would lift it (0.005 nits is code 77, not 64). libplacebo
// takes 0 as "not given" and assumes a 1000:1 display, which crushes shadows;
// PL_COLOR_HDR_BLACK is its value for true black.
static float output_black(const DisplaySettings &d)
{
    return d.output == "hdr10" ? PL_COLOR_HDR_BLACK : std::max(d.black_nits, PL_COLOR_HDR_BLACK);
}

static pl_color_space color_for(const DisplaySettings &d)
{
    pl_color_space c{};
    if (d.output == "hdr10") {
        c.primaries = PL_COLOR_PRIM_BT_2020;
        c.transfer = PL_COLOR_TRC_PQ;
    } else {
        c.primaries = d.output == "sdr_bt709" ? PL_COLOR_PRIM_BT_709 : PL_COLOR_PRIM_BT_2020;
        c.transfer = d.gamma == "2.2"   ? PL_COLOR_TRC_GAMMA22
                     : d.gamma == "2.4" ? PL_COLOR_TRC_GAMMA24
                                        : PL_COLOR_TRC_BT_1886;
    }
    c.hdr.max_luma = d.peak_nits;
    c.hdr.min_luma = output_black(d);
    // The display's real gamut inside its container: colours are gamut-mapped into it.
    enum pl_color_primaries real = d.primaries == "bt709" ? PL_COLOR_PRIM_BT_709
                                   : d.primaries == "p3"  ? PL_COLOR_PRIM_DISPLAY_P3
                                                          : PL_COLOR_PRIM_BT_2020;
    c.hdr.prim = *pl_raw_primaries_get(real);
    return c;
}

void Pipeline::configure(const Settings &s)
{
    s_ = s;
    upscaler_ = pl_find_filter_config(s.scaling.upscaler.c_str(), PL_FILTER_UPSCALING);
    downscaler_ = pl_find_filter_config(s.scaling.downscaler.c_str(), PL_FILTER_DOWNSCALING);
    if (!upscaler_) upscaler_ = &pl_filter_ewa_lanczossharp;
    if (!downscaler_) downscaler_ = &pl_filter_mitchell;
    ai_.configure(s.scaling, ai_context_);
    curve_ = curve_by_name(s.tonemap.curve);
    out_color_ = color_for(s.display);

    // HDR10 has its own LUT when one is set (a LUT is made for one signal).
    const auto &cal = s.calibration;
    std::string want = !cal.enabled ? std::string()
                       : s.display.output == "hdr10" && !cal.lut3d_path_hdr.empty() ? cal.lut3d_path_hdr
                                                                                    : cal.lut3d_path;
    if (want != lut_path_) {
        pl_lut_free(&lut_);
        lut_path_ = want;
        if (!want.empty()) {
            CubeLut cl;
            std::string err;
            if (load_cube(want, cl, &err)) {
                lut_ = pl_lut_parse_cube(ctx_.log(), cl.text.data(), cl.text.size());
                KLOGI("pipeline", "3D LUT %s: %d^3 %s", want.c_str(), cl.size, lut_ ? "loaded" : "rejected");
            } else {
                KLOGE("pipeline", "3D LUT %s: %s", want.c_str(), err.c_str());
            }
        }
    }
    configured_ = true;
}

void Pipeline::note_gamut(pl_color_primaries g)
{
    if (g == last_gamut_)
        return;
    last_gamut_ = g;
    KLOGI("pipeline", "the picture's colours reach: %s", pl_color_primaries_name(g));
}

// The film as make_working hands it to libplacebo: a PQ film without its
// mastering range. PQ says how bright each level is, and nothing is to be tone
// mapped yet; told that the film's black is 0.005 nits and the working format's
// 0, libplacebo bends the whole range to fit (4 % darker at 90 nits). HLG and
// SDR keep theirs: their levels mean nothing without it.
static pl_frame as_stored(const pl_frame &src)
{
    pl_frame f = src;
    if (f.color.transfer == PL_COLOR_TRC_PQ) {
        f.color.hdr = {};
        f.color.hdr.max_luma = 10000.0f;
        f.color.hdr.min_luma = PL_COLOR_HDR_BLACK;
    }
    return f;
}

// The brightest level the working picture is said to hold. libplacebo fits HLG
// to the peak it is given, which also sets HLG's gamma: with 10,000 nits that is
// 1.7 in place of 1.2, and the mid-tones come out far too dark. So HLG is made
// for its reference display; everything else keeps all of PQ.
static float working_peak(const pl_color_space &film)
{
    return film.transfer == PL_COLOR_TRC_HLG ? PL_COLOR_HLG_PEAK : 10000.0f;
}

bool Pipeline::make_working(const pl_frame &src, WorkingFrame &out)
{
    int w = int(src.crop.x1 - src.crop.x0 + 0.5f), h = int(src.crop.y1 - src.crop.y0 + 0.5f);
    if (w <= 0 || h <= 0) {
        // No crop given: use the first plane's size.
        w = src.planes[0].texture->params.w;
        h = src.planes[0].texture->params.h;
    }
    // A frame the AI upscaler can't do is made the normal way instead.
    if (ai_.wanted(src, w, h) && make_enlarged(src, w, h, out))
        return true;
    if (!tex_ensure(ctx_.gpu(), &out.tex, tex_desc(w, h, ctx_.fmt_working(), true, true)))
        return false;
    out.width = w;
    out.height = h;
    out.scale = 1;
    out.gamut = film_gamut(src.color);
    note_gamut(out.gamut);
    pl_frame dst = working_pl_frame(out);
    dst.color.hdr.max_luma = working_peak(src.color); // nothing is tone mapped here
    dst.color.hdr.min_luma = PL_COLOR_HDR_BLACK;
    pl_render_params rp = pl_render_default_params;
    rp.upscaler = &pl_filter_bilinear;
    rp.downscaler = &pl_filter_bilinear;
    rp.plane_upscaler = &pl_filter_ewa_lanczos;
    rp.dither_params = nullptr;
    rp.deband_params = nullptr;
    ctx_.time_render(rp, GpuStage::Upload);
    const pl_frame film = as_stored(src);
    return pl_render_image(ctx_.renderer(), &film, &dst, &rp);
}

// make_working at twice the size, the luma enlarged by the AI upscaler and the
// colour planes by the normal scaler.
bool Pipeline::make_enlarged(const pl_frame &src, int w, int h, WorkingFrame &out)
{
    if (!tex_ensure(ctx_.gpu(), &out.tex, tex_desc(2 * w, 2 * h, ctx_.fmt_working(), true, true)))
        return false;
    out.width = 2 * w;
    out.height = 2 * h;
    out.scale = 2;
    out.gamut = film_gamut(src.color);
    note_gamut(out.gamut);
    pl_frame dst = working_pl_frame(out);
    dst.color.hdr.max_luma = working_peak(src.color);
    dst.color.hdr.min_luma = PL_COLOR_HDR_BLACK;
    pl_render_params rp = pl_render_default_params;
    rp.upscaler = upscaler_; // only for a shader that enlarges less than twice
    rp.downscaler = &pl_filter_bilinear;
    rp.plane_upscaler = &pl_filter_ewa_lanczos;
    rp.dither_params = nullptr;
    rp.deband_params = nullptr;
    return ai_.render(as_stored(src), dst, rp);
}

bool Pipeline::rescale_working(WorkingFrame &w, int scale)
{
    WorkingFrame to{nullptr, w.film_w() * scale, w.film_h() * scale, scale, w.gamut};
    if (!tex_ensure(ctx_.gpu(), &to.tex, tex_desc(to.width, to.height, ctx_.fmt_working(), true, true)))
        return false;
    pl_frame a = working_pl_frame(w), b = working_pl_frame(to);
    pl_render_params rp = pl_render_default_params;
    rp.upscaler = upscaler_;
    rp.downscaler = downscaler_;
    rp.dither_params = nullptr;
    rp.deband_params = nullptr;
    if (!pl_render_image(ctx_.renderer(), &a, &b, &rp)) {
        pl_tex_destroy(ctx_.gpu(), &to.tex);
        return false;
    }
    pl_tex_destroy(ctx_.gpu(), &w.tex);
    w = to;
    return true;
}

std::vector<float> Pipeline::sample_curve(const Settings &s, float target, float scene_target,
                                         const std::vector<float> &x)
{
    pl_tone_map_params p{};
    p.function = s.tonemap.enabled ? curve_by_name(s.tonemap.curve) : &pl_tone_map_clip;
    p.constants = {PL_TONE_MAP_CONSTANTS};
    p.constants.knee_offset = s.tonemap.knee_offset;
    if (p.function == &kestrel_curve)
        set_kestrel_constants(p.constants, s.tonemap, s.display.peak_nits, scene_target);
    p.input_scaling = PL_HDR_NITS;
    p.output_scaling = PL_HDR_NITS;
    p.input_min = 0.0f;
    p.input_max = std::max(target, s.display.peak_nits);
    p.output_min = output_black(s.display);
    p.output_max = s.display.peak_nits;
    std::vector<float> out;
    out.reserve(x.size());
    const LookDomain dom = look_domain(s.display.black_nits, s.display.peak_nits);
    for (float v : x)
        out.push_back(look_tone_nits(pl_tone_map_sample(std::min(v, p.input_max), &p), s.look, dom));
    return out;
}

bool Pipeline::needs_post(const Placement &p) const
{
    return p.needs_warp || p.num_masks > 0 || warp_->has_subtitles() || warp_->has_osd();
}

void Pipeline::update_warp(const Placement &p, const GeometrySettings &g, int out_w, int out_h)
{
    warp_->set_map(build_warp_map(p, g, out_w, out_h), warp_params_for(g, s_.display.output == "hdr10"));
}

bool Pipeline::draw(const WorkingFrame &src, bool source_is_hdr, const ToneDecision &d, const Placement &p,
                    pl_frame dst, bool dither, bool timed) const
{
    pl_frame image = working_pl_frame(src);
    const float k = float(src.scale); // placement counts in film pixels
    image.crop = {p.src.x0 * k, p.src.y0 * k, p.src.x1 * k, p.src.y1 * k};

    // Say which colours the film can hold, so that those the display can show are
    // left alone: libplacebo pulls the rest in by how far the *source's* gamut
    // reaches. Not needed (and nothing changes) for a BT.2020 display.
    if (s_.display.primaries != "bt2020" && src.gamut != PL_COLOR_PRIM_BT_2020)
        image.color.hdr.prim = *pl_raw_primaries_get(src.gamut);

    pl_color_map_params cmap = pl_color_map_default_params;
    cmap.contrast_recovery = s_.tonemap.contrast_recovery;
    cmap.tone_constants.knee_offset = s_.tonemap.knee_offset;
    cmap.film_strength = -1.0f; // tone map the intensity only (third_party/libplacebo)
    cmap.metadata = PL_HDR_METADATA_HDR10; // use our max_luma, not the stream's
    cmap.gamut_constants.perceptual_strength = s_.look.gamut_compress;
    if (source_is_hdr && s_.tonemap.enabled) {
        image.color.hdr.max_luma = d.target_peak_nits;
        image.color.hdr.min_luma = 0.0f;
        cmap.tone_mapping_function = curve_;
        if (curve_ == &kestrel_curve)
            set_kestrel_constants(cmap.tone_constants, s_.tonemap, s_.display.peak_nits, d.scene_target_nits);
    } else {
        // SDR (or tone mapping off): white to the display's white.
        image.color.hdr.max_luma = source_is_hdr ? 10000.0f : PL_COLOR_SDR_WHITE;
        cmap.tone_mapping_function = source_is_hdr ? &pl_tone_map_clip : &pl_tone_map_linear;
        // On an SDR output dimmer than SDR white (203 nits), call the display's
        // white SDR white instead of mapping one to the other: the levels sent
        // are relative, so it is only a name. libplacebo's linear map is linear in
        // PQ, not in light: it brightened mid-tones and shifted colours.
        const float up = PL_COLOR_SDR_WHITE / std::max(dst.color.hdr.max_luma, 1.0f);
        if (!source_is_hdr && dst.color.transfer != PL_COLOR_TRC_PQ && up > 1.0f) {
            dst.color.hdr.max_luma = PL_COLOR_SDR_WHITE;
            if (dst.color.hdr.min_luma > PL_COLOR_HDR_BLACK)
                dst.color.hdr.min_luma *= up;
        }
    }

    pl_render_params params = pl_render_default_params;
    params.upscaler = upscaler_;
    params.downscaler = downscaler_;
    params.antiringing_strength = s_.scaling.antiringing;
    // Deband without the library's added grain: on a 10-bit source the grain is
    // all that would show.
    static const pl_deband_params deband = [] {
        pl_deband_params d = pl_deband_default_params;
        d.grain = 0;
        return d;
    }();
    params.deband_params = s_.scaling.deband ? &deband : nullptr;
    params.color_map_params = &cmap;
    params.peak_detect_params = nullptr; // the look-ahead tracker decides the peak
    params.dither_params = dither ? &pl_dither_default_params : nullptr;
    if (s_.look.any_adjust()) {
        params.hooks = look_hooks_;
        params.num_hooks = 1;
    }
    if (timed)
        ctx_.time_render(params, GpuStage::Render);

    dst.crop = {p.dst.x0, p.dst.y0, p.dst.x1, p.dst.y1};
    if (lut_) {
        dst.lut = lut_;
        dst.lut_type = PL_LUT_NATIVE;
    }
    return pl_render_image(ctx_.renderer(), &image, &dst, &params);
}

void Pipeline::drop_compare()
{
    pl_tex_destroy(ctx_.gpu(), &cmp_b_);
    pl_tex_destroy(ctx_.gpu(), &cmp_out_);
}

// inter_ (side A) and cmp_b_ (side B) -> cmp_out_, which then becomes inter_.
bool Pipeline::join_compare(const Placement &p, const CompareLine &l, int ow, int oh)
{
    pl_gpu gpu = ctx_.gpu();
    if (!tex_ensure(gpu, &cmp_out_, tex_desc(ow, oh, ctx_.fmt_working(), true, true)))
        return false;
    float line[4] = {l.x, l.half_width, p.dst.y0, p.dst.y1};
    // Mid grey in whatever the output encodes (SDR gamma or PQ: ~18 % / ~90 nits).
    float grey = 0.5f;
    pl_shader_desc descs[2] = {};
    descs[0].desc = {.name = "cmp_a", .type = PL_DESC_SAMPLED_TEX};
    descs[0].binding = {.object = inter_, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = PL_TEX_SAMPLE_NEAREST};
    descs[1].desc = {.name = "cmp_b", .type = PL_DESC_SAMPLED_TEX};
    descs[1].binding = {.object = cmp_b_, .address_mode = PL_TEX_ADDRESS_CLAMP,
                        .sample_mode = PL_TEX_SAMPLE_NEAREST};
    pl_shader_var vars[] = {
        {.var = pl_var_vec4("cmp_line"), .data = line, .dynamic = true},
        {.var = pl_var_float("cmp_grey"), .data = &grey},
    };
    pl_shader sh = pl_dispatch_begin(ctx_.dispatch());
    pl_custom_shader cs{};
    cs.description = "kestrel compare";
    cs.body = R"(
        ivec2 px = ivec2(gl_GlobalInvocationID.xy);
        vec2 c = vec2(px) + 0.5;
        color = c.x < cmp_line.x ? texelFetch(cmp_a, px, 0) : texelFetch(cmp_b, px, 0);
        if (abs(c.x - cmp_line.x) < cmp_line.y && c.y >= cmp_line.z && c.y < cmp_line.w)
            color = vec4(vec3(cmp_grey), 1.0);
    )";
    cs.input = PL_SHADER_SIG_NONE;
    cs.output = PL_SHADER_SIG_COLOR;
    cs.descriptors = descs;
    cs.num_descriptors = 2;
    cs.variables = vars;
    cs.num_variables = 2;
    cs.compute = true;
    cs.output_w = ow;
    cs.output_h = oh;
    if (!pl_shader_custom(sh, &cs)) {
        pl_dispatch_abort(ctx_.dispatch(), &sh);
        return false;
    }
    if (!dispatch_run(ctx_.dispatch(), &sh, cmp_out_))
        return false;
    std::swap(inter_, cmp_out_);
    return true;
}

bool Pipeline::render(const WorkingFrame &src, bool source_is_hdr, const ToneDecision &d,
                      const Placement &p, const pl_frame &target_in, const CompareView *cmp)
{
    pl_gpu gpu = ctx_.gpu();
    const bool split = cmp && cmp->b && cmp->b_src && cmp->b_src->tex;
    const bool post = split || needs_post(p);
    last_post_ms_ = 0;
    if (!post)
        return draw(src, source_is_hdr, d, p, target_in, true, true);

    // Render into an output-sized intermediate in the output encoding, then warp.
    pl_tex tgt_tex = target_in.planes[0].texture;
    const int ow = tgt_tex->params.w, oh = tgt_tex->params.h;
    if (!tex_ensure(gpu, &inter_, tex_desc(ow, oh, ctx_.fmt_working(), true, true)))
        return false;
    // Where each side goes: both the full-size picture (cut at the line), or
    // each whole in its half of the screen.
    Placement pa = p, pb = p;
    CompareLine line;
    if (split) {
        line = compare_line(p, cmp->split, ow);
        if (!cmp->line)
            line.half_width = 0;
        if (cmp->whole) {
            line.x = (p.screen.x0 + p.screen.x1) / 2;
            pa = compare_half(p, false, line.half_width);
            pb = compare_half(p, true, line.half_width);
        }
    }
    // Dither once, at the end.
    if (!draw(src, source_is_hdr, d, pa, inter_frame(target_in), false, true))
        return false;
    const auto t_post = std::chrono::steady_clock::now();
    if (split) {
        if (!tex_ensure(gpu, &cmp_b_, tex_desc(ow, oh, ctx_.fmt_working(), true, true)))
            return false;
        pl_frame b = inter_frame(target_in);
        b.planes[0].texture = cmp_b_;
        if (cmp->unprocessed && b.color.transfer == PL_COLOR_TRC_PQ) {
            // Sending HDR10: pass the film's levels on as they are, not clipped
            // to this display's peak or gamut.
            b.color.hdr = {};
            b.color.hdr.max_luma = 10000.0f;
        }
        if (!cmp->b->draw(*cmp->b_src, source_is_hdr, d, pb, b, false, false) ||
            !join_compare(pa, line, ow, oh))
            return false;
    }
    const bool ok = warp_to_target(target_in, p);
    last_post_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_post).count();
    return ok;
}

bool Pipeline::render_patch(const pl_frame &target_in, const float fg[3], const float bg[3], const float rect[4],
                            bool apply_lut)
{
    pl_gpu gpu = ctx_.gpu();
    pl_tex tgt_tex = target_in.planes[0].texture;
    const int ow = tgt_tex->params.w, oh = tgt_tex->params.h;
    // 32-bit float where possible, so 10- and 12-bit code values stay exact.
    pl_fmt f = pl_find_named_fmt(gpu, "rgba32f");
    if (!f || !(f->caps & PL_FMT_CAP_STORABLE))
        f = ctx_.fmt_working();
    if (!tex_ensure(gpu, &patch_tex_, tex_desc(ow, oh, f, true, true)))
        return false;
    float out_size[2] = {float(ow), float(oh)};
    float fgv[3] = {fg[0], fg[1], fg[2]}, bgv[3] = {bg[0], bg[1], bg[2]};
    float r[4] = {rect[0], rect[1], rect[0] + rect[2], rect[1] + rect[3]};
    pl_shader_var vars[] = {
        {.var = pl_var_vec2("out_size"), .data = out_size},
        {.var = pl_var_vec3("patch_fg"), .data = fgv},
        {.var = pl_var_vec3("patch_bg"), .data = bgv},
        {.var = pl_var_vec4("patch_rect"), .data = r},
    };
    pl_shader sh = pl_dispatch_begin(ctx_.dispatch());
    pl_custom_shader cs{};
    cs.description = "kestrel calibration patch";
    cs.body = R"(
        vec2 p = (vec2(gl_GlobalInvocationID.xy) + 0.5) / out_size;
        bool in_patch = p.x >= patch_rect.x && p.y >= patch_rect.y && p.x < patch_rect.z && p.y < patch_rect.w;
        color = vec4(in_patch ? patch_fg : patch_bg, 1.0);
    )";
    cs.input = PL_SHADER_SIG_NONE;
    cs.output = PL_SHADER_SIG_COLOR;
    cs.variables = vars;
    cs.num_variables = 4;
    cs.compute = true;
    cs.output_w = ow;
    cs.output_h = oh;
    if (!pl_shader_custom(sh, &cs)) {
        pl_dispatch_abort(ctx_.dispatch(), &sh);
        return false;
    }
    if (!dispatch_run(ctx_.dispatch(), &sh, patch_tex_))
        return false;
    // The patch values are already in the output's encoding: copy them across
    // unchanged (same colour space on both sides), optionally through the LUT.
    pl_frame fin{};
    fin.num_planes = 1;
    fin.planes[0].texture = patch_tex_;
    fin.planes[0].components = 3;
    for (int i = 0; i < 3; i++)
        fin.planes[0].component_mapping[i] = i;
    fin.repr = pl_color_repr_rgb;
    fin.color = target_in.color;
    fin.crop = {0, 0, float(ow), float(oh)};
    pl_frame tgt = target_in;
    tgt.crop = {0, 0, float(ow), float(oh)};
    if (apply_lut && lut_) {
        tgt.lut = lut_;
        tgt.lut_type = PL_LUT_NATIVE;
    }
    pl_render_params copy = pl_render_default_params;
    copy.color_map_params = &pl_color_map_default_params;
    copy.deband_params = nullptr;
    copy.peak_detect_params = nullptr;
    return pl_render_image(ctx_.renderer(), &fin, &tgt, &copy);
}

pl_frame Pipeline::inter_frame(const pl_frame &target_in) const
{
    pl_frame inter{};
    inter.num_planes = 1;
    inter.planes[0].texture = inter_;
    inter.planes[0].components = 3;
    for (int i = 0; i < 3; i++)
        inter.planes[0].component_mapping[i] = i;
    inter.repr = pl_color_repr_rgb;
    inter.color = target_in.color;
    return inter;
}

bool Pipeline::render_pattern(const Placement &p, const pl_frame &target_in)
{
    pl_gpu gpu = ctx_.gpu();
    pl_tex tgt_tex = target_in.planes[0].texture;
    if (!tex_ensure(gpu, &inter_, tex_desc(tgt_tex->params.w, tgt_tex->params.h, ctx_.fmt_working(), true, true)))
        return false;
    pl_tex_clear(gpu, inter_, (const float[4]){0, 0, 0, 1});
    return warp_to_target(target_in, p);
}

void Pipeline::set_subtitles(const SubImage &img) { warp_->set_subtitles(img); }
void Pipeline::set_osd(const SubImage &img) { warp_->set_osd(img); }

bool Pipeline::warp_to_target(const pl_frame &target_in, const Placement &p)
{
    pl_gpu gpu = ctx_.gpu();
    {
        // Subtitles are encoded for whatever actually goes down the cable.
        const pl_color_space &cs = target_in.color;
        SubColor sc;
        sc.pq = cs.transfer == PL_COLOR_TRC_PQ;
        sc.gamma = cs.transfer == PL_COLOR_TRC_GAMMA22 || cs.transfer == PL_COLOR_TRC_SRGB ? 2.2f : 2.4f;
        float nits = s_.subtitles.nits;
        sc.scale = sc.pq ? nits / 10000.0f : std::min(nits / std::max(s_.display.peak_nits, 1.0f), 1.0f);
        const float osd_nits = 100.0f; // readable, never glaring
        sc.osd_scale = sc.pq ? osd_nits / 10000.0f : std::min(osd_nits / std::max(s_.display.peak_nits, 1.0f), 1.0f);
        pl_matrix3x3 m = pl_get_color_mapping_matrix(pl_raw_primaries_get(PL_COLOR_PRIM_BT_709),
                                                     pl_raw_primaries_get(cs.primaries ? cs.primaries
                                                                                       : PL_COLOR_PRIM_BT_709),
                                                     PL_INTENT_RELATIVE_COLORIMETRIC);
        for (int r = 0; r < 3; r++)
            for (int k = 0; k < 3; k++)
                sc.mat[r * 3 + k] = m.m[r][k];
        warp_->set_sub_color(sc);
    }
    pl_tex tgt_tex = target_in.planes[0].texture;
    const int ow = tgt_tex->params.w, oh = tgt_tex->params.h;
    const bool direct = target_in.num_planes == 1 && tgt_tex->params.storable &&
                        target_in.repr.sys == PL_COLOR_SYSTEM_RGB;
    if (direct)
        return warp_->run(inter_, tgt_tex, p);

    if (!tex_ensure(gpu, &final_, tex_desc(ow, oh, ctx_.fmt_working(), true, true)))
        return false;
    if (!warp_->run(inter_, final_, p))
        return false;
    // Copy into the real target (swapchain / YUV planes), same colour space.
    pl_frame fin = inter_frame(target_in);
    fin.planes[0].texture = final_;
    fin.crop = {0, 0, float(ow), float(oh)};
    fin.lut = nullptr;
    pl_frame tgt = target_in;
    tgt.crop = {0, 0, float(ow), float(oh)};
    pl_render_params copy = pl_render_default_params;
    copy.color_map_params = &pl_color_map_default_params;
    ctx_.time_render(copy, GpuStage::Warp);
    return pl_render_image(ctx_.renderer(), &fin, &tgt, &copy);
}

} // namespace kestrel
