// SPDX-License-Identifier: GPL-3.0-or-later
// Black bar / aspect ratio detection, with subtitles in the bars recognised.
#pragma once

#include "analysis/frame_stats.hpp"

namespace kestrel {

// Active picture area as fractions of the frame (0..1), plus where subtitles sit.
struct ActiveArea {
    float top = 0, bottom = 0, left = 0, right = 0; // bar sizes
    bool has_subtitles = false;
    float sub_top = 0, sub_bottom = 0;               // subtitle band, from the frame's top
    float aspect(float frame_aspect) const;          // aspect ratio of the active picture

    bool operator==(const ActiveArea &o) const;
};

struct BarDetectorParams {
    float threshold_pq = 0.04f;   // a bar row's max must stay below this...
    float sparse_bright = 0.12f;  // ...unless it is sparse text (subtitle) on black
    float mean_threshold = 0.03f; // picture rows have a higher mean than subtitle rows
    int hold_frames = 6;          // a smaller picture must persist this long
    float tolerance = 0.01f;      // changes smaller than this are ignored
    float min_lit = 0.02f;        // ignore near-black frames (fades)
    // Ignore dark frames too: when nothing in the frame reaches this level (PQ;
    // ~8 nits) the picture's edges cannot be told from the bars, so a night
    // scene would otherwise read as a narrower picture. 0: off.
    float min_peak_pq = 0.2824f;
};

class BarDetector {
public:
    explicit BarDetector(const BarDetectorParams &p = {}) : p_(p) {}
    void set_params(const BarDetectorParams &p) { p_ = p; }

    // Raw detection on one frame, no hysteresis.
    ActiveArea detect(const FrameStats &st) const;
    // Detection with hysteresis: a larger picture is adopted at once (nothing gets
    // cut off), a smaller one only after it persisted for hold_frames.
    const ActiveArea &update(const FrameStats &st);
    const ActiveArea &current() const { return cur_; }
    void reset();

private:
    BarDetectorParams p_;
    ActiveArea cur_;
    ActiveArea cand_;
    int cand_count_ = 0;
    bool init_ = false;
};

} // namespace kestrel
