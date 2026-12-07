// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/frame_stats.hpp"

#include <algorithm>
#include <cmath>

namespace kestrel {

float FrameStats::percentile_pq(float pct) const
{
    if (pixels == 0)
        return 0.0f;
    double target = std::clamp(pct, 0.0f, 100.0f) / 100.0 * double(pixels);
    double acc = 0;
    for (int i = 0; i < kHistBins; i++) {
        double next = acc + hist[i];
        if (next >= target && hist[i] > 0) {
            double frac = (target - acc) / double(hist[i]);
            float pq = (float(i) + float(frac)) / kHistBins;
            return std::min(pq, max_pq > 0 ? max_pq : pq);
        }
        acc = next;
    }
    return max_pq;
}

std::vector<uint32_t> FrameStats::coarse_hist(int bins) const
{
    bins = std::clamp(bins, 1, kHistBins);
    const int per = kHistBins / bins;
    std::vector<uint32_t> out(size_t(bins), 0);
    for (int i = 0; i < kHistBins; i++)
        out[size_t(std::min(i / per, bins - 1))] += hist[i];
    return out;
}

void measure_picture(const AnalysisImage &img, const MeasureOptions &opt, FrameStats &st)
{
    st.hist.fill(0);
    st.zones.fill(0);
    st.pixels = 0;
    st.max_pq = st.avg_pq = st.lit_fraction = st.tint_rb = st.tint_g = 0;
    const int w = img.width, h = img.height;
    if (w <= 0 || h <= 0)
        return;

    // The picture rectangle: inside the bars, one more row / column dropped at
    // each bar so its soft edge is not measured as picture.
    auto edge = [](float frac, int n) {
        int px = int(std::lround(std::clamp(frac, 0.0f, 0.5f) * n));
        return px > 0 ? px + 1 : 0;
    };
    int x0 = edge(opt.bar_left, w), x1 = w - edge(opt.bar_right, w);
    int y0 = edge(opt.bar_top, h), y1 = h - edge(opt.bar_bottom, h);
    if (x1 - x0 < 4 || y1 - y0 < 4) { // nonsense bars: measure the whole frame
        x0 = y0 = 0;
        x1 = w;
        y1 = h;
    }
    const int pw = x1 - x0, ph = y1 - y0;

    std::array<double, kZones> zsum{};
    std::array<uint32_t, kZones> zn{};
    double sum_lit = 0, rb = 0, g = 0;
    uint64_t lit = 0;
    for (int y = y0; y < y1; y++) {
        if (y >= opt.exclude_y0 && y < opt.exclude_y1)
            continue;
        const int zr = std::min((y - y0) * kZoneRows / ph, kZoneRows - 1);
        for (int x = x0; x < x1; x++) {
            const float *p = img.px(x, y);
            float m = std::clamp(std::max({p[0], p[1], p[2]}), 0.0f, 1.0f);
            int bin = std::min(int(m * kHistBins), kHistBins - 1);
            st.hist[bin]++;
            st.pixels++;
            st.max_pq = std::max(st.max_pq, m);
            const int z = zr * kZoneCols + std::min((x - x0) * kZoneCols / pw, kZoneCols - 1);
            zsum[z] += m;
            zn[z]++;
            if (m >= opt.black_cutoff_pq) {
                sum_lit += m;
                rb += p[0] - p[2];
                g += p[1] - 0.5 * (p[0] + p[2]);
                lit++;
            }
        }
    }
    for (int z = 0; z < kZones; z++)
        st.zones[z] = zn[z] ? float(zsum[z] / zn[z]) : 0.0f;
    if (lit) {
        st.avg_pq = float(sum_lit / double(lit));
        st.tint_rb = float(rb / double(lit));
        st.tint_g = float(g / double(lit));
    }
    st.lit_fraction = st.pixels ? float(double(lit) / double(st.pixels)) : 0.0f;
}

FrameStats measure_frame(const AnalysisImage &img, const MeasureOptions &opt)
{
    FrameStats st;
    const int w = img.width, h = img.height;
    st.row_max.assign(h, 0.0f);
    st.row_mean.assign(h, 0.0f);
    st.row_bright.assign(h, 0.0f);
    st.col_max.assign(w, 0.0f);
    st.col_mean.assign(w, 0.0f);
    if (w <= 0 || h <= 0)
        return st;

    for (int y = 0; y < h; y++) {
        float rmax = 0;
        double rsum = 0;
        int bright = 0;
        for (int x = 0; x < w; x++) {
            const float *p = img.px(x, y);
            float m = std::clamp(std::max({p[0], p[1], p[2]}), 0.0f, 1.0f);
            rmax = std::max(rmax, m);
            rsum += m;
            bright += m >= opt.bright_pq;
            st.col_max[x] = std::max(st.col_max[x], m);
            st.col_mean[x] += m;
        }
        st.row_max[y] = rmax;
        st.row_mean[y] = float(rsum / w);
        st.row_bright[y] = float(bright) / w;
    }
    for (int x = 0; x < w; x++)
        st.col_mean[x] /= h;
    measure_picture(img, opt, st);
    return st;
}

} // namespace kestrel
