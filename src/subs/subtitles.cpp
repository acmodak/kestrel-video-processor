// SPDX-License-Identifier: GPL-3.0-or-later
#include "subs/subtitles.hpp"

#include "core/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef KESTREL_WITH_LIBASS
#include <ass/ass.h>
#endif

namespace kestrel {

bool SubLayout::operator==(const SubLayout &o) const
{
    auto req = [](const RectF &a, const RectF &b) {
        return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
    };
    return out_w == o.out_w && out_h == o.out_h && req(area, o.area) && req(src, o.src) && req(dst, o.dst) &&
           video_w == o.video_w && video_h == o.video_h && scale == o.scale && margin == o.margin &&
           pixel_aspect == o.pixel_aspect;
}

// Bilinear resample of a straight-alpha RGBA image (premultiplied while
// filtering, so transparent pixels don't darken the edges).
void resample_rgba(const SubBitmapRect &r, int nw, int nh, std::vector<uint8_t> &out)
{
    out.assign(size_t(nw) * nh * 4, 0);
    if (r.w <= 0 || r.h <= 0)
        return;
    for (int y = 0; y < nh; y++) {
        float sy = std::clamp((y + 0.5f) * r.h / nh - 0.5f, 0.0f, float(r.h - 1));
        int y0 = int(sy), y1 = std::min(y0 + 1, r.h - 1);
        float fy = sy - y0;
        for (int x = 0; x < nw; x++) {
            float sx = std::clamp((x + 0.5f) * r.w / nw - 0.5f, 0.0f, float(r.w - 1));
            int x0 = int(sx), x1 = std::min(x0 + 1, r.w - 1);
            float fx = sx - x0;
            float acc[4] = {0, 0, 0, 0};
            const int xs[2] = {x0, x1}, ys[2] = {y0, y1};
            const float wx[2] = {1 - fx, fx}, wy[2] = {1 - fy, fy};
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++) {
                    const uint8_t *p = &r.rgba[(size_t(ys[j]) * r.w + xs[i]) * 4];
                    float w = wx[i] * wy[j], a = p[3] / 255.0f;
                    acc[0] += p[0] * a * w;
                    acc[1] += p[1] * a * w;
                    acc[2] += p[2] * a * w;
                    acc[3] += a * w;
                }
            uint8_t *o = &out[(size_t(y) * nw + x) * 4];
            if (acc[3] > 1e-4f) {
                for (int c = 0; c < 3; c++)
                    o[c] = uint8_t(std::clamp(acc[c] / acc[3] + 0.5f, 0.0f, 255.0f));
                o[3] = uint8_t(std::clamp(acc[3] * 255.0f + 0.5f, 0.0f, 255.0f));
            }
        }
    }
}

