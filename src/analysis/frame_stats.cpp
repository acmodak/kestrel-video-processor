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

    double sum_lit = 0;
    uint64_t lit = 0;
    for (int y = 0; y < h; y++) {
        bool excluded = y >= opt.exclude_y0 && y < opt.exclude_y1;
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
            if (excluded)
                continue;
            int bin = std::min(int(m * kHistBins), kHistBins - 1);
            st.hist[bin]++;
            st.pixels++;
            st.max_pq = std::max(st.max_pq, m);
            if (m >= opt.black_cutoff_pq) {
                sum_lit += m;
                lit++;
            }
        }
        st.row_max[y] = rmax;
        st.row_mean[y] = float(rsum / w);
        st.row_bright[y] = float(bright) / w;
    }
    for (int x = 0; x < w; x++)
        st.col_mean[x] /= h;
    st.avg_pq = lit ? float(sum_lit / double(lit)) : 0.0f;
    st.lit_fraction = st.pixels ? float(double(lit) / double(st.pixels)) : 0.0f;
    return st;
}

} // namespace kestrel
