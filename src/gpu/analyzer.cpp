// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/analyzer.hpp"

#include "core/log.hpp"

#include <libplacebo/filters.h>

namespace kestrel {

Analyzer::~Analyzer()
{
    pl_tex_destroy(ctx_.gpu(), &small_);
    pl_tex_destroy(ctx_.gpu(), &preview_);
}

bool Analyzer::render_small(const WorkingFrame &f, int w, int h, std::vector<float> &rgba, pl_tex *tex)
{
    pl_gpu gpu = ctx_.gpu();
    if (!tex)
        tex = &small_;
    if (!tex_ensure(gpu, tex, tex_desc(w, h, ctx_.fmt_readback(), true, false, false, true)))
        return false;
    pl_tex target = *tex;

    pl_frame src = working_pl_frame(f);
    pl_frame dst{};
    dst.num_planes = 1;
    dst.planes[0].texture = target;
    dst.planes[0].components = 4;
    for (int i = 0; i < 4; i++)
        dst.planes[0].component_mapping[i] = i;
    dst.repr = pl_color_repr_rgb;
    dst.color = src.color; // same space: no tone mapping, just an area-averaged downscale
    dst.crop = {0, 0, float(w), float(h)};

    static const pl_filter_config *box = pl_find_filter_config("box", PL_FILTER_DOWNSCALING);
    pl_render_params rp = pl_render_default_params;
    rp.downscaler = box;
    rp.dither_params = nullptr;
    rp.deband_params = nullptr;
    if (!pl_render_image(ctx_.renderer(), &src, &dst, &rp))
        return false;

    rgba.resize(size_t(w) * h * 4);
    return tex_download(gpu, target, rgba.data());
}

bool Analyzer::measure_image(const WorkingFrame &f, int w, int h, AnalysisImage &out)
{
    out.width = w;
    out.height = h;
    return render_small(f, w, h, out.rgba);
}

bool Analyzer::preview_image(const WorkingFrame &f, int w, int h, AnalysisImage &out)
{
    out.width = w;
    out.height = h;
    return render_small(f, w, h, out.rgba, &preview_);
}

bool Analyzer::flow_image(const WorkingFrame &f, int w, int h, FlowImage &out)
{
    std::vector<float> rgba;
    if (!render_small(f, w, h, rgba))
        return false;
    out.width = w;
    out.height = h;
    out.channels = 3;
    out.data.resize(size_t(w) * h * 3);
    const size_t n = size_t(w) * h;
    for (size_t i = 0; i < n; i++) {
        out.data[i] = rgba[i * 4];
        out.data[n + i] = rgba[i * 4 + 1];
        out.data[2 * n + i] = rgba[i * 4 + 2];
    }
    return true;
}

} // namespace kestrel
