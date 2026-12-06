// SPDX-License-Identifier: GPL-3.0-or-later
// Applies the residual warp (NLS, keystone, fine grid, curved screen, lens),
// panel convergence and masks to the scaled, tone-mapped picture, writing the
// final output. Also draws the alignment patterns through the same warp.
#pragma once

#include "geometry/placement.hpp"
#include "geometry/warp_map.hpp"
#include "gpu/gpu_context.hpp"

namespace kestrel {

struct WarpParams {
    float red_px[2] = {0, 0};  // convergence shifts, output pixels
    float blue_px[2] = {0, 0};
    int pattern = 0;           // 0 off, 1 grid, 2 points, 3 convergence
    int focus = -1;            // highlighted point (see GeometrySettings::pattern_focus)
    int grid_cols = 0, grid_rows = 0;
    float white = 1.0f;        // pattern white in the output encoding
};

WarpParams warp_params_for(const GeometrySettings &g, bool hdr_output);

class WarpPass {
public:
    explicit WarpPass(GpuContext &ctx) : ctx_(ctx) {}
    ~WarpPass();
    void set_map(const WarpMap &m, const WarpParams &wp);
    // src: output-sized intermediate; dst: final target texture (storable).
    bool run(pl_tex src, pl_tex dst, const Placement &p);

private:
    GpuContext &ctx_;
    pl_tex map_ = nullptr;
    int gw_ = 0, gh_ = 0;
    WarpParams wp_;
};

} // namespace kestrel
