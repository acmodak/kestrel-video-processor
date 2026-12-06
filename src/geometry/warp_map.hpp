// SPDX-License-Identifier: GPL-3.0-or-later
// The residual warp: for each output position, where to read the already-scaled
// intermediate picture. Combines NLS, 8-point keystone, the fine warp grid,
// curved-screen and lens correction.
// Built on a coarse grid; the shader interpolates between grid points.
#pragma once

#include "geometry/placement.hpp"

#include <vector>

namespace kestrel {

struct WarpMap {
    int grid_w = 0, grid_h = 0;
    // Interleaved (u, v) in normalised intermediate coordinates. Values outside
    // [0,1] mean "no picture here" (drawn black).
    std::vector<float> uv;
    bool identity = true;
};

// 8-point keystone offset at normalised output position (x, y) in [0,1].
void keystone_offset(const GeometrySettings &g, float x, float y, float *dx, float *dy);

// Fine-grid offset at (x, y): Catmull-Rom interpolation of the grid points, so
// the surface passes exactly through every point and has no kinks.
void grid_offset(const GeometrySettings &g, float x, float y, float *dx, float *dy);

// Curved-screen offset at (x, y).
void curve_offset(const GeometrySettings &g, float x, float y, float *dx, float *dy);

// Where picture position (x, y) is drawn: (x, y) + keystone + grid + curve.
// Every correction is expressed this way ("this point of the picture moves
// here"), which is what the user sees when moving a control point.
void forward_displacement(const GeometrySettings &g, float x, float y, float *dx, float *dy);

WarpMap build_warp_map(const Placement &p, const GeometrySettings &g, int out_w, int out_h,
                       int grid_w = 257, int grid_h = 145);

} // namespace kestrel
