// SPDX-License-Identifier: GPL-3.0-or-later
// Dynamic tone-mapping decisions with look-ahead.
//
// Frames are pushed as they arrive and come out `lookahead` frames later, each
// with the peak the tone curve should be fitted to. Because the tracker has
// already seen the frames that follow, it can:
//   * reset on a scene cut exactly on the cut's first frame,
//   * start making room for a highlight before it appears (within the scene),
//   * never let the future of the *next* scene leak into the current one.
#pragma once

#include "analysis/frame_stats.hpp"

#include <deque>
#include <optional>

namespace kestrel {

struct PeakTrackerParams {
    float percentile = 99.99f;
    float min_peak_nits = 100.0f;
    float max_peak_nits = 10000.0f;
    float smoothing_frames = 20.0f;
    float scene_low = 1.0f;    // % PQ
    float scene_high = 3.0f;   // % PQ
    int lookahead = 4;
    float brightness_stops = 0.0f;
};

struct ToneDecision {
    uint64_t index = 0;
    float frame_peak_nits = 0;   // this frame alone
    float target_peak_nits = 0;  // what the curve should treat as the content peak
    float avg_pq = 0;            // smoothed scene average
    bool scene_cut = false;      // first frame of a new scene
    float scene_change = 0;      // 0..1 strength of the change detected at this frame
};

class PeakTracker {
public:
    explicit PeakTracker(const PeakTrackerParams &p = {}) : p_(p) {}
    void set_params(const PeakTrackerParams &p) { p_ = p; }
    const PeakTrackerParams &params() const { return p_; }

    // Push one frame. Returns the decision for the frame now leaving the look-ahead window.
    std::optional<ToneDecision> push(const FrameStats &st);
    // Emit the remaining frames (end of stream).
    std::optional<ToneDecision> flush();
    void reset();
    size_t pending() const { return q_.size(); }

private:
    struct Pending {
        uint64_t index;
        float peak_pq;
        float avg_pq;
        float change;   // 0..1 scene-change strength vs. the previous frame
        bool cut;
    };
    ToneDecision emit();

    PeakTrackerParams p_;
    std::deque<Pending> q_;
    // Push-side follower, used only to detect scene changes.
    bool det_init_ = false;
    float det_avg_ = 0;
    // Emit-side state (what was actually shown).
    bool init_ = false;
    float s_peak_ = 0, s_avg_ = 0;
};

} // namespace kestrel
