// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/setup_patterns.hpp"

#include "core/color.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace kestrel {

const std::vector<std::string> &setup_pattern_names()
{
    static const std::vector<std::string> n = {
        "black_clipping", "white_clipping", "grey_steps", "grey_ramp", "colour_bars", "colour_saturation",
        "sharpness",      "framing",        "window",     "full_field", "hdr_highlights",
    };
    return n;
}

int video_code(float v) { return std::clamp(int(std::lround(64.0f + v * 876.0f)), 4, 1019); }

namespace {

// 5 x 7 digits and a few signs for labels.
const char *glyph(char ch)
{
    switch (ch) {
    case '0': return "01110100011001110101110011000101110";
    case '1': return "00100011000010000100001000010001110";
    case '2': return "01110100010000100010001000100011111";
    case '3': return "11111000100010000010000011000101110";
    case '4': return "00010001100101010010111110001000010";
    case '5': return "11111100001111000001000011000101110";
    case '6': return "00110010001000011110100011000101110";
    case '7': return "11111000010001000100010000100001000";
    case '8': return "01110100011000101110100011000101110";
    case '9': return "01110100011000101111000010001001100";
    case '%': return "11000110010001000100010001001100011";
    case '.': return "00000000000000000000000000110001100";
    case '-': return "00000000000000011111000000000000000";
    default: return nullptr;
    }
}

struct Canvas {
    PatternImage &img;
    float scale; // feature size relative to a 1080-line picture

    void set(int x, int y, int r, int g, int b)
    {
        if (x < 0 || y < 0 || x >= img.w || y >= img.h)
            return;
        uint16_t *p = &img.rgba[(size_t(y) * img.w + x) * 4];
        p[0] = uint16_t(r << 6);
        p[1] = uint16_t(g << 6);
        p[2] = uint16_t(b << 6);
        p[3] = 0xffff;
    }
    void grey(int x, int y, int c) { set(x, y, c, c, c); }
    void rect(float x0, float y0, float x1, float y1, int r, int g, int b)
    {
        int ix0 = std::max(0, int(std::lround(x0))), iy0 = std::max(0, int(std::lround(y0)));
        int ix1 = std::min(img.w, int(std::lround(x1))), iy1 = std::min(img.h, int(std::lround(y1)));
        for (int y = iy0; y < iy1; y++)
            for (int x = ix0; x < ix1; x++)
                set(x, y, r, g, b);
    }
    void rect(float x0, float y0, float x1, float y1, int c) { rect(x0, y0, x1, y1, c, c, c); }
    void fill(int c) { rect(0, 0, float(img.w), float(img.h), c); }
    // Text centred on (cx, top), dots of size scale * 4 pixels.
    void text(const std::string &s, float cx, float top, int c)
    {
        const int d = std::max(1, int(std::lround(scale * 4.0f)));
        const float adv = 6.0f * d;
        float x = cx - (adv * s.size() - d) / 2.0f;
        for (char ch : s) {
            const char *gl = glyph(ch);
            if (gl)
                for (int r = 0; r < 7; r++)
                    for (int k = 0; k < 5; k++)
                        if (gl[r * 5 + k] == '1')
                            rect(x + k * d, top + r * d, x + (k + 1) * d, top + (r + 1) * d, c);
            x += adv;
        }
    }
    float text_h() const { return 7.0f * std::max(1, int(std::lround(scale * 4.0f))); }
};

std::string num(float v)
{
    char b[32];
    if (std::fabs(v - std::round(v)) < 1e-3f)
        std::snprintf(b, sizeof b, "%d", int(std::lround(v)));
    else
        std::snprintf(b, sizeof b, "%.1f", v);
    return b;
}

// A BT.709 colour given as non-linear SDR values (0..1) in the pattern's signal.
// HDR: the SDR value is decoded with gamma 2.4, placed at the 203-nit HDR
// reference white (ITU-R BT.2408), converted to BT.2020 and PQ-encoded.
void colour_codes(bool hdr, const float v[3], int out[3])
{
    if (!hdr) {
        for (int c = 0; c < 3; c++)
            out[c] = video_code(v[c]);
        return;
    }
    float lin[3];
    for (int c = 0; c < 3; c++)
        lin[c] = std::pow(std::clamp(v[c], 0.0f, 1.0f), 2.4f);
    static const float m[3][3] = {{0.6274f, 0.3293f, 0.0433f}, {0.0691f, 0.9195f, 0.0114f}, {0.0164f, 0.0880f, 0.8956f}};
    for (int r = 0; r < 3; r++) {
        float l = m[r][0] * lin[0] + m[r][1] * lin[1] + m[r][2] * lin[2];
        out[r] = video_code(pq_from_nits(std::max(l, 0.0f) * 203.0f));
    }
}

// The seven bars, brightest first: white, yellow, cyan, green, magenta, red, blue.
const float kBars[7][3] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0}, {1, 0, 1}, {1, 0, 0}, {0, 0, 1}};

