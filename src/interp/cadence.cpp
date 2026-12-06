// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/cadence.hpp"

#include <algorithm>
#include <cmath>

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

double snap_frame_rate(double fps)
{
    static const double known[] = {24000.0 / 1001, 24, 25, 30000.0 / 1001, 30, 48, 50,
                                   60000.0 / 1001, 60, 100, 120000.0 / 1001, 120, 144};
    for (double k : known)
        if (std::fabs(fps - k) < 0.0015 * k)
            return k;
    return fps;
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
    for (double hz : avail) {
        double k = hz / src;
        double kr = std::round(k);
        if (kr < 1 || std::fabs(k - kr) > 0.0002 * kr)
            continue;
        double err = std::fabs(hz - target) + (hz > target + 0.5 ? 0.25 : 0.0);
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