std::vector<SubImage> place_bitmaps(const std::vector<SubBitmapRect> &rects, int canvas_w, int canvas_h,
                                    const SubLayout &L)
{
    std::vector<SubImage> out;
    if (rects.empty() || canvas_w <= 0 || canvas_h <= 0 || L.src.empty() || L.dst.empty())
        return out;
    // canvas -> source frame -> output.
    const float cx = float(L.video_w) / canvas_w, cy = float(L.video_h) / canvas_h;
    const float kx = L.dst.w() / L.src.w(), ky = L.dst.h() / L.src.h();
    struct Placed { float x0, y0, x1, y1; const SubBitmapRect *r; };
    std::vector<Placed> ps;
    float gx0 = 1e9f, gy0 = 1e9f, gx1 = -1e9f, gy1 = -1e9f;
    for (const auto &r : rects) {
        if (r.w <= 0 || r.h <= 0)
            continue;
        Placed p;
        p.x0 = L.dst.x0 + (r.x * cx - L.src.x0) * kx;
        p.y0 = L.dst.y0 + (r.y * cy - L.src.y0) * ky;
        p.x1 = p.x0 + r.w * cx * kx;
        p.y1 = p.y0 + r.h * cy * ky;
        p.r = &r;
        ps.push_back(p);
        gx0 = std::min(gx0, p.x0); gy0 = std::min(gy0, p.y0);
        gx1 = std::max(gx1, p.x1); gy1 = std::max(gy1, p.y1);
    }
    if (ps.empty())
        return out;
    // Scale the group about its bottom centre.
    const float s = std::max(L.scale, 0.1f);
    const float ax = 0.5f * (gx0 + gx1), ay = gy1;
    for (auto &p : ps) {
        p.x0 = ax + (p.x0 - ax) * s; p.x1 = ax + (p.x1 - ax) * s;
        p.y0 = ay + (p.y0 - ay) * s; p.y1 = ay + (p.y1 - ay) * s;
    }
    gx0 = ax + (gx0 - ax) * s; gx1 = ax + (gx1 - ax) * s;
    gy0 = ay + (gy0 - ay) * s; gy1 = ay + (gy1 - ay) * s;
    // Keep the group inside the area: up above the margin, down below the top,
    // and in from the sides.
    float dx = 0, dy = 0;
    const float bottom = L.area.y1 - L.margin * L.area.h();
    if (gy1 > bottom) dy = bottom - gy1;
    if (gy0 + dy < L.area.y0) dy = L.area.y0 - gy0;
    if (gx1 > L.area.x1) dx = L.area.x1 - gx1;
    if (gx0 + dx < L.area.x0) dx = L.area.x0 - gx0;
    for (auto &p : ps) {
        SubImage im;
        im.x = int(std::lround(p.x0 + dx));
        im.y = int(std::lround(p.y0 + dy));
        im.w = std::max(1, int(std::lround(p.x1 - p.x0)));
        im.h = std::max(1, int(std::lround(p.y1 - p.y0)));
        resample_rgba(*p.r, im.w, im.h, im.rgba);
        out.push_back(std::move(im));
    }
    return out;
}

SubImage compose(const std::vector<SubImage> &parts)
{
    SubImage out;
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    for (const auto &p : parts) {
        if (p.empty())
            continue;
        x0 = std::min(x0, p.x); y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x + p.w); y1 = std::max(y1, p.y + p.h);
    }
    if (x1 <= x0 || y1 <= y0)
        return out;
    out.x = x0; out.y = y0; out.w = x1 - x0; out.h = y1 - y0;
    std::vector<float> acc(size_t(out.w) * out.h * 4, 0.0f); // premultiplied
    for (const auto &p : parts) {
        if (p.empty())
            continue;
        for (int y = 0; y < p.h; y++)
            for (int x = 0; x < p.w; x++) {
                const uint8_t *s = &p.rgba[(size_t(y) * p.w + x) * 4];
                if (!s[3])
                    continue;
                float a = s[3] / 255.0f;
                float *d = &acc[(size_t(y + p.y - y0) * out.w + (x + p.x - x0)) * 4];
                for (int c = 0; c < 3; c++)
                    d[c] = s[c] / 255.0f * a + d[c] * (1 - a);
                d[3] = a + d[3] * (1 - a);
            }
    }
    out.rgba.resize(acc.size());
    for (size_t i = 0; i < acc.size(); i += 4) {
        float a = acc[i + 3];
        for (int c = 0; c < 3; c++)
            out.rgba[i + c] = a > 1e-4f ? uint8_t(std::clamp(acc[i + c] / a * 255.0f + 0.5f, 0.0f, 255.0f)) : 0;
        out.rgba[i + 3] = uint8_t(std::clamp(a * 255.0f + 0.5f, 0.0f, 255.0f));
    }
    return out;
}

// ---- renderer ---------------------------------------------------------------------

#ifdef KESTREL_WITH_LIBASS
struct SubtitleRenderer::Ass {
    ASS_Library *lib = nullptr;
    ASS_Renderer *ren = nullptr;
    ASS_Track *track = nullptr;
    int fw = 0, fh = 0;
    ~Ass()
    {
        if (track) ass_free_track(track);
        if (ren) ass_renderer_done(ren);
        if (lib) ass_library_done(lib);
    }
};
static void ass_log(int level, const char *fmt, va_list va, void *)
{
    if (level > 2)
        return; // errors only
    char buf[512];
    vsnprintf(buf, sizeof buf, fmt, va);
    KLOGW("subs", "libass: %s", buf);
}
#else
struct SubtitleRenderer::Ass {};
#endif

