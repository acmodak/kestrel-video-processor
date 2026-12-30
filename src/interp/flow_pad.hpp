// SPDX-License-Identifier: GPL-3.0-or-later
// Fitting a picture to a motion network with a fixed input size.
//
// A RIFE export has one fixed size (its warp layer bakes the sampling grid in),
// but the motion picture's height follows the film's shape: a 1920x1040 film at
// flow_width 960 is 960x520, a scope film 960x400. Rather than one engine per
// shape, the picture is centred in the engine's frame with its edge pixels
// repeated outwards, and the motion is cropped back. Motion is in pixels, so
// the crop needs no rescaling.
//
// A picture bigger than the engine in either direction (a 4:3 or DVD source
// stored as 720x480 is 960x640 at flow_width 960) is first shrunk to fit,
// keeping its shape, and the motion is scaled back up to the picture's size.
// Header-only: the TensorRT plugin and the tests both use it.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace kestrel {

struct PadOffset {
    int x = 0, y = 0;
};

// Where a w x h picture sits inside a pw x ph frame (centred).
inline PadOffset pad_offset(int w, int h, int pw, int ph) { return {(pw - w) / 2, (ph - h) / 2}; }

// `planes` planes of w x h (planar, row-major) into the middle of pw x ph,
// repeating the nearest edge pixel into the border. Needs pw >= w, ph >= h.
inline void pad_planes(const float *src, int planes, int w, int h, float *dst, int pw, int ph)
{
    const PadOffset o = pad_offset(w, h, pw, ph);
    for (int c = 0; c < planes; c++) {
        const float *s = src + size_t(c) * w * h;
        float *d = dst + size_t(c) * pw * ph;
        for (int y = 0; y < ph; y++) {
            const float *row = s + size_t(std::clamp(y - o.y, 0, h - 1)) * w;
            float *out = d + size_t(y) * pw;
            std::fill(out, out + o.x, row[0]);
            std::copy(row, row + w, out + o.x);
            std::fill(out + o.x + w, out + pw, row[w - 1]);
        }
    }
}

// The inverse: the w x h middle of each pw x ph plane.
inline void crop_planes(const float *src, int planes, int pw, int ph, float *dst, int w, int h)
{
    const PadOffset o = pad_offset(w, h, pw, ph);
    for (int c = 0; c < planes; c++) {
        const float *s = src + size_t(c) * pw * ph;
        float *d = dst + size_t(c) * w * h;
        for (int y = 0; y < h; y++)
            std::copy_n(s + size_t(y + o.y) * pw + o.x, w, d + size_t(y) * w);
    }
}

struct FitSize {
    int w = 0, h = 0;
};

// The largest size with the w x h picture's shape that fits in pw x ph; the
// picture's own size when it already fits (pictures are never enlarged).
inline FitSize fit_size(int w, int h, int pw, int ph)
{
    if (w <= pw && h <= ph)
        return {w, h};
    const double s = std::min(double(pw) / w, double(ph) / h);
    return {std::clamp(int(std::lround(w * s)), 1, pw), std::clamp(int(std::lround(h * s)), 1, ph)};
}

// `planes` planes of w x h resampled to dw x dh (bilinear, pixel centres
// aligned, edges clamped). Rows are blended first (vectorises), then sampled
// across with a column table worked out once per call.
inline void resize_planes(const float *src, int planes, int w, int h, float *dst, int dw, int dh)
{
    const float sx = float(w) / dw, sy = float(h) / dh;
    std::vector<int> cx0(dw), cx1(dw);
    std::vector<float> ctx(dw), row(w);
    for (int x = 0; x < dw; x++) {
        const float fx = std::clamp((x + 0.5f) * sx - 0.5f, 0.0f, float(w - 1));
        cx0[x] = int(fx);
        cx1[x] = std::min(cx0[x] + 1, w - 1);
        ctx[x] = fx - cx0[x];
    }
    for (int c = 0; c < planes; c++) {
        const float *s = src + size_t(c) * w * h;
        float *d = dst + size_t(c) * dw * dh;
        for (int y = 0; y < dh; y++) {
            const float fy = std::clamp((y + 0.5f) * sy - 0.5f, 0.0f, float(h - 1));
            const int y0 = int(fy), y1 = std::min(y0 + 1, h - 1);
            const float ty = fy - y0;
            const float *r0 = s + size_t(y0) * w, *r1 = s + size_t(y1) * w;
            for (int x = 0; x < w; x++)
                row[x] = r0[x] + (r1[x] - r0[x]) * ty;
            float *out = d + size_t(y) * dw;
            for (int x = 0; x < dw; x++) {
                const float l = row[cx0[x]], r = row[cx1[x]];
                out[x] = l + (r - l) * ctx[x];
            }
        }
    }
}

} // namespace kestrel
