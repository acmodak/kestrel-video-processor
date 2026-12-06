// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/color.hpp"

#include <algorithm>
#include <cmath>

namespace kestrel {

namespace {
constexpr float m1 = 2610.0f / 16384.0f;
constexpr float m2 = 2523.0f / 4096.0f * 128.0f;
constexpr float c1 = 3424.0f / 4096.0f;
constexpr float c2 = 2413.0f / 4096.0f * 32.0f;
constexpr float c3 = 2392.0f / 4096.0f * 32.0f;
} // namespace

float pq_from_nits(float nits)
{
    float y = std::clamp(nits / kPqMaxNits, 0.0f, 1.0f);
    float ym = std::pow(y, m1);
    return std::pow((c1 + c2 * ym) / (1.0f + c3 * ym), m2);
}

float nits_from_pq(float pq)
{
    float e = std::pow(std::clamp(pq, 0.0f, 1.0f), 1.0f / m2);
    float num = std::max(e - c1, 0.0f);
    float den = c2 - c3 * e;
    return kPqMaxNits * std::pow(num / den, 1.0f / m1);
}

float bt1886_eotf(float v, float white_nits, float black_nits)
{
    const float g = 2.4f;
    float lw = std::pow(white_nits, 1.0f / g), lb = std::pow(black_nits, 1.0f / g);
    float a = std::pow(lw - lb, g);
    float b = lb / (lw - lb);
    return a * std::pow(std::max(v + b, 0.0f), g);
}

} // namespace kestrel
