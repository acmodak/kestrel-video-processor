// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/cadence.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace kestrel {

static float apply_strength(float t, const CadenceParams &p)
{
    switch (p.mode) {
    case InterpMode::Repeat:
        return t < 0.5f ? 0.0f : 1.0f; // nearest frame
    case InterpMode::Blend:
    case InterpMode::Flow: {
        // Pull toward the nearer frame: strength 1 keeps t, 0 snaps to it.
        float near = t < 0.5f ? 0.0f : 1.0f;
        return near + (t - near) * std::clamp(p.strength, 0.0f, 1.0f);
    }
    }
    return t;
}

CadenceStep plan_step(double time, const std::vector<double> &ft,
                      const std::vector<int64_t> &idx, const CadenceParams &p)
{
    CadenceStep s;
    if (ft.empty())
        return s;
    if (time <= ft.front()) {
        s.a = s.b = idx.front();
        return s;
    }
    if (time >= ft.back()) {
        s.a = s.b = idx.back();
        return s;
    }
    auto it = std::upper_bound(ft.begin(), ft.end(), time);
    size_t j = size_t(it - ft.begin()); // ft[j-1] <= time < ft[j]
    double t0 = ft[j - 1], t1 = ft[j];
    float t = t1 > t0 ? float((time - t0) / (t1 - t0)) : 0.0f;
    t = apply_strength(t, p);
    // Snap near-integer positions: container timestamps are rounded (MKV stores
    // milliseconds, so 23.976 fps frames sit up to ~0.5 ms off their ideal time).
    // Without this, a frame stamped a hair late is skipped once and repeated once.
    const float snap = 0.03f;
    if (t < snap) {
        s.a = s.b = idx[j - 1];
    } else if (t > 1.0f - snap) {
        s.a = s.b = idx[j];
    } else {
        s.a = idx[j - 1];
        s.b = idx[j];
        s.t = t;
    }
    return s;
}

CadenceStep with_strength(const CadenceStep &s, float strength)
{
    if (!s.synthesize())
        return s;
    CadenceParams p;
    p.mode = InterpMode::Flow;
    p.strength = strength;
    const float t = apply_strength(s.t, p);
    // Same snapping as plan_step: a step pulled onto a real frame shows it.
    const float snap = 0.03f;
    CadenceStep o = s;
    if (t < snap) {
        o.b = o.a;
        o.t = 0;
    } else if (t > 1.0f - snap) {
        o.a = o.b;
        o.t = 0;
    } else {
        o.t = t;
    }
    return o;
}

float adapt_factor(float widths_per_s, float adapt_seconds)
{
    if (adapt_seconds <= 0)
        return 1.0f;
    const float full = 1.0f / adapt_seconds, none = 0.25f * full;
    const float x = std::clamp((widths_per_s - none) / (full - none), 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

float ramp_factor(const std::vector<float> &f, int radius)
{
    float best = 0;
    for (int k = 0; k < int(f.size()); k++) {
        if (f[size_t(k)] < 0)
            continue;
        const float fall = 1.0f - float(std::abs(k - radius)) / float(radius + 1);
        best = std::max(best, f[size_t(k)] * fall);
    }
    return best;
}

double snap_frame_rate(double fps)
{
    static const double known[] = {24000.0 / 1001, 24, 25, 30000.0 / 1001, 30, 48, 50,
                                   60000.0 / 1001, 60, 100, 120000.0 / 1001, 120, 144};
    // Tight enough to keep 24.000 and 23.976 apart (they differ by 0.1 %), loose
    // enough for rates a container rounded (23.98, 29.97).
    for (double k : known)
        if (std::fabs(fps - k) < 0.0003 * k)
            return k;
    return fps;
}

bool rate_slips(double src, double out)
{
    if (src <= 0 || out <= 0)
        return false;
    const double k = out / src, kr = std::round(k);
    if (kr < 1)
        return false;
    const double off = std::fabs(k - kr) / kr;
    // At 1:1 there is never a frame to make: any drift (rates a hair apart, or
    // playback following the audio clock) is absorbed by an occasional repeat
    // or skip. At higher exact multiples (24 -> 120) the in-between frames are
    // the point; only a near miss is a clock mismatch.
    if (kr == 1)
        return off < 0.005;
    return off > 0.0002 && off < 0.005;
}

double choose_refresh(double src, double target, const std::vector<double> &avail)
{
    const bool any_rate = target <= 0;
    if (any_rate)
        target = 60;
    if (src <= 0)
        return avail.empty() ? target : avail.front();
    double best = 0, best_err = 1e9;
    // Prefer exact multiples the display offers; among them, the closest to target.
    // When interpolating, half steps from 2.5x up count too (23.976 -> 59.94 where
    // the link stops at 60 Hz, as HDMI 2.0 at 4K): every in-between frame is made,
    // so there is no 3:2 judder, and it beats showing the film at 1:1 with nothing
    // to make. Without interpolation (any_rate) only whole multiples.
    for (double hz : avail) {
        const double k = hz / src;
        const double kr = std::round(k), k2 = std::round(2 * k);
        double penalty;
        if (kr >= 1 && std::fabs(k - kr) <= 0.0002 * kr)
            penalty = 0;
        else if (!any_rate && k2 >= 5 && std::fabs(2 * k - k2) <= 0.0002 * k2)
            penalty = 0.5; // a whole multiple as close to the target wins
        else
            continue;
        double err = std::fabs(hz - target) + (hz > target + 0.5 ? 0.25 : 0.0) + penalty;
        if (err < best_err) {
            best_err = err;
            best = hz;
        }
    }
    if (best > 0)
        return best;
    // No list of modes: the source rate itself, or the multiple nearest the target.
    if (any_rate)
        return src;
    double k = std::max(1.0, std::round(target / src));
    return src * k;
}

std::vector<CadenceStep> ideal_cadence(double src, double hz, int steps, const CadenceParams &p)
{
    std::vector<double> ft;
    std::vector<int64_t> idx;
    int nframes = int(std::ceil(steps * src / hz)) + 3;
    for (int i = 0; i < nframes; i++) {
        ft.push_back(i / src);
        idx.push_back(i);
    }
    std::vector<CadenceStep> out;
    for (int k = 0; k < steps; k++)
        out.push_back(plan_step(k / hz, ft, idx, p));
    return out;
}

} // namespace kestrel
