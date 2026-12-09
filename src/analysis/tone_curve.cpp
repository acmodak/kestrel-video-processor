// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/tone_curve.hpp"

#include "core/color.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace kestrel {

namespace {

constexpr int kCoarse = 64; // histogram bins used for the bright-area limit
constexpr float kHighlightNits = 100.0f; // above this a pixel is a highlight (diffuse white)

// Nits at the centre of each fine histogram bin, computed once.
const std::array<float, kHistBins> &bin_nits()
{
    static const std::array<float, kHistBins> t = [] {
        std::array<float, kHistBins> a{};
        for (int i = 0; i < kHistBins; i++)
            a[size_t(i)] = nits_from_pq((float(i) + 0.5f) / kHistBins);
        return a;
    }();
    return t;
}

// k such that k / ln(1 + k) == m (m > 1): the log shoulder's start slope.
float log_shoulder_k(float m)
{
    double lo = std::log(1e-6), hi = std::log(1e12);
    for (int i = 0; i < 80; i++) {
        double mid = 0.5 * (lo + hi), k = std::exp(mid);
        if (k / std::log1p(k) < m)
            lo = mid;
        else
            hi = mid;
    }
    return float(std::exp(0.5 * (lo + hi)));
}

} // namespace

SceneTargetMeasure measure_scene_target(const FrameStats &st, const SceneTargetParams &p)
{
    SceneTargetMeasure m;
    const float display = std::max(p.display_peak_nits, 1.0f);
    m.target_nits = display;
    const auto &nits = bin_nits();
    constexpr int per = kHistBins / kCoarse;

    std::array<double, kCoarse> count{}, sum{};
    double hl_n = 0, hl_sum = 0, total = 0;
    for (int i = 0; i < kHistBins; i++) {
        const double c = st.hist[size_t(i)];
        if (c <= 0)
            continue;
        const double n = nits[size_t(i)];
        count[size_t(i / per)] += c;
        sum[size_t(i / per)] += c * n;
        total += c;
        if (n > kHighlightNits) {
            hl_n += c;
            hl_sum += c * n;
        }
    }
    if (total <= 0)
        return m;
    m.highlight_nits = hl_n > 0 ? float(hl_sum / hl_n) : 0.0f;

    // Average height of the lit, non-empty bins (bin 0 holds black).
    double lit = 0;
    int used = 0;
    for (int j = 1; j < kCoarse; j++)
        if (count[size_t(j)] > 0) {
            lit += count[size_t(j)];
            used++;
        }
    const double cap = p.bright_area_limit > 0 && used > 0 ? p.bright_area_limit * lit / used : 0.0;

    double w_total = 0, w_sum = 0;
    for (int j = 0; j < kCoarse; j++) {
        double c = count[size_t(j)], s = sum[size_t(j)];
        if (c <= 0)
            continue;
        const float centre = nits_from_pq((float(j) + 0.5f) / kCoarse);
        double f = 1.0;
        if (cap > 0 && centre > kHighlightNits && c > cap)
            f = cap / c; // a flat bright area counts only up to the cap
        w_total += c * f;
        w_sum += s * f;
    }
    m.average_nits = w_total > 0 ? float(w_sum / w_total) : 0.0f;

    if (p.strength <= 0)
        return m;
    // Brighter displays need a little more room: scaled gently around 100 nits.
    const float scale = std::sqrt(display / 100.0f);
    float t = display + 2.0f * (p.strength / 50.0f) * scale * m.average_nits;
    // Never darken further than the highlights need: twice their mean level.
    t = std::min(t, std::max(display, 2.0f * m.highlight_nits));
    m.target_nits = std::max(t, display);
    return m;
}

float tone_curve_pq(float in_pq, float content_peak_nits, const CurveParams &p)
{
    const float display = std::max(p.display_peak_nits, 1.0f);
    const float gain = std::clamp(p.gain, 1e-4f, 1.0f);
    const float knee = std::clamp(p.knee, 0.05f, 0.95f);
    const float s = std::clamp(p.steepness, 0.0f, 1.0f);

    const float u = pq_from_nits(gain * nits_from_pq(std::clamp(in_pq, 0.0f, 1.0f)));
    const float a = pq_from_nits(knee * display);
    const float c = pq_from_nits(display);
    const float b = pq_from_nits(gain * std::max(content_peak_nits, 0.0f));
    if (b <= c) // the scaled content fits: nothing to compress
        return std::min(u, c);
    if (u <= a)
        return u;

    const float t = std::min((u - a) / (b - a), 1.0f);
    const float m = (b - a) / (c - a); // start slope (> 1) that keeps slope 1 at the knee
    // Steep: power shoulder, flattens to slope 0 at the peak.
    const float h_pow = 1.0f - std::pow(1.0f - t, m);
    // Shallow: log shoulder, keeps a slope above 0 up to the peak.
    const float k = log_shoulder_k(m);
    const float h_log = std::log1p(k * t) / std::log1p(k);
    const float h = (1.0f - s) * h_log + s * h_pow;
    return a + (c - a) * h;
}

} // namespace kestrel
