// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/aspect_lock.hpp"

#include <algorithm>
#include <cmath>

namespace kestrel {

ActiveArea area_for_ratio(float ratio, float frame_aspect)
{
    ActiveArea a;
    if (ratio <= 0 || frame_aspect <= 0)
        return a;
    if (ratio >= frame_aspect || frame_aspect > 16.0f / 9.0f + 0.02f)
        a.top = a.bottom = (1.0f - frame_aspect / ratio) / 2; // negative: black above and below
    else
        a.left = a.right = (1.0f - ratio / frame_aspect) / 2;
    return a;
}

void AspectLock::reset()
{
    *this = AspectLock{};
}

static ActiveArea with_subtitles(ActiveArea a, const ActiveArea &from)
{
    a.has_subtitles = from.has_subtitles;
    a.sub_top = from.sub_top;
    a.sub_bottom = from.sub_bottom;
    return a;
}

ActiveArea AspectLock::update(const std::string &mode, float ratio, const ActiveArea &detected, float frame_aspect,
                              double pts)
{
    if (mode != "widen") {
        reset(); // chosen again later, widen starts afresh
        return mode == "ratio" ? with_subtitles(area_for_ratio(ratio, frame_aspect), detected) : detected;
    }
    const float aspect = detected.aspect(frame_aspect);
    const bool plain = detected.left + detected.right < 0.02f || detected.top + detected.bottom < 0.02f;
    if (!plain || aspect > kWidest || aspect <= widest_aspect_ * 1.01f) {
        candidate_aspect_ = 0;
    } else {
        const double step = pts - last_pts_;
        // A seek is not time spent on this shape.
        if (candidate_aspect_ <= 0 || std::fabs(aspect / candidate_aspect_ - 1) > 0.01f || step < 0 || step > 1.0) {
            candidate_ = detected;
            candidate_aspect_ = aspect;
            since_ = pts;
        } else if (pts - since_ >= kSettle) {
            widest_ = candidate_;
            widest_aspect_ = candidate_aspect_;
            candidate_aspect_ = 0;
        }
    }
    last_pts_ = pts;
    return widest_aspect_ > 0 ? with_subtitles(widest_, detected) : detected;
}

} // namespace kestrel
