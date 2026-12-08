// SPDX-License-Identifier: GPL-3.0-or-later
// Dynamic tone-mapping decisions with look-ahead.
//
// Frames are pushed as they arrive and come out `lookahead` frames later, each
// with the peak the tone curve should be fitted to. Because the tracker has
// already seen the frames that follow, it can:
//   * reset on a scene cut exactly on the cut's first frame,
//   * start making room for a highlight before it appears (within the scene),
//   * never let the future of the *next* scene leak into the current one.
//
// Shot memory: brightness belongs to a scene, not to a shot. When a cut lands
// on a shot seen shortly before (the other side of a conversation, say), the
// shots since then are taken as one scene, and the curve is fitted to the
// brightest of them on every one of those shots. Without it the curve would
// change at every cut back and forth and the same face would get brighter and
// darker with the camera angle.
#pragma once

#include "analysis/frame_stats.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <optional>

namespace kestrel {

struct PeakTrackerParams {
    float percentile = 99.99f;
    float min_peak_nits = 100.0f;
    float max_peak_nits = 4000.0f;
    float smoothing_frames = 60.0f; // release time constant of the peak (frames)
    float scene_low = 1.0f;    // % PQ
    float scene_high = 3.0f;   // % PQ
    // Scene changes are judged against the average light of about this many
    // recent frames (its own time constant: a slow release must not make a
    // slow drift of light look like a cut).
    float scene_window_frames = 12.0f;
    int lookahead = 8;
    float brightness_stops = 0.0f;
    // Shot memory: how far back (in frames) a returning shot is recognised; 0 = off.
    int memory_frames = 0;
    float match_distance = 0.04f; // fingerprint distance (PQ) still counted as the same shot
    int fingerprint_frames = 12;  // a shot's fingerprint: mean over its first frames
};

struct ToneDecision {
    uint64_t index = 0;
    float frame_peak_nits = 0;   // this frame alone
    float target_peak_nits = 0;  // what the curve should treat as the content peak
    float avg_pq = 0;            // smoothed scene average
    bool scene_cut = false;      // first frame of a new scene
    float scene_change = 0;      // 0..1 strength of the change detected at this frame
    bool shot_return = false;    // this cut returns to a shot seen shortly before
    float scene_floor_nits = 0;  // peak held for the scene the shot belongs to (0 = none)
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
    struct Fingerprint {
        std::array<float, kZones> zones{};
        float tint_rb = 0, tint_g = 0, lit = 0;
    };
    struct Pending {
        uint64_t index;
        float peak_pq;
        float avg_pq;
        float change;   // 0..1 scene-change strength vs. the previous frame
        bool cut;
        Fingerprint fp;
    };
    static constexpr int kLevelBins = 256;
    struct Shot {
        uint64_t first = 0, last = 0;
        Fingerprint fp;  // mean over the first fingerprint_frames frames
        int fp_frames = 0;
        std::array<uint16_t, kLevelBins> peaks{}; // frame peaks, PQ histogram
        int frames = 0;
        float level = 0; // the shot's peak (PQ): 90th percentile of its frame peaks
    };
    ToneDecision emit();
    void shot_frame(const Pending &f);
    void shot_cut(const Pending &f);
    static float distance(const Fingerprint &a, const Fingerprint &b);

    PeakTrackerParams p_;
    std::deque<Pending> q_;
    // Push-side follower, used only to detect scene changes.
    bool det_init_ = false;
    float det_avg_ = 0;
    // Emit-side state (what was actually shown).
    bool init_ = false;
    float s_peak_ = 0, s_avg_ = 0;
    // Shot memory (emit side).
    std::deque<Shot> shots_; // finished shots, oldest first
    Shot shot_;
    bool in_shot_ = false;
    float floor_pq_ = 0;     // the scene's peak while in a recognised scene
    bool returned_ = false;  // set on the cut frame that returned to a known shot
};

} // namespace kestrel
