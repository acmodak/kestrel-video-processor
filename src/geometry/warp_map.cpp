// SPDX-License-Identifier: GPL-3.0-or-later
#include "geometry/warp_map.hpp"

#include <cmath>

namespace kestrel {

// Serendipity (8-node quadratic) shape functions on xi, eta in [-1, 1].
// Node order matches GeometrySettings::points: TL, T, TR, R, BR, B, BL, L
// (eta = -1 is the top edge).
static void shape8(float xi, float eta, float N[8])
{
    static const float nx[8] = {-1, 0, 1, 1, 1, 0, -1, -1};
    static const float ny[8] = {-1, -1, -1, 0, 1, 1, 1, 0};
    for (int i = 0; i < 8; i++) {
        float a = nx[i], b = ny[i];
        if (a != 0 && b != 0)
            N[i] = 0.25f * (1 + xi * a) * (1 + eta * b) * (xi * a + eta * b - 1);
        else if (a == 0)
            N[i] = 0.5f * (1 - xi * xi) * (1 + eta * b);
        else
            N[i] = 0.5f * (1 + xi * a) * (1 - eta * eta);
    }
}

void keystone_offset(const GeometrySettings &g, float x, float y, float *dx, float *dy)
{
    float N[8];
    shape8(x * 2 - 1, y * 2 - 1, N);
    float ox = 0, oy = 0;
    for (int i = 0; i < 8; i++) {
        ox += N[i] * g.points[i][0];
        oy += N[i] * g.points[i][1];
    }
    *dx = ox;
    *dy = oy;
}

WarpMap build_warp_map(const Placement &p, const GeometrySettings &g, int out_w, int out_h,
                       int gw, int gh)
{
    WarpMap m;
    m.grid_w = gw;
    m.grid_h = gh;
    m.uv.resize(size_t(gw) * gh * 2);
    m.identity = !p.needs_warp;

    NlsCurve nls(p.nls);
    const float ow = float(out_w), oh = float(out_h);
    const float aspect = ow / oh;
    const bool geo = g.enabled;

    for (int j = 0; j < gh; j++) {
        for (int i = 0; i < gw; i++) {
            float ox = float(i) / (gw - 1), oy = float(j) / (gh - 1);
            float qx = ox, qy = oy;

            if (geo) {
                // Keystone: the user moved control points by `offset`; invert the
                // forward map q -> q + offset(q) by fixed-point iteration.
                for (int it = 0; it < 12; it++) {
                    float dx, dy;
                    keystone_offset(g, qx, qy, &dx, &dy);
                    qx = ox - dx;
                    qy = oy - dy;
                }
                // Barrel / pincushion around the centre (aspect-corrected radius).
                if (g.barrel != 0.0f) {
                    float cx = (qx - 0.5f) * aspect, cy = qy - 0.5f;
                    float r2 = (cx * cx + cy * cy) / (0.25f * (aspect * aspect + 1));
                    float k = 1.0f + g.barrel * r2;
                    qx = 0.5f + cx * k / aspect;
                    qy = 0.5f + cy * k;
                }
            }

            // NLS: output position across the picture -> uniformly-stretched position.
            if (p.nls.enabled) {
                float px = qx * ow;
                if (px >= p.dst.x0 && px <= p.dst.x1) {
                    float s = (px - p.dst.x0) / p.dst.w();
                    px = p.dst.x0 + nls.inverse(s) * p.dst.w();
                    qx = px / ow;
                }
            }
            m.uv[(size_t(j) * gw + i) * 2 + 0] = qx;
            m.uv[(size_t(j) * gw + i) * 2 + 1] = qy;
        }
    }
    return m;
}

} // namespace kestrel
