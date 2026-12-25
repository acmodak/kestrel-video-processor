// SPDX-License-Identifier: GPL-3.0-or-later
// Aspect lock: which part of the frame is shown, from the shape the bar
// detector found and what the user chose (aspect.lock).
#pragma once

#include "analysis/bars.hpp"

#include <string>

namespace kestrel {

// The area with this aspect ratio, centred in the frame. A ratio wider than
// the frame cuts the top and bottom; a narrower one the sides. In a file
// stored wider than 16:9 (a cropped rip) a narrower ratio means black above and
// below instead, as on the disc: top and bottom are then negative.
ActiveArea area_for_ratio(float ratio, float frame_aspect);

class AspectLock {
public:
    // The area to show for a frame. mode: auto | ratio | widen (others: auto).
    // pts: the frame's time in seconds.
    ActiveArea update(const std::string &mode, float ratio, const ActiveArea &detected, float frame_aspect,
                      double pts);
    void reset(); // a new film

    // Widen: a shape has to last this long before it is kept, and only shapes
    // up to kWidest that span the full width count: a logo or titles on black,
    // or a dark scene, must not leave the film zoomed in.
    static constexpr double kSettle = 2.0;
    static constexpr float kWidest = 2.80f; // 2.76 (Ultra Panavision) and a margin

private:
    ActiveArea widest_, candidate_;
    float widest_aspect_ = 0, candidate_aspect_ = 0;
    double since_ = 0, last_pts_ = 0;
};

} // namespace kestrel
