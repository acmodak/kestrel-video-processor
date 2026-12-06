// SPDX-License-Identifier: GPL-3.0-or-later
// CPU reference motion estimator: coarse-to-fine dense Lucas-Kanade.
//
// Not the quality target (that is RIFE on the GPU), but it runs anywhere, makes
// the whole interpolation path testable without CUDA, and at 480x270 it keeps up
// with 24 fps sources on a few cores.
#include "interp/flow.hpp"

#include <algorithm>
#include <cmath>
#include <thread>

namespace kestrel {

namespace {

struct Img {
    int w = 0, h = 0;
    std::vector<float> p;
    Img() = default;
    Img(int w_, int h_) : w(w_), h(h_), p(size_t(w_) * h_, 0.0f) {}
    float &at(int x, int y) { return p[size_t(y) * w + x]; }
    float at(int x, int y) const { return p[size_t(y) * w + x]; }
    float clamped(int x, int y) const
    {
        x = std::clamp(x, 0, w - 1);
        y = std::clamp(y, 0, h - 1);
        return at(x, y);
    }
    float bilinear(float x, float y) const
    {
        x = std::clamp(x, 0.0f, float(w - 1));
        y = std::clamp(y, 0.0f, float(h - 1));
        int x0 = int(x), y0 = int(y);
        int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        float fx = x - x0, fy = y - y0;
        float a = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * fx;
        float b = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * fx;
        return a + (b - a) * fy;
    }
};

Img downsample(const Img &s)
{
    Img d(std::max(s.w / 2, 1), std::max(s.h / 2, 1));
    for (int y = 0; y < d.h; y++)
        for (int x = 0; x < d.w; x++)
            d.at(x, y) = 0.25f * (s.clamped(2 * x, 2 * y) + s.clamped(2 * x + 1, 2 * y) +
                                  s.clamped(2 * x, 2 * y + 1) + s.clamped(2 * x + 1, 2 * y + 1));
    return d;
}

// Separable box filter of radius r, in place.
void box_filter(Img &im, int r)
{
    std::vector<float> tmp(std::max(im.w, im.h));
    const float norm = 1.0f / float(2 * r + 1);
    for (int y = 0; y < im.h; y++) {
        float acc = 0;
        for (int k = -r; k <= r; k++)
            acc += im.clamped(k, y);
        for (int x = 0; x < im.w; x++) {
            tmp[x] = acc * norm;
            acc += im.clamped(x + r + 1, y) - im.clamped(x - r, y);
        }
        for (int x = 0; x < im.w; x++)
            im.at(x, y) = tmp[x];
    }
    for (int x = 0; x < im.w; x++) {
        float acc = 0;
        for (int k = -r; k <= r; k++)
            acc += im.clamped(x, k);
        for (int y = 0; y < im.h; y++) {
            tmp[y] = acc * norm;
            acc += im.clamped(x, y + r + 1) - im.clamped(x, y - r);
        }
        for (int y = 0; y < im.h; y++)
            im.at(x, y) = tmp[y];
    }
}

// One direction of coarse-to-fine dense LK: flow from a to b.
void lk_flow(const Img &a0, const Img &b0, std::vector<float> &out)
{
    std::vector<Img> pa{a0}, pb{b0};
    while (pa.back().w > 24 && pa.back().h > 24 && pa.size() < 6) {
        pa.push_back(downsample(pa.back()));
        pb.push_back(downsample(pb.back()));
    }
    const int levels = int(pa.size());

    Img u(pa.back().w, pa.back().h), v(pa.back().w, pa.back().h);
    for (int L = levels - 1; L >= 0; L--) {
        const Img &A = pa[L], &B = pb[L];
        if (u.w != A.w || u.h != A.h) {
            // Upsample the flow from the coarser level.
            Img nu(A.w, A.h), nv(A.w, A.h);
            float sx = float(u.w) / A.w, sy = float(u.h) / A.h;
            for (int y = 0; y < A.h; y++)
                for (int x = 0; x < A.w; x++) {
                    nu.at(x, y) = u.bilinear((x + 0.5f) * sx - 0.5f, (y + 0.5f) * sy - 0.5f) / sx;
                    nv.at(x, y) = v.bilinear((x + 0.5f) * sx - 0.5f, (y + 0.5f) * sy - 0.5f) / sy;
                }
            u = std::move(nu);
            v = std::move(nv);
        }
        const int iters = L == 0 ? 2 : 3;
        const int radius = L == 0 ? 3 : 4;
        for (int it = 0; it < iters; it++) {
            Img ixx(A.w, A.h), ixy(A.w, A.h), iyy(A.w, A.h), ixt(A.w, A.h), iyt(A.w, A.h);
            for (int y = 0; y < A.h; y++) {
                for (int x = 0; x < A.w; x++) {
                    float wx = x + u.at(x, y), wy = y + v.at(x, y);
                    float bw = B.bilinear(wx, wy);
                    // Gradients averaged over A and warped B (more robust).
                    float gx = 0.25f * (A.clamped(x + 1, y) - A.clamped(x - 1, y) +
                                        B.bilinear(wx + 1, wy) - B.bilinear(wx - 1, wy));
                    float gy = 0.25f * (A.clamped(x, y + 1) - A.clamped(x, y - 1) +
                                        B.bilinear(wx, wy + 1) - B.bilinear(wx, wy - 1));
                    float gt = bw - A.at(x, y);
                    ixx.at(x, y) = gx * gx;
                    ixy.at(x, y) = gx * gy;
                    iyy.at(x, y) = gy * gy;
                    ixt.at(x, y) = gx * gt;
                    iyt.at(x, y) = gy * gt;
                }
            }
            for (Img *im : {&ixx, &ixy, &iyy, &ixt, &iyt})
                box_filter(*im, radius);
            const float lambda = 1e-5f; // regularisation for flat areas
            for (size_t i = 0; i < u.p.size(); i++) {
                float a = ixx.p[i] + lambda, b = ixy.p[i], d = iyy.p[i] + lambda;
                float det = a * d - b * b;
                if (det < 1e-12f)
                    continue;
                float du = (-d * ixt.p[i] + b * iyt.p[i]) / det;
                float dv = (b * ixt.p[i] - a * iyt.p[i]) / det;
                u.p[i] += std::clamp(du, -2.0f, 2.0f);
                v.p[i] += std::clamp(dv, -2.0f, 2.0f);
            }
        }
        box_filter(u, 1);
        box_filter(v, 1);
    }

    out.resize(size_t(u.w) * u.h * 2);
    for (size_t i = 0; i < u.p.size(); i++) {
        out[i * 2] = u.p[i];
        out[i * 2 + 1] = v.p[i];
    }
}

Img to_img(const FlowImage &f)
{
    FlowImage l = to_luma(f);
    Img im(l.width, l.height);
    im.p = std::move(l.data);
    return im;
}

class CpuFlow final : public FlowEstimator {
public:
    const char *name() const override { return "cpu-lk"; }
    bool estimate(const FlowImage &a, const FlowImage &b, FlowField &out) override
    {
        if (a.width != b.width || a.height != b.height || a.width < 8 || a.height < 8)
            return false;
        Img ia = to_img(a), ib = to_img(b);
        out.width = a.width;
        out.height = a.height;
        // Both directions in parallel.
        std::thread t([&] { lk_flow(ib, ia, out.bwd); });
        lk_flow(ia, ib, out.fwd);
        t.join();
        return true;
    }
};

} // namespace

std::unique_ptr<FlowEstimator> make_cpu_flow() { return std::make_unique<CpuFlow>(); }

} // namespace kestrel
