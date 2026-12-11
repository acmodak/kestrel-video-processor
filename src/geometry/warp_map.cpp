// SPDX-License-Identifier: GPL-3.0-or-later
#include "geometry/warp_map.hpp"

#include <algorithm>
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

static float catmull(float p0, float p1, float p2, float p3, float t)
{
    float t2 = t * t, t3 = t2 * t;
    return 0.5f * (2 * p1 + (p2 - p0) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t2 +
                   (3 * p1 - p0 - 3 * p2 + p3) * t3);
}

void grid_offset(const GeometrySettings &g, float x, float y, float *dx, float *dy)
{
    *dx = *dy = 0;
    const int C = g.grid_cols, R = g.grid_rows;
    if (C < 2 || R < 2 || g.grid.size() != size_t(C) * R * 2)
        return;
    float gx = std::clamp(x, 0.0f, 1.0f) * (C - 1), gy = std::clamp(y, 0.0f, 1.0f) * (R - 1);
    int ix = std::min(int(gx), C - 2), iy = std::min(int(gy), R - 2);
    float fx = gx - ix, fy = gy - iy;
    // Points beyond the edge are extended linearly, so the edge rows bend no
    // more than the user asked for.
    auto raw = [&](int i, int j, int c) { return g.grid[(size_t(j) * C + i) * 2 + c]; };
    auto ext_x = [&](int i, int j, int c) {
        if (i < 0) return 2 * raw(0, j, c) - raw(1, j, c);
        if (i >= C) return 2 * raw(C - 1, j, c) - raw(C - 2, j, c);
        return raw(i, j, c);
    };
    auto at = [&](int i, int j, int c) {
        if (j < 0) return 2 * ext_x(i, 0, c) - ext_x(i, 1, c);
        if (j >= R) return 2 * ext_x(i, R - 1, c) - ext_x(i, R - 2, c);
        return ext_x(i, j, c);
    };
    float out[2];
    for (int c = 0; c < 2; c++) {
        float rows[4];
        for (int k = 0; k < 4; k++) {
            int j = iy - 1 + k;
            rows[k] = catmull(at(ix - 1, j, c), at(ix, j, c), at(ix + 1, j, c), at(ix + 2, j, c), fx);
        }
        out[c] = catmull(rows[0], rows[1], rows[2], rows[3], fy);
    }
    *dx = out[0];
    *dy = out[1];
}

void curve_offset(const GeometrySettings &g, float x, float y, float *dx, float *dy)
{
    // A cylindrical screen is closer to the projector at the sides, so the
    // picture there comes out shorter (edge height) and, with the projector
    // above or below the centre, horizontal lines bend (smile). Both grow with
    // the square of the distance from the centre column.
    float u = 2 * x - 1, v = 2 * y - 1;
    *dx = 0;
    *dy = 0.5f * g.curve_edge_height * v * u * u + g.curve_smile * u * u;
}

void forward_displacement(const GeometrySettings &g, float x, float y, float *dx, float *dy)
{
    float kx, ky, gx, gy, cx, cy;
    keystone_offset(g, x, y, &kx, &ky);
    grid_offset(g, x, y, &gx, &gy);
    curve_offset(g, x, y, &cx, &cy);
    *dx = kx + gx + cx;
    *dy = ky + gy + cy;
}

WarpMap build_warp_map(const Placement &p, const GeometrySettings &g, int out_w, int out_h,
                       int gw, int gh)
{
    WarpMap m;
    m.grid_w = gw;
    m.grid_h = gh;
    m.uv.resize(size_t(gw) * gh * 2);
    m.identity = !p.needs_warp;

    NlsCurve nls_h(p.nls_h), nls_v(p.nls_v);
    const float ow = float(out_w), oh = float(out_h);
    const float aspect = ow / oh;
    const bool geo = g.enabled;
    const bool lens = geo && (g.barrel != 0.0f || g.barrel_k2 != 0.0f);
    const float lcy = 0.5f + g.lens_center_y;

    for (int j = 0; j < gh; j++) {
        for (int i = 0; i < gw; i++) {
            float ox = float(i) / (gw - 1), oy = float(j) / (gh - 1);
            float qx = ox, qy = oy;

            if (geo) {
                // The forward map is q -> q + D(q); invert it by fixed-point
                // iteration (converges while D changes more slowly than q, which
                // the setting ranges guarantee).
                for (int it = 0; it < 16; it++) {
                    float dx, dy;
                    forward_displacement(g, qx, qy, &dx, &dy);
                    qx = ox - dx;
                    qy = oy - dy;
                }
                // Lens distortion around (0.5, lcy), aspect-corrected radius
                // normalised so the frame corner of a centred lens is r = 1.
                if (lens) {
                    float cx = (qx - 0.5f) * aspect, cy = qy - lcy;
                    float r2 = (cx * cx + cy * cy) / (0.25f * (aspect * aspect + 1));
                    float k = 1.0f + g.barrel * r2 + g.barrel_k2 * r2 * r2;
                    qx = 0.5f + cx * k / aspect;
                    qy = lcy + cy * k;
                }
            }

            // NLS: output position across the picture -> uniformly-stretched
            // position, separately along each axis.
            if (p.nls_h.enabled) {
                float px = qx * ow;
                if (px >= p.dst.x0 && px <= p.dst.x1) {
                    float s = (px - p.dst.x0) / p.dst.w();
                    px = p.dst.x0 + nls_h.inverse(s) * p.dst.w();
                    qx = px / ow;
                }
            }
            if (p.nls_v.enabled) {
                float py = qy * oh;
                if (py >= p.dst.y0 && py <= p.dst.y1) {
                    float s = (py - p.dst.y0) / p.dst.h();
                    py = p.dst.y0 + nls_v.inverse(s) * p.dst.h();
                    qy = py / oh;
                }
            }
            m.uv[(size_t(j) * gw + i) * 2 + 0] = qx;
            m.uv[(size_t(j) * gw + i) * 2 + 1] = qy;
        }
    }
    return m;
}

} // namespace kestrel