void black_clipping(Canvas &cv)
{
    const float W = float(cv.img.w), H = float(cv.img.h);
    cv.fill(64);
    // Bars from below black (should vanish) to just above it (should show).
    const int codes[] = {56, 60, 64, 68, 72, 76, 80, 84, 88, 92};
    const int n = 10;
    const float bw = W / (n * 1.5f + 0.5f);
    for (int i = 0; i < n; i++) {
        float x0 = bw * (0.5f + 1.5f * i);
        cv.rect(x0, H * 0.25f, x0 + bw, H * 0.7f, codes[i]);
        cv.text(num(float(codes[i])), x0 + bw / 2, H * 0.74f, 300);
    }
    // A bright reference so the eye does not adapt to pure black.
    cv.rect(W * 0.45f, H * 0.08f, W * 0.55f, H * 0.16f, video_code(0.75f));
}

void white_clipping(Canvas &cv)
{
    const float W = float(cv.img.w), H = float(cv.img.h);
    cv.fill(940);
    // Bars around reference white (940) up to the top code: the ones above 940
    // stay visible until the display clips.
    const int n = 13;
    const float bw = W / (n * 1.5f + 0.5f);
    for (int i = 0; i < n; i++) {
        int code = 920 + 8 * i; // 920 .. 1016
        float x0 = bw * (0.5f + 1.5f * i);
        cv.rect(x0, H * 0.25f, x0 + bw, H * 0.7f, code);
        cv.text(num(float(code)), x0 + bw / 2, H * 0.74f, 500);
    }
}

void grey_steps(Canvas &cv)
{
    const float W = float(cv.img.w), H = float(cv.img.h);
    const int n = 21;
    for (int i = 0; i < n; i++) {
        float p = i * 5.0f;
        cv.rect(W * i / n, 0, W * (i + 1) / n, H, video_code(p / 100.0f));
        cv.text(num(p), W * (i + 0.5f) / n, H * 0.9f, p < 45 ? video_code(0.6f) : 64);
    }
}

void grey_ramp(Canvas &cv)
{
    const int W = cv.img.w, H = cv.img.h;
    // Top: the full range; bottom: the shadows (0..20 %) stretched out.
    for (int x = 0; x < W; x++) {
        float t = (x + 0.5f) / W;
        int top = video_code(t), bot = video_code(t * 0.2f);
        for (int y = 0; y < H; y++)
            cv.grey(x, y, y < H / 2 ? top : bot);
    }
    for (int i = 0; i <= 10; i++) {
        float x = W * i / 10.0f;
        x = std::clamp(x, cv.text_h(), W - cv.text_h());
        cv.text(num(i * 10.0f), x, H * 0.5f - cv.text_h() * 1.6f, i < 5 ? video_code(0.7f) : 64);
        cv.text(num(i * 2.0f), x, H * 0.5f + cv.text_h() * 0.6f, video_code(0.7f));
    }
}

void colour_bars(Canvas &cv)
{
    const float W = float(cv.img.w), H = float(cv.img.h);
    for (int row = 0; row < 2; row++) {
        const float lvl = row == 0 ? 0.75f : 1.0f; // 75 % bars over 100 % bars
        const float y0 = row == 0 ? 0 : H * 2 / 3, y1 = row == 0 ? H * 2 / 3 : H;
        for (int i = 0; i < 7; i++) {
            float v[3] = {kBars[i][0] * lvl, kBars[i][1] * lvl, kBars[i][2] * lvl};
            int c[3];
            colour_codes(cv.img.hdr, v, c);
            cv.rect(W * i / 7, y0, W * (i + 1) / 7, y1, c[0], c[1], c[2]);
        }
    }
}

