// SPDX-License-Identifier: GPL-3.0-or-later
// Maps "now" (or a display refresh) to the source time that should be shown.
//
//   Virtual: offline outputs, time advances one refresh per output frame
//   Audio:   file playback, the audio device's clock is the master
//   Wall:    file playback without audio
//   Live:    capture; follows the incoming signal's clock (software genlock)
//
// Live mode keeps a filtered estimate of (arrival time - source pts). Because
// the estimate follows the source's crystal, a clock difference between the
// source and the display shows up as a slow, continuous change of the source
// time shown at each refresh. With interpolation that is absorbed invisibly
// (t shifts by a tiny amount); without it, the engine slips one refresh,
// preferably at a scene cut.
#pragma once

#include <cstdint>

namespace kestrel {

enum class ClockMode { Virtual, Audio, Wall, Live };

struct ClockStatus {
    ClockMode mode = ClockMode::Wall;
    double drift_ppm = 0;     // live: source clock vs local clock
    double latency = 0;       // live: target delay behind the newest frame (s)
    int64_t observations = 0;
};

class ClockSync {
public:
    void reset(ClockMode m, double first_pts, double now, double out_hz, double latency = 0.0);
    ClockMode mode() const { return st_.mode; }

    // Live: a frame with source time `pts` arrived at local time `now`.
    void observe_arrival(double pts, double now);
    // Source time to show for the output frame at local time `now`
    // (`audio_clock` is the audio device clock, < 0 when not running yet).
    double source_time(double now, double audio_clock = -1.0);
    // Hold the clock (wall / virtual modes; audio mode follows the paused device).
    void pause(double now);
    void resume(double now);
    bool paused() const { return paused_; }
    // Virtual mode: advance by one output frame.
    void advance_frame() { vframes_++; }

    ClockStatus status() const { return st_; }

private:
    ClockStatus st_;
    double first_pts_ = 0, start_ = 0, out_hz_ = 60;
    int64_t vframes_ = 0;
    bool paused_ = false;
    double paused_at_ = 0, paused_time_ = 0;
    // live estimator
    bool have_offset_ = false;
    double offset_ = 0;        // filtered (arrival - pts)
    double first_arrival_ = 0, first_arrival_pts_ = 0;
};

} // namespace kestrel
