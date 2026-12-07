// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/waveform.hpp"

#include "core/color.hpp"

#include <algorithm>
#include <cmath>

namespace kestrel {

float waveform_level(float nits, float top_nits)
{
    const float t = pq_from_nits(std::max(top_nits, 1e-3f));
    return pq_from_nits(std::max(nits, 0.0f)) / t;
}

float waveform_nits(float level, float top_nits)
{
    return nits_from_pq(std::clamp(level, 0.0f, 1.0f) * pq_from_nits(std::max(top_nits, 1e-3f)));
}

Waveform compute_waveform(const AnalysisImage &img, const WaveformParams &p)
{
    Waveform w;
    w.columns = std::clamp(p.columns, 8, 1024);
    w.levels = std::clamp(p.levels, 8, 1024);
    w.mode = p.mode == "luma" || p.mode == "rgb" || p.mode == "parade" ? p.mode : "max";
    w.scale = p.scale == "display" ? "display" : "source";
    const bool display = w.scale == "display";
    w.top_nits = display ? std::max(p.display_peak_nits, 1.0f) : kPqMaxNits;
    const int ntr = w.mode == "rgb" || w.mode == "parade" ? 3 : 1;
    const bool colour = p.colour && ntr == 1;
    w.clipped.assign(w.columns, 0);
    w.black.assign(w.columns, 0);
    if (img.width <= 0 || img.height <= 0)
        return w;

    // Tone curve as a table over the brightest channel's PQ value.
    const int TL = 1024;
    std::vector<float> tone_lut;
    if (display) {
        tone_lut.resize(TL);
        for (int i = 0; i < TL; i++) {
            float n = nits_from_pq(i / float(TL - 1));
            tone_lut[i] = p.tone ? p.tone(n) : std::min(n, w.top_nits);
        }
    }
    const float top_pq = pq_from_nits(w.top_nits);
    const size_t cells = size_t(w.columns) * w.levels;
    std::vector<std::vector<uint32_t>> counts(ntr, std::vector<uint32_t>(cells, 0));
    std::vector<float> csum(colour ? cells * 3 : 0, 0.0f);

    for (int y = 0; y < img.height; y++)
        for (int x = 0; x < img.width; x++) {
            const float *px = img.px(x, y);
            const int col = int(int64_t(x) * w.columns / img.width);
            float n[3];
            for (int c = 0; c < 3; c++)
                n[c] = nits_from_pq(std::clamp(px[c], 0.0f, 1.0f));
            const float mpq = std::clamp(std::max({px[0], px[1], px[2]}), 0.0f, 1.0f);
            if (mpq < 1e-3f)
                w.black[col]++;
            if (display) {
                // Scale all three channels by what the curve does to the brightest one.
                const float m = std::max({n[0], n[1], n[2]});
                const float fi = mpq * (TL - 1);
                const int i0 = std::min(int(fi), TL - 2);
                const float mo = tone_lut[i0] + (tone_lut[i0 + 1] - tone_lut[i0]) * (fi - i0);
                const float k = m > 0 ? mo / m : 0.0f;
                for (float &v : n)
                    v *= k;
            }
            const float mx = std::max({n[0], n[1], n[2]});
            if (mx >= w.top_nits * 0.995f)
                w.clipped[col]++;
            auto level_of = [&](float nits) {
                const float l = pq_from_nits(std::min(nits, w.top_nits)) / top_pq;
                return std::clamp(int(l * w.levels), 0, w.levels - 1);
            };
            if (ntr == 3) {
                for (int c = 0; c < 3; c++)
                    counts[c][size_t(level_of(n[c])) * w.columns + col]++;
            } else {
                const float v = w.mode == "luma" ? 0.2627f * n[0] + 0.6780f * n[1] + 0.0593f * n[2] : mx;
                const size_t cell = size_t(level_of(v)) * w.columns + col;
                counts[0][cell]++;
                if (colour)
                    for (int c = 0; c < 3; c++)
                        csum[cell * 3 + c] += n[c];
            }
        }

    // Densities: square root of the count relative to the busiest cell.
    for (int t = 0; t < ntr; t++) {
        uint32_t mx = 1;
        for (uint32_t v : counts[t])
            mx = std::max(mx, v);
        std::vector<uint8_t> d(cells);
        for (size_t i = 0; i < cells; i++)
            d[i] = counts[t][i] ? uint8_t(std::max(1L, std::lround(255.0 * std::sqrt(double(counts[t][i]) / mx)))) : 0;
        w.traces.push_back(std::move(d));
    }
    if (colour) {
        // Average colour of each cell, BT.2020 -> BT.709, brightest channel to 1.
        w.colour.assign(cells * 3, 0);
        for (size_t i = 0; i < cells; i++) {
            if (!counts[0][i])
                continue;
            const float *s = &csum[i * 3];
            float r = 1.6605f * s[0] - 0.5876f * s[1] - 0.0728f * s[2];
            float g = -0.1246f * s[0] + 1.1329f * s[1] - 0.0083f * s[2];
            float b = -0.0182f * s[0] - 0.1006f * s[1] + 1.1187f * s[2];
            r = std::max(r, 0.0f), g = std::max(g, 0.0f), b = std::max(b, 0.0f);
            const float m = std::max({r, g, b});
            if (m <= 0) {
                w.colour[i * 3] = w.colour[i * 3 + 1] = w.colour[i * 3 + 2] = 255;
                continue;
            }
            const float v[3] = {r / m, g / m, b / m};
            for (int c = 0; c < 3; c++)
                w.colour[i * 3 + c] = uint8_t(std::lround(255.0f * std::pow(v[c], 1.0f / 2.2f)));
        }
    }
    return w;
}

} // namespace kestrel
