// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/capture_upload.hpp"

#include "core/log.hpp"
#include "gpu/gpu_context.hpp"

#include <algorithm>

namespace kestrel {

namespace {

// Enough for the frame being filled, a few waiting and the ones the GPU still
// reads. A queue that runs fuller uses plain memory.
constexpr int kBuffers = 6;

const char *kHeader = R"(
// Bits [at, at + n) of the group of words that starts at `word`.
uint raw_bits(int word, int row, int at, int n)
{
    int w = word + at / 32, s = at % 32;
    uint v = texelFetch(raw_tex, ivec2(w, row), 0).r >> uint(s);
    if (s + n > 32)
        v |= texelFetch(raw_tex, ivec2(w + 1, row), 0).r << uint(32 - s);
    return v & ((1u << uint(n)) - 1u);
}
// v210 sample c (0..11) of a group: three to a word, two bits unused.
float v210(int word, int row, int c)
{
    return float(raw_bits(word, row, (c / 3) * 32 + (c % 3) * 10, 10) << 6u) / 65535.0;
}
)";
const char *kBody[3] = {
    // Y
    R"(
    ivec2 p = ivec2(gl_FragCoord.xy);
    color = vec4(v210(p.x / 6 * 4, p.y, (p.x % 6) * 2 + 1), 0.0, 0.0, 1.0);
)",
    // Cb, Cr
    R"(
    ivec2 p = ivec2(gl_FragCoord.xy);
    int w = p.x / 3 * 4, c = (p.x % 3) * 4;
    color = vec4(v210(w, p.y, c), v210(w, p.y, c + 2), 0.0, 1.0);
)",
    // R, G, B
    R"(
    ivec2 p = ivec2(gl_FragCoord.xy);
    int w = p.x / 8 * 9, at = (p.x % 8) * 36;
    uvec3 v = uvec3(raw_bits(w, p.y, at, 12), raw_bits(w, p.y, at + 12, 12), raw_bits(w, p.y, at + 24, 12));
    color = vec4(vec3(v << 4u) / 65535.0, 1.0);
)"};

} // namespace

void CaptureUpload::take(RawFrame &f)
{
    std::lock_guard<std::mutex> lk(m_);
    f.buf = nullptr;
    if (!closed_ && !free_.empty() && f.bytes() <= size_) {
        f.buf = free_.back();
        free_.pop_back();
        out_++;
        return;
    }
    if (!spare_.empty()) {
        f.mem = std::move(spare_.back());
        spare_.pop_back();
    }
    f.mem.resize(f.bytes());
}

void CaptureUpload::give(RawFrame &f)
{
    std::lock_guard<std::mutex> lk(m_);
    if (f.buf) {
        busy_.push_back(f.buf);
        f.buf = nullptr;
        out_--;
        cv_.notify_all();
    } else if (!f.mem.empty() && spare_.size() < 2) {
        spare_.push_back(std::move(f.mem));
    }
    f.mem = {};
}

// Buffers the GPU is done with are free again; make what is missing, one a
// call, so that no single frame waits for all of them.
void CaptureUpload::service(pl_gpu gpu, size_t bytes)
{
    std::lock_guard<std::mutex> lk(m_);
    if (bytes > size_) { // a larger format: the old buffers go as they come back
        for (pl_buf &b : free_)
            pl_buf_destroy(gpu, &b);
        free_.clear();
        size_ = bytes;
    }
    for (size_t i = 0; i < busy_.size();) {
        if (pl_buf_poll(gpu, busy_[i], 0)) {
            i++;
            continue;
        }
        pl_buf b = busy_[i];
        busy_.erase(busy_.begin() + std::ptrdiff_t(i));
        if (b->params.size < size_)
            pl_buf_destroy(gpu, &b);
        else
            free_.push_back(b);
    }
    if (closed_ || no_buffers_ || int(free_.size() + busy_.size()) + out_ >= kBuffers)
        return;
    pl_buf_params bp{};
    bp.size = size_;
    bp.host_mapped = true;
    bp.memory_type = PL_BUF_MEM_HOST;
    pl_buf b = size_ <= gpu->limits.max_mapped_size ? pl_buf_create(gpu, &bp) : nullptr;
    if (b) {
        free_.push_back(b);
    } else {
        no_buffers_ = true;
        KLOGI("capture", "no memory shared with the GPU for %zu MB frames: one more copy each", size_ >> 20);
    }
}

