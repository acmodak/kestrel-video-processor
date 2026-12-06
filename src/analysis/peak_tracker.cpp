// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/peak_tracker.hpp"

#include "core/color.hpp"

#include <algorithm>
#include <cmath>

namespace kestrel {

static float smoothstep(float e0, float e1, float x)
{
    if (e1 <= e0)
        return x >= e1 ? 1.0f : 0.0f;
    float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void PeakTracker::reset()
{
    q_.clear();
    det_init_ = init_ = false;
    det_avg_ = s_peak_ = s_avg_ = 0;
}

std::optional<ToneDecision> PeakTracker::push(const FrameStats &st)
{
    Pending f;
    f.index = st.index;
    f.peak_pq = st.percentile_pq(p_.percentile);
    f.avg_pq = st.avg_pq;
    f.change = 0;
    f.cut = false;

    // Scene change detection against a fast follower of the average.
    const float a = 1.0f - std::exp(-1.0f / std::max(p_.smoothing_frames, 1.0f));
    if (!det_init_) {
        det_avg_ = f.avg_pq;
        det_init_ = true;
        f.change = 1.0f;
        f.cut = true;
    } else {
        // Weight by how much of the picture is lit, so a fade to black is not a "cut".
        float diff = std::fabs(f.avg_pq - det_avg_) * 100.0f * std::sqrt(std::max(st.lit_fraction, 0.0f));
        f.change = smoothstep(p_.scene_low, p_.scene_high, diff);
        f.cut = f.change >= 0.999f;
        det_avg_ += a * (f.avg_pq - det_avg_);
        det_avg_ += f.change * (f.avg_pq - det_avg_);
    }
    q_.push_back(f);

    if (q_.size() > size_t(std::max(p_.lookahead, 0)))
        return emit();
    return std::nullopt;
}

std::optional<ToneDecision> PeakTracker::flush()
{
    if (q_.empty())
        return std::nullopt;
    return emit();
}

ToneDecision PeakTracker::emit()
{
    Pending cur = q_.front();
    q_.pop_front();

    const float a = 1.0f - std::exp(-1.0f / std::max(p_.smoothing_frames, 1.0f));
    if (!init_) {
        s_peak_ = cur.peak_pq;
        s_avg_ = cur.avg_pq;
        init_ = true;
    } else {
        // Instant attack (the look-ahead ramp below has already prepared for it),
        // smooth release: highlights are never clipped waiting for the follower.
        if (cur.peak_pq > s_peak_)
            s_peak_ = cur.peak_pq;
        else
            s_peak_ += a * (cur.peak_pq - s_peak_);
        s_avg_ += a * (cur.avg_pq - s_avg_);
        // Scene change: blend toward this frame, fully on a hard cut.
        s_peak_ += cur.change * (cur.peak_pq - s_peak_);
        s_avg_ += cur.change * (cur.avg_pq - s_avg_);
    }

    // Look ahead within the current scene: if a brighter frame is coming, start
    // ramping toward it now so its arrival does not need a sudden curve change.
    float target = s_peak_;
    const int L = int(q_.size());
    for (int j = 0; j < L; j++) {
        const Pending &f = q_[j];
        if (f.cut)
            break; // the next scene does not influence this one
        if (f.peak_pq > s_peak_) {
            float w = 1.0f - float(j + 1) / float(L + 1);
            target = std::max(target, s_peak_ + (f.peak_pq - s_peak_) * w);
        }
    }

    ToneDecision d;
    d.index = cur.index;
    d.frame_peak_nits = nits_from_pq(cur.peak_pq);
    float nits = nits_from_pq(target) / std::exp2(p_.brightness_stops);
    d.target_peak_nits = std::clamp(nits, p_.min_peak_nits, p_.max_peak_nits);
    d.avg_pq = s_avg_;
    d.scene_cut = cur.cut;
    d.scene_change = cur.change;
    return d;
}

} // namespace kestrel
