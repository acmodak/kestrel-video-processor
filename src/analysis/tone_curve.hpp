// SPDX-License-Identifier: GPL-3.0-or-later
// Kestrel's own tone curve and scene brightness target (no GPU needed).
//
// Two decisions, kept apart:
//   1. How bright a scene renders: the scene target. A bright scene is shown
//      as if the display were brighter than it is (target > display peak), so
//      everything in it is scaled down by display / target and its highlights
//      get room. Dark scenes keep target = display peak (no scaling).
//   2. How highlights roll off above a knee: the curve. Below the knee the
//      (scaled) picture is untouched; above it, the rest of the content range
//      is compressed into what is left of the display, evenly in PQ so detail
//      inside bright areas (fire, lightning) keeps its gradation.
#pragma once

#include "analysis/frame_stats.hpp"

namespace kestrel {

struct SceneTargetParams {
    float display_peak_nits = 100.0f;
    // 0 = off (target is always the display peak). 50 is the reference
    // strength: target = display + 2 x frame average (at a 100-nit display).
    float strength = 50.0f;
    // A flat bright area (a sky filling half the frame) should not darken the
    // whole picture. Histogram bins above 100 nits count at most this many
    // times the average bin height when averaging. 0 = off.
    float bright_area_limit = 1.5f;
};

struct SceneTargetMeasure {
    float target_nits = 0;   // display peak .. (unbounded above; the tracker clamps)
    float average_nits = 0;  // frame average used (bright areas limited)
    float highlight_nits = 0; // mean of the pixels above 100 nits (0: none)
};

// The brightness target one frame asks for, from its histogram. Units: nits.
SceneTargetMeasure measure_scene_target(const FrameStats &st, const SceneTargetParams &p);

struct CurveParams {
    float display_peak_nits = 100.0f;
    float gain = 1.0f;      // display / scene target, (0, 1]; 1 = no scaling
    float knee = 0.5f;      // compression starts at this share of the display peak (0.05 .. 0.95)
    float steepness = 0.25f; // 0 = shallow (gradation kept up to the peak), 1 = steep (more mid-highlight, top pressed)
};

// The curve on PQ values (0..1, absolute: 1 = 10000 nits). `content_peak_nits`
// is the brightest level the curve must still fit (the tracker's target peak).
// Monotonic, continuous with slope 1 (in PQ) at the knee, reaches the display
// peak exactly at the content peak.
float tone_curve_pq(float in_pq, float content_peak_nits, const CurveParams &p);

} // namespace kestrel
