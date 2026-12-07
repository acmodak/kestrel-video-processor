// SPDX-License-Identifier: GPL-3.0-or-later
// Applies the residual warp (NLS, keystone, fine grid, curved screen, lens),
// panel convergence and masks to the scaled, tone-mapped picture, writing the
// final output. Also draws the alignment patterns through the same warp.
#pragma once

#include "geometry/placement.hpp"
#include "geometry/warp_map.hpp"
#include "gpu/gpu_context.hpp"
#include "subs/subtitles.hpp"

#include <vector>

namespace kestrel {

struct WarpParams {
    float red_px[2] = {0, 0};  // convergence shifts, output pixels
    float blue_px[2] = {0, 0};
    int pattern = 0;           // 0 off, 1 grid, 2 points, 3 convergence
    int focus = -1;            // highlighted point (see GeometrySettings::pattern_focus)
    int grid_cols = 0, grid_rows = 0;
    float white = 1.0f;        // pattern white in the output encoding
    // Zone convergence: cols x rows points of {red dx, red dy, blue dx, blue dy}
    // (output pixels) over the screen, added to red_px / blue_px.
    int conv_cols = 0, conv_rows = 0;
    std::vector<float> conv;
};

WarpParams warp_params_for(const GeometrySettings &g, bool hdr_output);

// How subtitle code values (sRGB-like, BT.709) are turned into the output's.
struct SubColor {
    bool pq = false;          // output is PQ (HDR10)
    float gamma = 2.4f;       // SDR output transfer
    float scale = 0.8f;       // subtitle white in output-linear units (PQ: nits / 10000; SDR: nits / peak)
    float osd_scale = 1.0f;   // the same for the on-screen menu
    float mat[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}; // BT.709 -> output primaries (row-major)
};

class WarpPass {
public:
    explicit WarpPass(GpuContext &ctx) : ctx_(ctx) {}
    ~WarpPass();
    void set_map(const WarpMap &m, const WarpParams &wp);
    bool has_map() const { return map_ != nullptr; }
    // Subtitle image in output pixels (empty: none). Uploaded once per change.
    void set_subtitles(const SubImage &img);
    bool has_subtitles() const { return sub_on_; }
    // On-screen menu, in final output pixels (drawn after the warp and masks).
    void set_osd(const SubImage &img);
    bool has_osd() const { return osd_on_; }
    void set_sub_color(const SubColor &c) { subc_ = c; }
    // src: output-sized intermediate; dst: final target texture (storable).
    bool run(pl_tex src, pl_tex dst, const Placement &p);

private:
    GpuContext &ctx_;
    pl_tex map_ = nullptr;
    int gw_ = 0, gh_ = 0;
    pl_tex conv_ = nullptr;        // zone convergence points (RGBA float)
    std::vector<float> conv_up_;   // what conv_ holds
    bool conv_any_ = false;
    WarpParams wp_;
    pl_tex sub_ = nullptr;
    bool sub_on_ = false;
    float sub_rect_[4] = {0, 0, 0, 0};
    pl_tex osd_ = nullptr;
    bool osd_on_ = false;
    float osd_rect_[4] = {0, 0, 0, 0};
    bool upload_overlay(pl_tex *t, const SubImage &img, float rect[4]);
    SubColor subc_;
};

} // namespace kestrel