SubtitleRenderer::SubtitleRenderer() = default;
SubtitleRenderer::~SubtitleRenderer() = default;

bool SubtitleRenderer::text_available() const
{
#ifdef KESTREL_WITH_LIBASS
    return true;
#else
    return false;
#endif
}

bool SubtitleRenderer::begin_text(const std::string &header, int video_w, int video_h)
{
#ifdef KESTREL_WITH_LIBASS
    std::lock_guard<std::mutex> lk(m_);
    if (!ass_) {
        ass_ = std::make_unique<Ass>();
        ass_->lib = ass_library_init();
        if (!ass_->lib)
            return false;
        ass_set_message_cb(ass_->lib, ass_log, nullptr);
        ass_set_extract_fonts(ass_->lib, 1);
        ass_->ren = ass_renderer_init(ass_->lib);
        if (!ass_->ren)
            return false;
        ass_set_fonts(ass_->ren, nullptr, "sans-serif", ASS_FONTPROVIDER_AUTODETECT, nullptr, 1);
    }
    if (ass_->track)
        ass_free_track(ass_->track);
    ass_->track = ass_new_track(ass_->lib);
    if (!ass_->track)
        return false;
    // FFmpeg's text decoders always provide a header; this is the fallback.
    static const std::string kDefaultHeader =
        "[Script Info]\nScriptType: v4.00+\nPlayResX: 384\nPlayResY: 288\nScaledBorderAndShadow: yes\n\n"
        "[V4+ Styles]\nFormat: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, "
        "Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, "
        "Alignment, MarginL, MarginR, MarginV, Encoding\n"
        "Style: Default,sans-serif,16,&Hffffff,&Hffffff,&H0,&H0,0,0,0,0,100,100,0,0,1,1,0,2,10,10,10,0\n\n"
        "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";
    const std::string &h = header.empty() ? kDefaultHeader : header;
    ass_process_codec_private(ass_->track, const_cast<char *>(h.data()), int(h.size()));
    ass_set_storage_size(ass_->ren, video_w, video_h);
    text_ = true;
    gen_++;
    return true;
#else
    (void)header; (void)video_w; (void)video_h;
    return false;
#endif
}

void SubtitleRenderer::add_font(const std::string &name, const uint8_t *data, size_t size)
{
#ifdef KESTREL_WITH_LIBASS
    std::lock_guard<std::mutex> lk(m_);
    if (ass_ && ass_->lib)
        ass_add_font(ass_->lib, name.c_str(), reinterpret_cast<const char *>(data), int(size));
#else
    (void)name; (void)data; (void)size;
#endif
}

void SubtitleRenderer::add_text(double start, double duration, const std::string &ev)
{
#ifdef KESTREL_WITH_LIBASS
    std::lock_guard<std::mutex> lk(m_);
    if (!ass_ || !ass_->track)
        return;
    ass_process_chunk(ass_->track, const_cast<char *>(ev.data()), int(ev.size()), (long long)std::llround(start * 1000),
                      (long long)std::llround(duration * 1000));
    gen_++;
#else
    (void)start; (void)duration; (void)ev;
#endif
}

void SubtitleRenderer::begin_bitmap(int canvas_w, int canvas_h)
{
    std::lock_guard<std::mutex> lk(m_);
    canvas_w_ = canvas_w;
    canvas_h_ = canvas_h;
    bitmaps_.clear();
    text_ = false;
    gen_++;
}

void SubtitleRenderer::add_bitmap(SubBitmapEvent ev)
{
    std::lock_guard<std::mutex> lk(m_);
    // An open-ended event ends where the next one starts.
    for (auto &b : bitmaps_)
        if (b.end < 0 && b.start <= ev.start)
            b.end = ev.start;
    auto it = std::upper_bound(bitmaps_.begin(), bitmaps_.end(), ev.start,
                               [](double s, const SubBitmapEvent &e) { return s < e.start; });
    bitmaps_.insert(it, std::move(ev));
    gen_++;
}

