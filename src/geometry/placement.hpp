// SPDX-License-Identifier: GPL-3.0-or-later
// Where the picture goes on the screen: aspect modes, zoom, NLS (horizontal,
// vertical or both), CIW shift,
// masking and subtitle fitting.
//
// The work is split in two so scaling quality is never lost:
//   1. A linear part (source crop -> destination rectangle) done by libplacebo's
//      high-quality scalers, together with tone mapping.
//   2. A residual non-linear part (NLS, keystone, barrel) done by a warp pass on
//      the already-scaled picture. It is skipped when it would be the identity.
#pragma once

#include "analysis/bars.hpp"
#include "core/settings.hpp"

#include <vector>

namespace kestrel {

struct RectF {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float w() const { return x1 - x0; }
    float h() const { return y1 - y0; }
    bool empty() const { return w() <= 0 || h() <= 0; }
};

// One axis of the non-linear stretch. `expansion` is how much the picture is
// stretched along this axis relative to its true shape: > 1 for the axis that
// is widened to fill the screen, < 1 for the axis that is squeezed (NLS on both
// axes: e.g. 16:9 on a scope screen = wider sides plus shorter top and bottom).
struct NlsParams {
    bool enabled = false;
    float expansion = 1.0f; // stretch along this axis that the NLS distributes
    float center = 0.6f;    // protected centre (fraction of the picture)
    float strength = 0.5f;  // 0: uniform stretch, 1: centre undistorted
};

struct Placement {
    RectF src;               // crop of the source frame, in source pixels
    RectF dst;               // where src lands, in output pixels (inside the output)
    RectF screen;            // the screen's area in output pixels (the whole output with projector_zoom)
    RectF visible;           // where subtitles and the menu are sure to be seen: the screen, or the
                             // picture when the projector zooms (its black bars can miss the screen)
    NlsParams nls_h;         // applied horizontally across dst
    NlsParams nls_v;         // applied vertically across dst
    float nls_crop = 0;      // share of the content cut off before stretching
    RectF masks[4];          // black areas in output pixels (top, bottom, left, right)
    int num_masks = 0;
    bool needs_warp = false; // NLS or geometry correction active
    float content_aspect = 0;
};

struct PlacementInput {
    int src_w = 3840, src_h = 2160;
    float src_par = 1.0f;     // source pixel aspect ratio
    int out_w = 3840, out_h = 2160;
    ActiveArea active;        // detected (or full frame)
};

Placement compute_placement(const PlacementInput &in, const AspectSettings &a,
                            const GeometrySettings &g);

// NLS mapping on [0,1] along one axis (monotonic, symmetric about 0.5).
// expansion > 1: the centre is less stretched than average and the edges more;
// expansion < 1: the centre is taller (or wider) than average and the edges are
// squeezed. Edge slopes are kept above a floor so the map stays monotonic.
class NlsCurve {
public:
    explicit NlsCurve(const NlsParams &p, int table = 1024);
    float forward(float s) const;  // source -> output
    float inverse(float o) const;  // output -> source
    float slope_center() const { return kc_; }
    float slope_edge() const { return ke_; }

private:
    std::vector<float> fwd_; // fwd_[i] = g(i / (n-1))
    float kc_ = 1, ke_ = 1;
};

// Where the comparison line falls, in output pixels: x of the split and the
// line's half width. Split-screen comparison.
struct CompareLine {
    float x = 0, half_width = 0;
};
CompareLine compare_line(const Placement &p, float split, int out_w);

// Whole-picture comparison: all of `p`'s picture, shrunk to fit the left or
// right half of the screen, its shape kept. `gap`: pixels kept free on this
// side of the middle, for the line.
Placement compare_half(const Placement &p, bool right, float gap);

} // namespace kestrel