void colour_saturation(Canvas &cv)
{
    const float W = float(cv.img.w), H = float(cv.img.h);
    // Rows red, green, blue, cyan, magenta, yellow; columns 0..100 % saturation
    // at 75 % level, mixed in linear light toward a grey of the same luminance.
    const float cols[6][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 1, 1}, {1, 0, 1}, {1, 1, 0}};
    const int ns = 5;
    const float label_h = H * 0.08f, rh = (H - label_h) / 6;
    for (int r = 0; r < 6; r++) {
        const float *C = cols[r];
        const float Y = 0.2126f * C[0] + 0.7152f * C[1] + 0.0722f * C[2];
        for (int s = 0; s < ns; s++) {
            const float sat = s / float(ns - 1);
            float v[3];
            for (int c = 0; c < 3; c++) {
                float lin = (Y + sat * (C[c] - Y)) * std::pow(0.75f, 2.4f);
                v[c] = std::pow(lin, 1.0f / 2.4f);
            }
            int code[3];
            colour_codes(cv.img.hdr, v, code);
            cv.rect(W * s / ns, label_h + rh * r, W * (s + 1) / ns, label_h + rh * (r + 1), code[0], code[1], code[2]);
        }
    }
    cv.rect(0, 0, W, label_h, 64);
    for (int s = 0; s < ns; s++)
        cv.text(num(100.0f * s / (ns - 1)) + "%", W * (s + 0.5f) / ns, (label_h - cv.text_h()) / 2, video_code(0.6f));
}

void sharpness(Canvas &cv)
{
    // Real output pixels: line pairs of 1, 2, 3 and 4 pixels, across and down,
    // and a one-pixel checkerboard in the middle. Soft edges, ringing or
    // missing lines show scaling, sharpening or focus problems.
    const int W = cv.img.w, H = cv.img.h;
    const int hi = video_code(0.85f), lo = video_code(0.1f);
    cv.fill(video_code(0.4f));
    const int bw = W / 10, bh = H / 4;
    for (int k = 0; k < 4; k++) {
        const int p = k + 1; // line width in pixels
        // vertical lines (horizontal detail), left half
        int x0 = W / 20 + k * (bw + W / 40), y0 = H / 8;
        for (int y = y0; y < y0 + bh; y++)
            for (int x = x0; x < x0 + bw; x++)
                cv.grey(x, y, ((x - x0) / p) % 2 ? lo : hi);
        // horizontal lines (vertical detail), bottom row
        y0 = H * 5 / 8;
        for (int y = y0; y < y0 + bh; y++)
            for (int x = x0; x < x0 + bw; x++)
                cv.grey(x, y, ((y - y0) / p) % 2 ? lo : hi);
        cv.text(num(float(p)), x0 + bw / 2.0f, H / 8.0f - cv.text_h() * 1.5f, hi);
    }
    // checkerboard and a thin cross on the right
    const int cx0 = W * 6 / 10, cy0 = H / 8, cs = std::min(W * 3 / 10, H * 3 / 4);
    for (int y = cy0; y < cy0 + cs; y++)
        for (int x = cx0; x < cx0 + cs; x++)
            cv.grey(x, y, (x + y) % 2 ? lo : hi);
    const int mx = cx0 + cs / 2, my = cy0 + cs / 2;
    cv.rect(float(mx), float(cy0), float(mx + 1), float(cy0 + cs), hi);
    cv.rect(float(cx0), float(my), float(cx0 + cs), float(my + 1), hi);
}