void SubtitleRenderer::flush()
{
    std::lock_guard<std::mutex> lk(m_);
    if (persistent_)
        return;
    bitmaps_.clear();
#ifdef KESTREL_WITH_LIBASS
    if (ass_ && ass_->track)
        ass_flush_events(ass_->track);
#endif
    gen_++;
}

bool SubtitleRenderer::render(double t, const SubLayout &L, SubImage *out)
{
    std::lock_guard<std::mutex> lk(m_);
    bool layout_changed = first_ || !(L == last_layout_);
    first_ = false;
    last_layout_ = L;

    if (!text_) {
        // Image subtitles: the latest event that has started and not ended.
        int idx = -1;
        for (int i = 0; i < int(bitmaps_.size()); i++) {
            const auto &b = bitmaps_[i];
            if (b.start <= t && (b.end < 0 || t < b.end))
                idx = i;
            if (b.start > t)
                break;
        }
        // Forget events long gone (the demuxer runs ahead, never far behind).
        while (!bitmaps_.empty() && bitmaps_.front().end >= 0 && bitmaps_.front().end < t - 10 && idx != 0) {
            bitmaps_.erase(bitmaps_.begin());
            idx = idx > 0 ? idx - 1 : idx;
        }
        if (!layout_changed && idx == last_bitmap_ && gen_ == last_gen_)
            return false;
        bool same_event = idx == last_bitmap_ && !layout_changed;
        last_bitmap_ = idx;
        last_gen_ = gen_;
        if (same_event)
            return false; // only unrelated events were added
        *out = idx >= 0 ? compose(place_bitmaps(bitmaps_[idx].rects, canvas_w_, canvas_h_, L)) : SubImage{};
        return true;
    }

#ifdef KESTREL_WITH_LIBASS
    if (!ass_ || !ass_->track)
        return false;
    // With an anamorphic lens the output pixels are shown pa times wider, so
    // render at the width the audience sees and squeeze the result back.
    const float pa = std::max(L.pixel_aspect, 0.1f);
    const int fw = std::max(1, int(std::lround(L.area.w() * pa))), fh = std::max(1, int(std::lround(L.area.h())));
    if (layout_changed) {
        ass_set_frame_size(ass_->ren, fw, fh);
        ass_set_pixel_aspect(ass_->ren, 1.0); // square pixels in that frame
        ass_set_font_scale(ass_->ren, std::max(L.scale, 0.1f));
        // The author's bottom margin is replaced by ours.
        ass_set_line_position(ass_->ren, 100.0 * std::clamp(L.margin, 0.0f, 0.5f));
    }
    int change = 0;
    ASS_Image *img = ass_render_frame(ass_->ren, ass_->track, (long long)std::llround(t * 1000), &change);
    if (!change && !layout_changed)
        return false;
    std::vector<SubImage> parts;
    for (; img; img = img->next) {
        if (img->w <= 0 || img->h <= 0)
            continue;
        SubImage p;
        p.x = int(std::lround(L.area.x0)) + img->dst_x;
        p.y = int(std::lround(L.area.y0)) + img->dst_y;
        p.w = img->w;
        p.h = img->h;
        p.rgba.resize(size_t(p.w) * p.h * 4);
        const uint8_t r = img->color >> 24, g = (img->color >> 16) & 255, b = (img->color >> 8) & 255;
        const int opacity = 255 - int(img->color & 255);
        for (int y = 0; y < p.h; y++)
            for (int x = 0; x < p.w; x++) {
                uint8_t *o = &p.rgba[(size_t(y) * p.w + x) * 4];
                o[0] = r; o[1] = g; o[2] = b;
                o[3] = uint8_t(img->bitmap[y * img->stride + x] * opacity / 255);
            }
        if (pa != 1.0f) {
            SubBitmapRect r{0, 0, p.w, p.h, std::move(p.rgba)};
            int nx = int(std::lround(L.area.x0 + img->dst_x / pa));
            p.w = std::max(1, int(std::lround(r.w / pa)));
            p.x = nx;
            resample_rgba(r, p.w, p.h, p.rgba);
        }
        parts.push_back(std::move(p));
    }
    *out = compose(parts);
    return true;
#else
    (void)t;
    return false;
#endif
}

} // namespace kestrel
