// SPDX-License-Identifier: GPL-3.0-or-later
// Applies the residual warp (NLS, keystone, barrel) and masks to the scaled,
// tone-mapped picture, writing the final output.
#pragma once

#include "geometry/placement.hpp"
#include "geometry/warp_map.hpp"
#include "gpu/gpu_context.hpp"

namespace kestrel {

class WarpPass {
public:
    explicit WarpPass(GpuContext &ctx) : ctx_(ctx) {}
    ~WarpPass();
    void set_map(const WarpMap &m);
    // src: output-sized intermediate; dst: final target texture (storable).
    bool run(pl_tex src, pl_tex dst, const Placement &p);

private:
    GpuContext &ctx_;
    pl_tex map_ = nullptr;
    int gw_ = 0, gh_ = 0;
};

} // namespace kestrel
