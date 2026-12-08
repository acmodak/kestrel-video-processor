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
    shots_.clear();
    shot_ = Shot{};
    in_shot_ = returned_ = false;
    floor_pq_ = 0;
}

std::optional<ToneDecision> PeakTracker::push(const FrameStats &st)
{
    Pending f;
    f.index = st.index;
    f.peak_pq = st.percentile_pq(p_.percentile);
    f.avg_pq = st.avg_pq;
    f.change = 0;
    f.cut = false;
    f.fp.zones = st.zones;
    f.fp.tint_rb = st.tint_rb;
    f.fp.tint_g = st.tint_g;
    f.fp.lit = st.lit_fraction;

    // Scene change detection against a fast follower of the average.
    const float a = 1.0f - std::exp(-1.0f / std::max(p_.scene_window_frames, 1.0f));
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

float PeakTracker::distance(const Fingerprint &a, const Fingerprint &b)
{
    float d = 0;
    for (int i = 0; i < kZones; i++)
        d += std::fabs(a.zones[i] - b.zones[i]);
    d /= kZones;
    // Tint differences are small numbers; weigh them so a change of light
    // colour counts about as much as a change of layout.
    d += 2.0f * (std::fabs(a.tint_rb - b.tint_rb) + std::fabs(a.tint_g - b.tint_g));
    return d;
}

// One more frame of the current shot.
void PeakTracker::shot_frame(const Pending &f)
{
    Shot &s = shot_;
    s.last = f.index;
    s.frames++;
    uint16_t &bin = s.peaks[size_t(std::clamp(int(f.peak_pq * kLevelBins), 0, kLevelBins - 1))];
    if (bin < 65535)
        bin++;
    if (s.fp_frames < std::max(p_.fingerprint_frames, 1)) {
        const float w = 1.0f / float(++s.fp_frames);
        for (int i = 0; i < kZones; i++)
            s.fp.zones[i] += w * (f.fp.zones[i] - s.fp.zones[i]);
        s.fp.tint_rb += w * (f.fp.tint_rb - s.fp.tint_rb);
        s.fp.tint_g += w * (f.fp.tint_g - s.fp.tint_g);
        s.fp.lit += w * (f.fp.lit - s.fp.lit);
    }
}

// A hard cut: close the shot that ended, and decide whether the new one is a
// shot seen shortly before. Sets floor_pq_ for the new shot.
void PeakTracker::shot_cut(const Pending &f)
{
    if (in_shot_ && shot_.frames > 0) {
        // The shot's level: 90th percentile of its frame peaks, so one flash
        // does not speak for the whole shot.
        int total = 0;
        for (uint16_t c : shot_.peaks)
            total += c;
        int need = std::max(1, int(std::ceil(0.9 * total))), acc = 0;
        for (int b = 0; b < kLevelBins; b++) {
            acc += shot_.peaks[size_t(b)];
            if (acc >= need) {
                shot_.level = (float(b) + 1.0f) / kLevelBins;
                break;
            }
        }
        shots_.push_back(shot_);
    }
    while (!shots_.empty() && f.index > shots_.front().last + uint64_t(p_.memory_frames))
        shots_.pop_front();
    while (shots_.size() > 64)
        shots_.pop_front();

    // Fingerprint of the new shot: this frame and the following ones up to the
    // next cut, as far as the look-ahead reaches.
    Fingerprint fp = f.fp;
    int n = 1;
    for (const Pending &q : q_) {
        if (q.cut || n >= std::max(p_.fingerprint_frames, 1))
            break;
        n++;
        const float w = 1.0f / float(n);
        for (int i = 0; i < kZones; i++)
            fp.zones[i] += w * (q.fp.zones[i] - fp.zones[i]);
        fp.tint_rb += w * (q.fp.tint_rb - fp.tint_rb);
        fp.tint_g += w * (q.fp.tint_g - fp.tint_g);
        fp.lit += w * (q.fp.lit - fp.lit);
    }

    floor_pq_ = 0;
    returned_ = false;
    constexpr float kMinLit = 0.05f; // a near-black picture has no usable fingerprint
    if (fp.lit >= kMinLit) {
        // The most recent matching shot; the scene runs from it to now.
        for (int i = int(shots_.size()) - 1; i >= 0; i--) {
            const Shot &s = shots_[size_t(i)];
            if (s.fp.lit < kMinLit || distance(fp, s.fp) > p_.match_distance)
                continue;
            float lvl = 0;
            for (size_t j = size_t(i); j < shots_.size(); j++)
                lvl = std::max(lvl, shots_[j].level);
            floor_pq_ = lvl;
            returned_ = true;
            break;
        }
    }

    shot_ = Shot{};
    shot_.first = f.index;
    in_shot_ = true;
}

ToneDecision PeakTracker::emit()
{
    Pending cur = q_.front();
    q_.pop_front();

    const bool memory = p_.memory_frames > 0;
    if (memory) {
        if (cur.cut || !in_shot_)
            shot_cut(cur);
        shot_frame(cur);
    } else {
        floor_pq_ = 0;
        returned_ = false;
    }
    const bool returned = cur.cut && returned_;
    // Within a recognised scene the curve does not relax below the scene's peak.
    const float want = std::max(cur.peak_pq, floor_pq_);

    const float a = 1.0f - std::exp(-1.0f / std::max(p_.smoothing_frames, 1.0f));
    if (!init_) {
        s_peak_ = want;
        s_avg_ = cur.avg_pq;
        init_ = true;
    } else {
        // Instant attack (the look-ahead ramp below has already prepared for it),
        // smooth release: highlights are never clipped waiting for the follower.
        if (cur.peak_pq > s_peak_)
            s_peak_ = cur.peak_pq;
        else
            s_peak_ += a * (want - s_peak_);
        s_avg_ += a * (cur.avg_pq - s_avg_);
        // Scene change: blend toward this frame, fully on a hard cut.
        s_peak_ += cur.change * (want - s_peak_);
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
    d.shot_return = returned;
    d.scene_floor_nits = floor_pq_ > 0 ? nits_from_pq(floor_pq_) : 0.0f;
    return d;
}

} // namespace kestrel
