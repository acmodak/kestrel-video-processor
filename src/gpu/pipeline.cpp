// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/pipeline.hpp"

#include "core/log.hpp"
#include "io/cube_lut.hpp"

#include <libplacebo/filters.h>
#include <libplacebo/shaders/colorspace.h>
#include <libplacebo/shaders/sampling.h>
#include <libplacebo/tone_mapping.h>

#include <cstring>

namespace kestrel {

Pipeline::Pipeline(GpuContext &ctx) : ctx_(ctx), warp_(std::make_unique<WarpPass>(ctx)) {}

Pipeline::~Pipeline()
{
    pl_lut_free(&lut_);
    pl_tex_destroy(ctx_.gpu(), &inter_);
    pl_tex_destroy(ctx_.gpu(), &final_);
}

static const pl_tone_map_function *curve_by_name(const std::string &n)
{
    if (n == "bt2390") return &pl_tone_map_bt2390;
    if (n == "bt2446a") return &pl_tone_map_bt2446a;
    if (n == "st2094_40") return &pl_tone_map_st2094_40;
    if (n == "reinhard") return &pl_tone_map_reinhard;
    if (n == "mobius") return &pl_tone_map_mobius;
    if (n == "hable") return &pl_tone_map_hable;
    if (n == "clip") return &pl_tone_map_clip;
    return &pl_tone_map_spline;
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
    c.hdr.min_luma = d.black_nits;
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
    curve_ = curve_by_name(s.tonemap.curve);
    out_color_ = color_for(s.display);

    std::string want = s.calibration.enabled ? s.calibration.lut3d_path : std::string();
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

bool Pipeline::make_working(const pl_frame &src, WorkingFrame &out)
{
    int w = int(src.crop.x1 - src.crop.x0 + 0.5f), h = int(src.crop.y1 - src.crop.y0 + 0.5f);
    if (w <= 0 || h <= 0) {
        // No crop given: use the first plane's size.
        w = src.planes[0].texture->params.w;
        h = src.planes[0].texture->params.h;
    }
    if (!tex_ensure(ctx_.gpu(), &out.tex, tex_desc(w, h, ctx_.fmt_working(), true, true)))
        return false;
    out.width = w;
    out.height = h;
    pl_frame dst = working_pl_frame(out);
    dst.color.hdr.max_luma = 10000.0f; // nothing is tone mapped here
    dst.color.hdr.min_luma = 0.0f;
    pl_render_params rp = pl_render_default_params;
    rp.upscaler = &pl_filter_bilinear;
    rp.downscaler = &pl_filter_bilinear;
    rp.plane_upscaler = &pl_filter_ewa_lanczos;
    rp.dither_params = nullptr;
    rp.deband_params = nullptr;
    return pl_render_image(ctx_.renderer(), &src, &dst, &rp);
}

std::vector<float> Pipeline::sample_curve(const Settings &s, float target, const std::vector<float> &x)
{
    pl_tone_map_params p{};
    p.function = s.tonemap.enabled ? curve_by_name(s.tonemap.curve) : &pl_tone_map_clip;
    p.constants = {PL_TONE_MAP_CONSTANTS};
    p.constants.knee_offset = s.tonemap.knee_offset;
    p.input_scaling = PL_HDR_NITS;
    p.output_scaling = PL_HDR_NITS;
    p.input_min = 0.0f;
    p.input_max = std::max(target, s.display.peak_nits);
    p.output_min = s.display.black_nits;
    p.output_max = s.display.peak_nits;
    std::vector<float> out;
    out.reserve(x.size());
    for (float v : x)
        out.push_back(pl_tone_map_sample(std::min(v, p.input_max), &p));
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

bool Pipeline::render(const WorkingFrame &src, bool source_is_hdr, const ToneDecision &d,
                      const Placement &p, const pl_frame &target_in)
{
    pl_gpu gpu = ctx_.gpu();
    pl_frame image = working_pl_frame(src);
    image.crop = {p.src.x0, p.src.y0, p.src.x1, p.src.y1};

    pl_color_map_params cmap = pl_color_map_default_params;
    cmap.contrast_recovery = s_.tonemap.contrast_recovery;
    cmap.tone_constants.knee_offset = s_.tonemap.knee_offset;
    cmap.metadata = PL_HDR_METADATA_HDR10; // use our max_luma, not the stream's
    if (source_is_hdr && s_.tonemap.enabled) {
        image.color.hdr.max_luma = d.target_peak_nits;
        image.color.hdr.min_luma = 0.0f;
        cmap.tone_mapping_function = curve_;
    } else {
        // SDR (or tone mapping off): scale linearly, white to the display's white.
        image.color.hdr.max_luma = source_is_hdr ? 10000.0f : PL_COLOR_SDR_WHITE;
        cmap.tone_mapping_function = source_is_hdr ? &pl_tone_map_clip : &pl_tone_map_linear;
    }

    pl_render_params params = pl_render_default_params;
    params.upscaler = upscaler_;
    params.downscaler = downscaler_;
    params.antiringing_strength = s_.scaling.antiringing;
    params.deband_params = s_.scaling.deband ? &pl_deband_default_params : nullptr;
    params.color_map_params = &cmap;
    params.peak_detect_params = nullptr; // the look-ahead tracker decides the peak
    params.dither_params = &pl_dither_default_params;

    const bool post = needs_post(p);
    pl_frame target = target_in;
    target.crop = {p.dst.x0, p.dst.y0, p.dst.x1, p.dst.y1};
    if (lut_) {
        target.lut = lut_;
        target.lut_type = PL_LUT_NATIVE;
    }
    if (!post)
        return pl_render_image(ctx_.renderer(), &image, &target, &params);

    // Render into an output-sized intermediate in the output encoding, then warp.
    pl_tex tgt_tex = target_in.planes[0].texture;
    const int ow = tgt_tex->params.w, oh = tgt_tex->params.h;
    if (!tex_ensure(gpu, &inter_, tex_desc(ow, oh, ctx_.fmt_working(), true, true)))
        return false;
    pl_frame inter = inter_frame(target_in);
    inter.crop = target.crop;
    inter.lut = target.lut;
    inter.lut_type = target.lut_type;
    params.dither_params = nullptr; // dither once, at the end
    if (!pl_render_image(ctx_.renderer(), &image, &inter, &params))
        return false;
    return warp_to_target(target_in, p);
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
    return pl_render_image(ctx_.renderer(), &fin, &tgt, &copy);
}

} // namespace kestrel