bool CaptureUpload::pass(pl_gpu gpu, int part, int w, int h, int comps, pl_tex *dst)
{
    pl_fmt fmt = pl_find_fmt(gpu, PL_FMT_UNORM, comps, 16, 16,
                             pl_fmt_caps(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_LINEAR));
    if (!fmt || !tex_ensure(gpu, dst, tex_desc(w, h, fmt, true, false)))
        return false;
    pl_shader_desc d{};
    d.desc.name = "raw_tex";
    d.desc.type = PL_DESC_SAMPLED_TEX;
    d.binding.object = raw_;
    pl_shader sh = pl_dispatch_begin(dp_);
    pl_custom_shader cs{};
    cs.description = "kestrel capture unpack";
    cs.header = kHeader;
    cs.body = kBody[part];
    cs.input = PL_SHADER_SIG_NONE;
    cs.output = PL_SHADER_SIG_COLOR;
    cs.descriptors = &d;
    cs.num_descriptors = 1;
    if (!pl_shader_custom(sh, &cs)) {
        pl_dispatch_abort(dp_, &sh);
        return false;
    }
    return dispatch_run(dp_, &sh, *dst);
}

bool CaptureUpload::run(pl_gpu gpu, RawFrame &f, pl_frame *out)
{
    service(gpu, f.bytes());
    if (!dp_)
        dp_ = pl_dispatch_create(nullptr, gpu);
    pl_fmt fmt = pl_find_fmt(gpu, PL_FMT_UINT, 1, 32, 32, PL_FMT_CAP_SAMPLEABLE);
    const int words = int(f.stride / 4);
    if (!dp_ || !fmt || words > int(gpu->limits.max_tex_2d_dim) || f.stride % 4)
        return false;
    pl_tex_params tp{};
    tp.w = words;
    tp.h = f.h;
    tp.format = fmt;
    tp.sampleable = true;
    tp.host_writable = true;
    if (!pl_tex_recreate(gpu, &raw_, &tp))
        return false;
    pl_tex_transfer_params up{};
    up.tex = raw_;
    up.row_pitch = f.stride;
    if (f.buf)
        up.buf = f.buf;
    else
        up.ptr = f.mem.data();
    if (!pl_tex_upload(gpu, &up))
        return false;
    pl_dispatch_reset_frame(dp_);
    if (f.layout == RawLayout::R12L) {
        if (!pass(gpu, 2, f.w, f.h, 4, &a_))
            return false;
        out->num_planes = 1;
        out->planes[0].texture = a_;
        out->planes[0].components = 3;
        for (int c = 0; c < 3; c++)
            out->planes[0].component_mapping[c] = c;
        return true;
    }
    if (!pass(gpu, 0, f.w, f.h, 1, &a_) || !pass(gpu, 1, f.w / 2, f.h, 2, &b_))
        return false;
    out->num_planes = 2;
    out->planes[0].texture = a_;
    out->planes[0].components = 1;
    out->planes[0].component_mapping[0] = PL_CHANNEL_Y;
    out->planes[1].texture = b_;
    out->planes[1].components = 2;
    out->planes[1].component_mapping[0] = PL_CHANNEL_CB;
    out->planes[1].component_mapping[1] = PL_CHANNEL_CR;
    return true;
}

void CaptureUpload::destroy(pl_gpu gpu)
{
    std::lock_guard<std::mutex> lk(m_);
    for (auto *v : {&free_, &busy_}) {
        for (pl_buf &b : *v)
            pl_buf_destroy(gpu, &b); // libplacebo waits for the GPU itself
        v->clear();
    }
    for (pl_tex *t : {&raw_, &a_, &b_})
        pl_tex_destroy(gpu, t);
    pl_dispatch_destroy(&dp_);
}

} // namespace kestrel
