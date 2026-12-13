// SPDX-License-Identifier: GPL-3.0-or-later
// Fitting a picture to a motion network with a fixed input size.
//
// A RIFE export has one fixed size (its warp layer bakes the sampling grid in),
// but the motion picture's height follows the film's shape: a 1920x1040 film at
// flow_width 960 is 960x520, a scope film 960x400. Rather than one engine per
// shape, the picture is centred in the engine's frame with its edge pixels
// repeated outwards, and the motion is cropped back. Motion is in pixels, so
// the crop needs no rescaling. Header-only: the TensorRT plugin and the tests
// both use it.
#pragma once

#include <algorithm>
#include <cstddef>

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

} // namespace kestrel
