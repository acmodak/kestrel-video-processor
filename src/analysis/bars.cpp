// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/bars.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace kestrel {

float ActiveArea::aspect(float frame_aspect) const
{
    float w = std::max(1.0f - left - right, 1e-3f);
    float h = std::max(1.0f - top - bottom, 1e-3f);
    return frame_aspect * w / h;
}

bool ActiveArea::operator==(const ActiveArea &o) const
{
    return top == o.top && bottom == o.bottom && left == o.left && right == o.right &&
           has_subtitles == o.has_subtitles;
}

ActiveArea BarDetector::detect(const FrameStats &st) const
{
    ActiveArea a;
    const int h = int(st.row_max.size()), w = int(st.col_max.size());
    if (h == 0 || w == 0)
        return a;

    // A row belongs to a bar if it is dark, or if it holds only sparse bright
    // pixels on black (subtitle text) with a low mean.
    auto is_black = [&](int y) { return st.row_max[y] < p_.threshold_pq; };
    auto is_text = [&](int y) {
        return st.row_mean[y] < p_.mean_threshold && st.row_bright[y] > 0 &&
               st.row_bright[y] < p_.sparse_bright;
    };

    int top = 0;
    while (top < h / 2 && (is_black(top) || is_text(top)))
        top++;
    int bot = 0;
    while (bot < h / 2 && (is_black(h - 1 - bot) || is_text(h - 1 - bot)))
        bot++;
    // Letterbox bars are about the same height. When one dark part is clearly
    // taller, the rest of it belongs to the picture (a caption on black, a scene
    // with a black floor): cropping it would move the picture up or down.
    const int edge = std::max(2, h / 50);
    if (std::abs(top - bot) > edge)
        top = bot = std::min(top, bot);

    // Subtitle band: text rows within the bars.
    int s0 = -1, s1 = -1;
    for (int y = 0; y < top; y++)
        if (is_text(y)) { if (s0 < 0) s0 = y; s1 = y + 1; }
    for (int y = h - bot; y < h; y++)
        if (is_text(y)) { if (s0 < 0) s0 = y; s1 = y + 1; }

    // Columns: plain dark test (pillarbox bars rarely carry text).
    int left = 0;
    while (left < w / 2 && st.col_max[left] < p_.threshold_pq)
        left++;
    int right = 0;
    while (right < w / 2 && st.col_max[w - 1 - right] < p_.threshold_pq)
        right++;
    // Side bars come in pairs of one width, and not together with bars above
    // and below. Anything else is a shot against black: cropping its dark sides
    // would make the picture jump and read too narrow. (A picture with bars all
    // round is then taken as letterboxed only: nothing is lost.)
    if ((top >= edge && bot >= edge) || std::abs(left - right) > 2)
        left = right = 0;

    a.top = float(top) / h;
    a.bottom = float(bot) / h;
    a.left = float(left) / w;
    a.right = float(right) / w;
    if (s0 >= 0) {
        a.has_subtitles = true;
        a.sub_top = float(s0) / h;
        a.sub_bottom = float(s1) / h;
    }
    // Make top/bottom symmetric when they are close: letterboxing is centred, and
    // small asymmetries are usually one bar's edge being darker in this frame.
    if (std::fabs(a.top - a.bottom) < 2.0f / h) {
        float m = std::min(a.top, a.bottom);
        a.top = a.bottom = m;
    }
    return a;
}

void BarDetector::reset()
{
    cur_ = cand_ = {};
    cand_count_ = 0;
    init_ = false;
}

static bool larger_picture(const ActiveArea &n, const ActiveArea &c, float tol)
{
    return n.top < c.top - tol || n.bottom < c.bottom - tol || n.left < c.left - tol ||
           n.right < c.right - tol;
}

static bool same_shape(const ActiveArea &n, const ActiveArea &c, float tol)
{
    return std::fabs(n.top - c.top) <= tol && std::fabs(n.bottom - c.bottom) <= tol &&
           std::fabs(n.left - c.left) <= tol && std::fabs(n.right - c.right) <= tol;
}

const ActiveArea &BarDetector::update(const FrameStats &st)
{
    if ((st.lit_fraction < p_.min_lit || st.max_pq < p_.min_peak_pq) && init_)
        return cur_; // fade, black or very dark frame: keep the shape

    ActiveArea n = detect(st);
    if (!init_) {
        cur_ = n;
        init_ = true;
        return cur_;
    }
    // Subtitle state follows the frame directly.
    cur_.has_subtitles = n.has_subtitles;
    cur_.sub_top = n.sub_top;
    cur_.sub_bottom = n.sub_bottom;

    if (same_shape(n, cur_, p_.tolerance)) {
        cand_count_ = 0;
        return cur_;
    }
    if (larger_picture(n, cur_, p_.tolerance)) {
        // Never crop away picture: adopt the larger area now (e.g. an IMAX scene).
        ActiveArea merged = cur_;
        merged.top = std::min(cur_.top, n.top);
        merged.bottom = std::min(cur_.bottom, n.bottom);
        merged.left = std::min(cur_.left, n.left);
        merged.right = std::min(cur_.right, n.right);
        cur_ = merged;
        cand_count_ = 0;
        return cur_;
    }
    // Smaller picture: wait until it persisted.
    if (cand_count_ > 0 && same_shape(n, cand_, p_.tolerance)) {
        if (++cand_count_ >= p_.hold_frames) {
            cur_.top = cand_.top;
            cur_.bottom = cand_.bottom;
            cur_.left = cand_.left;
            cur_.right = cand_.right;
            cand_count_ = 0;
        }
    } else {
        cand_ = n;
        cand_count_ = 1;
    }
    return cur_;
}

} // namespace kestrel
