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
                  *kAccent = "&H669BE8&", *kSide = "&H161412&", *kTrack = "&H4A4440&", *kCool = "&HBFA893&";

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
    // Layout in a 1080-line coordinate space as wide as the area. With the list
    // of pages showing, the panel has one height for all of them.
    const int max_rows = Menu::kMaxRows, graph_rows = v.graph.bins.empty() ? 0 : 6;
    const int pad = 34, title_h = 86, help_h = 88, hint_h = 52, row = 56;
    const int x0 = std::max(40, W / 24);
    const int lw = v.pages.empty() ? 0 : 340, pw = std::min(820, W - 2 * x0 - lw);
    const int rows = lw ? max_rows : std::max<int>(1, int(v.lines.size()) + graph_rows);
    const int ph = title_h + rows * row + help_h + hint_h;
    const int y0 = (H - (title_h + max_rows * row + help_h + hint_h)) / 2, px = x0 + lw;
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
    if (!v.toast.empty()) { // a short message at the bottom, in the middle
        const int tw = std::min(W - 80, std::max(760, int(v.toast.size()) * 25 + 80)), th = 84, tx = (W - tw) / 2, ty = H - th - 70;
        ev(0, box(tx, ty, tw, th, kPanel, "&H20&"));
        snprintf(b, sizeof b, "{\\an5\\pos(%d,%d)\\fs42\\1c%s}", W / 2, ty + th / 2, kInk);
        ev(2, b + clean(v.toast));
        return s;
    }
    auto text = [&](int an, int x, int y, int size, const char *col, const std::string &t) {
        snprintf(b, sizeof b, "{\\an%d\\pos(%d,%d)\\fs%d\\1c%s}", an, x, y, size, col);
        ev(2, b + clean(t));
    };
    ev(0, box(px, y0, pw, ph, kPanel, "&H06&"));
    if (lw) { // the pages
        ev(0, box(x0, y0, lw, ph, kSide, "&H06&"));
        text(4, x0 + pad, y0 + title_h / 2, 32, kAccent, "Kestrel");
        for (int i = 0; i < int(v.pages.size()); i++) {
            const MenuLine &l = v.pages[size_t(i)];
            const int y = y0 + title_h + i * row;
            if (l.selected)
                ev(1, box(x0 + 10, y + 4, lw - 20, row - 8, kRow, "&H00&"));
            text(4, x0 + pad, y + row / 2, 30, l.selected ? kInk : kInk2, l.label);
            if (l.changed)
                ev(1, box(x0 + 18, y + row / 2 - 4, 8, 8, kAccent, "&H00&"));
        }
    }
    ev(1, box(x0, y0 + title_h - 4, lw + pw, 3, kAccent, "&H00&"));
    text(4, px + pad, y0 + title_h / 2, 44, kInk, v.title);
    for (int i = 0; i < int(v.lines.size()); i++) {
        const MenuLine &l = v.lines[size_t(i)];
        const int y = y0 + title_h + i * row;
        if (l.selected)
            ev(1, box(px + 10, y + 4, pw - 20, row - 8, kRow, "&H00&"));
        if (l.changed)
            ev(1, box(px + 18, y + row / 2 - 4, 8, 8, l.selected ? kInk : kAccent, "&H00&"));
        text(4, px + pad, y + row / 2, l.info ? 30 : 34, l.info || lw ? kInk2 : kInk, l.label);
        const std::string val = l.link ? "›" : l.value;
        if (!val.empty())
            text(6, px + pw - pad, y + row / 2, l.info ? 30 : 32, l.selected || l.info ? kInk : kAccent, val);
        if (l.level >= 0) { // where the value is in its range
            const int tw = pw - 2 * pad, tx = px + pad, ty = y + row - 10;
            ev(2, box(tx, ty, tw, 3, kTrack, "&H00&"));
            ev(3, box(tx, ty, std::max(3, int(std::lround(tw * l.level))), 3, kInk, "&H00&"));
        }
    }
    if (v.above)
        text(6, px + pw - pad, y0 + title_h / 2, 26, kInk2, "▲ more");
    if (v.below)
        text(6, px + pw - pad, y0 + title_h + rows * row + 22, 26, kInk2, "▼ more");
    if (graph_rows) {
        const int gx = px + pad, gw = pw - 2 * pad, gy = y0 + title_h + int(v.lines.size()) * row + 40;
        const int gh = graph_rows * row - 90, base = gy + gh;
        auto at = [&](float p) { return gx + int(std::lround(std::clamp(p, 0.0f, 1.0f) * gw)); };
        ev(1, box(gx, gy, gw, gh, kSide, "&H00&"));
        for (const auto &t : v.graph.ticks) {
            ev(2, box(at(t.first), gy, 1, gh, kTrack, "&H00&"));
            text(t.first > 0.97f ? 9 : 8, at(t.first), base + 30, 22, kInk2, t.second);
        }
        const int n = int(v.graph.bins.size());
        snprintf(b, sizeof b, "{\\an7\\pos(0,0)\\bord0\\shad0\\1c%s\\p1}m %d %d", kCool, gx, base);
        std::string shape = b;
        for (int i = 0; i < n; i++) {
            const int y = base - int(std::lround(std::clamp(v.graph.bins[size_t(i)], 0.0f, 1.0f) * (gh - 6)));
            shape += " l " + std::to_string(gx + gw * i / n) + " " + std::to_string(y) + " " +
                     std::to_string(gx + gw * (i + 1) / n) + " " + std::to_string(y);
        }
        ev(3, shape + " l " + std::to_string(gx + gw) + " " + std::to_string(base) + "{\\p0}");
        auto mark = [&](float p, const char *col, const char *name, int y) {
            if (p < 0)
                return;
            ev(4, box(at(p), gy, 3, gh, col, "&H00&"));
            text(p > 0.6f ? 6 : 4, at(p) + (p > 0.6f ? -10 : 13), y, 22, col, name);
        };
        mark(v.graph.display_peak, kAccent, "display", gy + 18);
        mark(v.graph.frame_peak, kInk, "this frame", gy + 44);
    }
    const int fy = y0 + title_h + rows * row;
    if (!v.help.empty())
        text(4, px + pad, fy + 24, 25, kInk2, v.help);
    if (!v.help2.empty())
        text(4, px + pad, fy + 58, 25, kAccent, v.help2);
    const int hy = y0 + ph - hint_h / 2 - 2;
    text(4, px + pad, hy, 24, kInk2, v.hint);
    if (v.unsaved)
        text(6, px + pw - pad, hy, 24, kAccent, "Not saved · Green or F2 saves");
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
