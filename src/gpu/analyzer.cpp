// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/analyzer.hpp"

#include "core/log.hpp"

#include <cstring>
#include <libplacebo/filters.h>

namespace kestrel {

Readback &Readback::operator=(Readback &&o) noexcept
{
    if (this != &o) {
        reset();
        owner_ = o.owner_;
        buf_ = o.buf_;
        w_ = o.w_;
        h_ = o.h_;
        o.owner_ = nullptr;
        o.buf_ = nullptr;
    }
    return *this;
}

void Readback::reset()
{
    if (buf_ && owner_)
        owner_->release(buf_);
    buf_ = nullptr;
    owner_ = nullptr;
}

Analyzer::~Analyzer()
{
    for (pl_tex &t : tex_)
        pl_tex_destroy(ctx_.gpu(), &t);
    for (pl_buf &b : free_)
        pl_buf_destroy(ctx_.gpu(), &b);
}

pl_buf Analyzer::get_buf(size_t size)
{
    for (size_t i = 0; i < free_.size(); i++) {
        if (free_[i]->params.size == size) {
            pl_buf b = free_[i];
            free_.erase(free_.begin() + long(i));
            return b;
        }
    }
    pl_buf_params bp{};
    bp.size = size;
    bp.host_readable = true;
    bp.host_mapped = size <= ctx_.gpu()->limits.max_mapped_size;
    return pl_buf_create(ctx_.gpu(), &bp);
}

void Analyzer::release(pl_buf buf)
{
    // A few spare buffers per size are plenty (records in flight are bounded by
    // the look-ahead); destroy the rest so a size change does not leak.
    if (free_.size() >= 24)
        pl_buf_destroy(ctx_.gpu(), &free_.front()), free_.erase(free_.begin());
    free_.push_back(buf);
}

bool Analyzer::start(Kind kind, const WorkingFrame &f, int w, int h, Readback &out)
{
    out.reset();
    pl_gpu gpu = ctx_.gpu();
    pl_tex *tex = &tex_[int(kind)];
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
    ctx_.time_render(rp, GpuStage::Measure);
    if (!pl_render_image(ctx_.renderer(), &src, &dst, &rp))
        return false;

    const size_t size = size_t(w) * h * 4 * sizeof(float);
    pl_buf buf = get_buf(size);
    if (!buf)
        return false;
    pl_tex_transfer_params tp{};
    tp.tex = target;
    tp.buf = buf; // to a buffer: queued, never blocks
    tp.timer = ctx_.timer(GpuStage::Measure, 1 + int(kind));
    if (!pl_tex_download(gpu, &tp)) {
        release(buf);
        return false;
    }
    pl_gpu_flush(gpu); // submit now, so the copy is there by the time it is wanted
    out.owner_ = this;
    out.buf_ = buf;
    out.w_ = w;
    out.h_ = h;
    return true;
}

bool Analyzer::ready(const Readback &r) const
{
    return !r.buf_ || !pl_buf_poll(ctx_.gpu(), r.buf_, 0);
}

bool Analyzer::take(Readback &r, std::vector<float> &rgba)
{
    if (!r.buf_)
        return false;
    pl_gpu gpu = ctx_.gpu();
    const size_t n = size_t(r.w_) * r.h_ * 4;
    rgba.resize(n);
    bool ok;
    if (r.buf_->data) {
        while (pl_buf_poll(gpu, r.buf_, UINT64_MAX)) {
        }
        std::memcpy(rgba.data(), r.buf_->data, n * sizeof(float));
        ok = true;
    } else {
        ok = pl_buf_read(gpu, r.buf_, 0, rgba.data(), n * sizeof(float)); // waits itself
    }
    r.reset();
    return ok;
}

void Analyzer::flow_from_rgba(const std::vector<float> &rgba, int w, int h, FlowImage &out)
{
    out.width = w;
    out.height = h;
    out.channels = 3;
    const size_t n = size_t(w) * h;
    out.data.resize(n * 3);
    for (size_t i = 0; i < n; i++) {
        out.data[i] = rgba[i * 4];
        out.data[n + i] = rgba[i * 4 + 1];
        out.data[2 * n + i] = rgba[i * 4 + 2];
    }
}

} // namespace kestrel
