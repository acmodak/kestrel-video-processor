// SPDX-License-Identifier: GPL-3.0-or-later
// Which source frames, and at what point between them, each output refresh shows.
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace kestrel {

struct CadenceStep {
    int64_t a = -1;     // index of the earlier source frame
    int64_t b = -1;     // index of the later source frame (== a when showing a as-is)
    float t = 0;        // 0 = a, 1 = b
    bool synthesize() const { return b != a && t > 0; }
};

enum class InterpMode { Repeat, Blend, Flow };

struct CadenceParams {
    InterpMode mode = InterpMode::Repeat;
    float strength = 1.0f; // < 1 pulls t toward the nearer real frame
};

// Given a presentation time on the source timeline and the source frame times
// (ascending), choose what to show.
CadenceStep plan_step(double time, const std::vector<double> &frame_times,
                      const std::vector<int64_t> &frame_indices, const CadenceParams &p);

// Common frame rates, recognised from an approximate value (23.976 etc.).
double snap_frame_rate(double fps);

// Choose the display refresh: an integer multiple of the source rate, as close
// as possible to `target_hz` (or to 60 when 0), from the modes the display offers.
double choose_refresh(double source_fps, double target_hz, const std::vector<double> &available);

// The ideal sequence of steps for a constant source rate and refresh, for tests
// and for the status page ("24 -> 120: 5 steps per frame").
std::vector<CadenceStep> ideal_cadence(double source_fps, double refresh_hz, int steps,
                                       const CadenceParams &p);

} // namespace kestrel
