// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/clock_sync.hpp"

#include <cmath>

namespace kestrel {

void ClockSync::reset(ClockMode m, double first_pts, double now, double out_hz, double latency)
{
    st_ = {};
    st_.mode = m;
    st_.latency = latency;
    first_pts_ = first_pts;
    start_ = now;
    out_hz_ = out_hz > 0 ? out_hz : 60;
    vframes_ = 0;
    have_offset_ = false;
    paused_ = false;
}

void ClockSync::observe_arrival(double pts, double now)
{
    double off = now - pts;
    st_.observations++;
    if (!have_offset_) {
        offset_ = off;
        first_arrival_ = now;
        first_arrival_pts_ = pts;
        have_offset_ = true;
        return;
    }
    // Arrival jitter (USB/PCIe, driver) is filtered out; a genuine clock
    // difference is a slow ramp that the filter follows.
    const double a = 0.02;
    // Ignore outliers (a late frame) beyond 20 ms.
    if (std::fabs(off - offset_) < 0.02)
        offset_ += a * (off - offset_);
    else if (off < offset_)
        offset_ = off; // an early frame means our estimate was late: snap
    double elapsed_src = pts - first_arrival_pts_;
    if (elapsed_src > 5.0) {
        // Drift: how fast the offset has moved per second of source time.
        st_.drift_ppm = ((offset_ - (first_arrival_ - first_arrival_pts_)) / elapsed_src) * 1e6;
    }
}

void ClockSync::pause(double now)
{
    if (paused_)
        return;
    paused_time_ = source_time(now, -1.0);
    paused_ = true;
    paused_at_ = now;
}

void ClockSync::resume(double now)
{
    if (!paused_)
        return;
    paused_ = false;
    start_ += now - paused_at_; // wall clock continues where it stopped
}

double ClockSync::source_time(double now, double audio_clock)
{
    if (paused_ && st_.mode != ClockMode::Audio)
        return paused_time_;
    switch (st_.mode) {
    case ClockMode::Virtual:
        return first_pts_ + double(vframes_) / out_hz_;
    case ClockMode::Audio:
        if (audio_clock >= 0)
            return audio_clock;
        return first_pts_; // audio not started yet: hold the first frame
    case ClockMode::Wall:
        return first_pts_ + (now - start_);
    case ClockMode::Live:
        if (!have_offset_)
            return first_pts_;
        return now - offset_ - st_.latency;
    }
    return first_pts_;
}

double RefreshClock::next(double reference, double period, bool catch_up)
{
    if (!init_ || period <= 0) {
        last_err_ = 0;
        init_ = true;
        behind_ = false;
        t_ = reference;
        return t_;
    }
    t_ += period;
    const double err = reference - t_; // > 0: the frames are behind the clock
    last_err_ = err / period;
    if (catch_up && err > kLateAt * period) {
        late_++;
        behind_ = false;
        t_ = reference;
        return t_;
    }
    if (std::fabs(err) > kResyncAt * period) {
        t_ = reference;
        behind_ = false;
        return t_;
    }
    // Count each time the frames fall a refresh behind (edge, not level, so a
    // slow catch-up is one event).
    const bool behind = err > kLateAt * period;
    if (behind && !behind_)
        late_++;
    behind_ = behind;
    t_ += kGain * err;
    return t_;
}

} // namespace kestrel
