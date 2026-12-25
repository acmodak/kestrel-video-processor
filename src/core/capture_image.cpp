// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/capture_image.hpp"

#include <algorithm>
#include <cmath>

namespace kestrel {

namespace {
// NaN-safe: anything that isn't a number becomes 0.
float unit(float v) { return v > 0.0f ? std::min(v, 1.0f) : 0.0f; }
float srgb(float v) { return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f; }
} // namespace

CaptureImage capture_image(const std::vector<float> &rgba, int w, int h, const CaptureColor &c)
{
    CaptureImage out;
    const size_t n = size_t(w) * size_t(h);
    if (w <= 0 || h <= 0 || rgba.size() < n * 4)
        return out;
    out.w = w;
    out.h = h;
    out.pq = c.pq;
    out.bits = c.pq ? 16 : 8;
    out.rgb.resize(n * 3 * (out.bits / 8));
    if (c.pq) {
        for (size_t i = 0; i < n; i++)
            for (int k = 0; k < 3; k++) {
                const unsigned v = unsigned(unit(rgba[i * 4 + k]) * 65535.0f + 0.5f);
                out.rgb[(i * 3 + k) * 2] = uint8_t(v >> 8);
                out.rgb[(i * 3 + k) * 2 + 1] = uint8_t(v & 255);
            }
        return out;
    }
    // Tables: a 4K picture has 25 million values.
    constexpr int N = 4096;
    std::vector<float> lin(N + 1);
    for (int i = 0; i <= N; i++)
        lin[i] = std::pow(float(i) / N, c.gamma);
    auto to_linear = [&](float v) {
        const float p = unit(v) * N;
        const int i = std::min(int(p), N - 1);
        return lin[i] + (lin[i + 1] - lin[i]) * (p - i);
    };
    // Indexed by the square root, so the dark end has enough steps.
    std::vector<uint8_t> enc(N * 4 + 1);
    for (int i = 0; i <= N * 4; i++) {
        const float r = float(i) / (N * 4);
        enc[i] = uint8_t(unit(srgb(r * r)) * 255.0f + 0.5f);
    }
    for (size_t i = 0; i < n; i++) {
        const float r = to_linear(rgba[i * 4]), g = to_linear(rgba[i * 4 + 1]), b = to_linear(rgba[i * 4 + 2]);
        float o[3] = {r, g, b};
        if (c.bt2020) { // BT.2020 -> BT.709 primaries (linear light)
            o[0] = 1.660491f * r - 0.587641f * g - 0.072850f * b;
            o[1] = -0.124550f * r + 1.132900f * g - 0.008349f * b;
            o[2] = -0.018151f * r - 0.100579f * g + 1.118730f * b;
        }
        for (int k = 0; k < 3; k++)
            out.rgb[i * 3 + k] = enc[int(std::sqrt(unit(o[k])) * (N * 4) + 0.5f)];
    }
    return out;
}

} // namespace kestrel
