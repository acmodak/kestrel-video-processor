// SPDX-License-Identifier: GPL-3.0-or-later
#include "osd/osd_render.hpp"

#include "core/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#ifdef KESTREL_WITH_LIBASS
#include <ass/ass.h>
#endif

namespace kestrel {

// Colours as ASS &HBBGGRR&, matching the web UI.
static const char *kPanel = "&H1E1B19&", *kRow = "&H2A53A5&", *kInk = "&HDCE8EF&", *kInk2 = "&HA8B4BC&",
                  *kAccent = "&H669BE8&";

static std::string clean(const std::string &s)
{
    std::string o;
    for (char c : s) {
        if (c == '{') o += '(';
        else if (c == '}') o += ')';
        else if (c == '\\') o += '/';
        else if (c == '\n' || c == '\r') o += ' ';
        else o += c;
    }
    return o;
}

std::string OsdRenderer::script(const MenuView &v, int W, int H)
{
    // Layout in a 1080-line coordinate space as wide as the area.
    const int pw = 820, pad = 34, title_h = 92, hint_h = 64;
    const int rows = std::max<int>(1, int(v.lines.size()));
    const int row = std::min(58, (H - 40 - title_h - hint_h) / rows);
    const int ph = title_h + rows * row + hint_h;
    const int x0 = std::max(40, W / 24), y0 = std::max(20, (H - ph) / 2);
    char b[512];
    std::string s;
    s = "[Script Info]\nScriptType: v4.00+\nPlayResX: " + std::to_string(W) + "\nPlayResY: " + std::to_string(H) +
        "\nWrapStyle: 2\nScaledBorderAndShadow: yes\n\n[V4+ Styles]\n"
        "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, "
        "Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, "
        "MarginL, MarginR, MarginV, Encoding\n"
        "Style: Default,DejaVu Sans,36,&H00EEE9E6,&H00EEE9E6,&H00000000,&H00000000,0,0,0,0,100,100,0,0,1,0,0,7,0,0,0,1\n\n"
        "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";
    auto ev = [&](int layer, const std::string &text) {
        s += "Dialogue: " + std::to_string(layer) + ",0:00:00.00,0:01:00.00,Default,,0,0,0,," + text + "\n";
    };
    auto box = [&](int x, int y, int w, int h, const char *col, const char *alpha) {
        snprintf(b, sizeof b, "{\\an7\\pos(%d,%d)\\bord0\\shad0\\1c%s\\1a%s\\p1}m 0 0 l %d 0 %d %d 0 %d{\\p0}", x, y, col,
                 alpha, w, w, h, h);
        return std::string(b);
    };
    if (!v.toast.text.empty()) { // a short message in the middle, at the bottom or the top
        const Toast &m = v.toast;
        std::vector<std::string> lines;
        size_t widest = 1;
        const size_t nl = m.text.find('\n');
        lines.push_back(clean(m.text.substr(0, nl)));
        if (nl != std::string::npos)
            lines.push_back(clean(m.text.substr(nl + 1)));
        for (auto &l : lines)
            widest = std::max(widest, size_t(std::count_if(l.begin(), l.end(), [](char c) { return (c & 0xC0) != 0x80; })));
        // The panel grows with the text; then the text shrinks to fit it.
        const int room = std::max(200, W - 80 - 2 * pad);
        const int fs = std::clamp(int(room / (0.66 * double(widest))), 18, 42);
        const int tw = std::min(W - 80, std::max(760, int(0.66 * fs * double(widest)) + 2 * pad));
        const bool bar = m.level >= 0;
        const int line_h = 54, bar_h = bar ? 30 : 0;
        const int th = 30 + line_h * int(lines.size()) + bar_h;
        const int tx = (W - tw) / 2, ty = m.top ? 70 : H - th - 70;
        char alpha[8], color[16];
        snprintf(alpha, sizeof alpha, "&H%02X&", int(std::lround((1 - std::clamp(m.opacity, 0.0f, 1.0f)) * 255)));
        ev(0, box(tx, ty, tw, th, kPanel, alpha));
        const char *ink = kInk;
        if (m.color.size() == 6) { // ASS wants blue first
            snprintf(color, sizeof color, "&H%s%s%s&", m.color.substr(4, 2).c_str(), m.color.substr(2, 2).c_str(),
                     m.color.substr(0, 2).c_str());
            ink = color;
        }
        for (size_t i = 0; i < lines.size(); i++) {
            snprintf(b, sizeof b, "{\\an5\\pos(%d,%d)\\fs%d\\1c%s}", W / 2, ty + 15 + line_h / 2 + int(i) * line_h, fs, ink);
            ev(2, b + lines[i]);
        }
        if (bar) {
            const int bx = tx + pad, bw = tw - 2 * pad, by = ty + th - 30;
            ev(1, box(bx, by, bw, 10, kInk2, "&HA0&"));
            if (const int fill = int(std::lround(std::min(m.level, 1.0f) * bw)); fill > 0)
                ev(2, box(bx, by, fill, 10, m.color.size() == 6 ? ink : kAccent, "&H00&"));
        }
        return s;
    }
    ev(0, box(x0, y0, pw, ph, kPanel, "&H06&"));
    ev(1, box(x0, y0 + title_h - 4, pw, 3, kAccent, "&H00&"));
    snprintf(b, sizeof b, "{\\an4\\pos(%d,%d)\\fs46\\b1\\1c%s}", x0 + pad, y0 + title_h / 2, kInk);
    ev(2, b + clean(v.title));
    for (int i = 0; i < int(v.lines.size()); i++) {
        const MenuLine &l = v.lines[size_t(i)];
        const int y = y0 + title_h + i * row;
        if (l.selected)
            ev(1, box(x0 + 10, y + 4, pw - 20, row - 8, kRow, "&H00&"));
        snprintf(b, sizeof b, "{\\an4\\pos(%d,%d)\\fs%d\\1c%s}", x0 + pad, y + row / 2, l.info ? 30 : 36,
                 l.info ? kInk2 : kInk);
        ev(2, b + clean(l.label));
        std::string val = l.link ? "›" : clean(l.value);
        if (!val.empty()) {
            snprintf(b, sizeof b, "{\\an6\\pos(%d,%d)\\fs%d\\1c%s}", x0 + pw - pad, y + row / 2, l.info ? 30 : 34,
                     l.selected || l.info ? kInk : kAccent);
            ev(2, b + val);
        }
    }
    snprintf(b, sizeof b, "{\\an4\\pos(%d,%d)\\fs26\\1c%s}", x0 + pad, y0 + title_h + rows * row + hint_h / 2, kInk2);
    ev(2, b + clean(v.hint));
    return s;
}

#ifdef KESTREL_WITH_LIBASS
struct OsdRenderer::Impl {
    ASS_Library *lib = nullptr;
    ASS_Renderer *ren = nullptr;
    ~Impl()
    {
        if (ren) ass_renderer_done(ren);
        if (lib) ass_library_done(lib);
    }
};
#else
struct OsdRenderer::Impl {};
#endif

OsdRenderer::OsdRenderer() : d_(std::make_unique<Impl>()) {}
OsdRenderer::~OsdRenderer() = default;

bool OsdRenderer::available() const
{
#ifdef KESTREL_WITH_LIBASS
    return true;
#else
    return false;
#endif
}

#ifdef KESTREL_WITH_LIBASS
// libass talks a lot at its default level (font choices); only its errors are warnings.
static void osd_ass_log(int level, const char *fmt, va_list va, void *)
{
    if (level > 6)
        return;
    log_msgv(level <= 2 ? LogLevel::Warn : LogLevel::Debug, "osd", fmt, va);
}
#endif

SubImage OsdRenderer::render(const MenuView &v, const RectF &area, float pa)
{
    SubImage out;
#ifdef KESTREL_WITH_LIBASS
    if (area.empty())
        return out;
    if (!d_->lib) {
        d_->lib = ass_library_init();
        if (d_->lib)
            ass_set_message_cb(d_->lib, osd_ass_log, nullptr);
        d_->ren = d_->lib ? ass_renderer_init(d_->lib) : nullptr;
        if (!d_->ren)
            return out;
        ass_set_fonts(d_->ren, nullptr, "sans-serif", ASS_FONTPROVIDER_AUTODETECT, nullptr, 1);
    }
    pa = std::max(pa, 0.1f);
    const int fw = std::max(1, int(std::lround(area.w() * pa))), fh = std::max(1, int(std::lround(area.h())));
    const int H = 1080, W = std::max(1, int(std::lround(1080.0 * fw / fh)));
    std::string sc = script(v, W, H);
    ASS_Track *t = ass_read_memory(d_->lib, sc.data(), sc.size(), nullptr);
    if (!t)
        return out;
    ass_set_frame_size(d_->ren, fw, fh);
    ass_set_storage_size(d_->ren, fw, fh);
    ass_set_pixel_aspect(d_->ren, 1.0);
    int change = 0;
    std::vector<SubImage> parts;
    for (ASS_Image *img = ass_render_frame(d_->ren, t, 0, &change); img; img = img->next) {
        if (img->w <= 0 || img->h <= 0)
            continue;
        SubImage p;
        p.x = int(std::lround(area.x0 + img->dst_x / pa));
        p.y = int(std::lround(area.y0)) + img->dst_y;
        p.w = img->w;
        p.h = img->h;
        p.rgba.resize(size_t(p.w) * p.h * 4);
        const uint8_t r = img->color >> 24, g = (img->color >> 16) & 255, bl = (img->color >> 8) & 255;
        const int op = 255 - int(img->color & 255);
        for (int y = 0; y < p.h; y++)
            for (int x = 0; x < p.w; x++) {
                uint8_t *o = &p.rgba[(size_t(y) * p.w + x) * 4];
                o[0] = r; o[1] = g; o[2] = bl;
                o[3] = uint8_t(img->bitmap[y * img->stride + x] * op / 255);
            }
        if (pa != 1.0f) {
            SubBitmapRect rr{0, 0, p.w, p.h, std::move(p.rgba)};
            p.w = std::max(1, int(std::lround(rr.w / pa)));
            resample_rgba(rr, p.w, p.h, p.rgba);
        }
        parts.push_back(std::move(p));
    }
    ass_free_track(t);
    out = compose(parts);
#else
    (void)v; (void)area; (void)pa;
#endif
    return out;
}

} // namespace kestrel