void framing(Canvas &cv)
{
    // Edges of the raster: a 1-pixel border must be visible on every side if
    // nothing is cut off. Lines at 2.5 % and 5 % in, a centre cross and a
    // circle (round on screen when the shape is right).
    const int W = cv.img.w, H = cv.img.h;
    const int white = video_code(0.8f), dim = video_code(0.35f);
    cv.fill(64);
    auto frame = [&](float f, int c) {
        float dx = W * f, dy = H * f;
        cv.rect(dx, dy, W - dx, dy + 1, c);
        cv.rect(dx, H - dy - 1, W - dx, H - dy, c);
        cv.rect(dx, dy, dx + 1, H - dy, c);
        cv.rect(W - dx - 1, dy, W - dx, H - dy, c);
    };
    frame(0.0f, white);
    frame(0.025f, dim);
    frame(0.05f, dim);
    cv.rect(W / 2.0f, 0, W / 2.0f + 1, float(H), dim);
    cv.rect(0, H / 2.0f, float(W), H / 2.0f + 1, dim);
    const float r = H * 0.4f, t = std::max(1.0f, cv.scale * 2.0f);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float d = std::hypot(x + 0.5f - W / 2.0f, y + 0.5f - H / 2.0f);
            if (std::fabs(d - r) < t / 2)
                cv.grey(x, y, white);
        }
    cv.text("2.5", W * 0.025f + cv.text_h() * 2.5f, H * 0.025f + cv.text_h() * 0.5f, dim);
    cv.text("5", W * 0.05f + cv.text_h() * 1.5f, H * 0.05f + cv.text_h() * 0.5f, dim);
}

void window(Canvas &cv, float level)
{
    const float W = float(cv.img.w), H = float(cv.img.h);
    cv.fill(64);
    const float s = std::sqrt(0.10f); // 10 % of the screen area
    cv.rect(W * (1 - s) / 2, H * (1 - s) / 2, W * (1 + s) / 2, H * (1 + s) / 2, video_code(level / 100.0f));
}

void hdr_highlights(Canvas &cv)
{
    // Boxes at fixed brightness, each with an inner square a few code values
    // brighter. Where the inner square disappears, highlights are clipped.
    const float W = float(cv.img.w), H = float(cv.img.h);
    cv.fill(64);
    const float nits[12] = {100, 200, 400, 600, 800, 1000, 1500, 2000, 3000, 4000, 6000, 10000};
    const float bw = W / 7.0f, bh = H / 3.2f;
    for (int i = 0; i < 12; i++) {
        const int col = i % 6, row = i / 6;
        const float x0 = bw * (0.5f + col * 1.0f), y0 = H * 0.1f + row * (bh + H * 0.15f);
        const float x1 = x0 + bw * 0.85f, y1 = y0 + bh;
        const int outer = video_code(pq_from_nits(nits[i]));
        const int inner = std::min(outer + 12, 1019);
        cv.rect(x0, y0, x1, y1, outer);
        const float iw = (x1 - x0) * 0.3f, ih = (y1 - y0) * 0.3f;
        cv.rect((x0 + x1) / 2 - iw, (y0 + y1) / 2 - ih, (x0 + x1) / 2 + iw, (y0 + y1) / 2 + ih,
                i == 11 ? outer : inner); // 10000 is the top of PQ
        cv.text(num(nits[i]), (x0 + x1) / 2, y1 + cv.text_h() * 0.6f, video_code(pq_from_nits(100.0f)));
    }
}

} // namespace

bool render_setup_pattern(const std::string &name, bool hdr, float level, int w, int h, PatternImage &out)
{
    const auto &names = setup_pattern_names();
    if (std::find(names.begin(), names.end(), name) == names.end() || w <= 0 || h <= 0)
        return false;
    out.w = w;
    out.h = h;
    out.hdr = hdr || name == "hdr_highlights";
    out.rgba.assign(size_t(w) * h * 4, 0);
    Canvas cv{out, h / 1080.0f};
    cv.fill(64);
    level = std::clamp(level, 0.0f, 100.0f);
    if (name == "black_clipping") black_clipping(cv);
    else if (name == "white_clipping") white_clipping(cv);
    else if (name == "grey_steps") grey_steps(cv);
    else if (name == "grey_ramp") grey_ramp(cv);
    else if (name == "colour_bars") colour_bars(cv);
    else if (name == "colour_saturation") colour_saturation(cv);
    else if (name == "sharpness") sharpness(cv);
    else if (name == "framing") framing(cv);
    else if (name == "window") window(cv, level);
    else if (name == "full_field") cv.fill(video_code(level / 100.0f));
    else if (name == "hdr_highlights") hdr_highlights(cv);
    return true;
}

} // namespace kestrel
