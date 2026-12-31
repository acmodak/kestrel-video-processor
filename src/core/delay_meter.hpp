// SPDX-License-Identifier: GPL-3.0-or-later
// How long a picture takes from the source to the display, and where that time
// goes: from the cable (capture card), from Kodi showing it, or, for a film,
// from the moment the engine takes the decoded frame. The parts follow each other, so they always add up
// to the total. (Stage timings don't: Motion works while its frames wait in the
// look-ahead.) Plain arithmetic on times given by the caller (seconds on any
// steady clock), so it is tested without a card. Not thread-safe: the caller
// holds its own lock.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>

namespace kestrel {

inline double steady_seconds()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Where the way starts.
enum class DelayFrom { Card, Kodi, Film };
inline DelayFrom delay_from(const std::string &source)
{
    return source == "decklink" || source == "v4l2" || source == "testcapture" ? DelayFrom::Card
           : source == "kodi"                                                  ? DelayFrom::Kodi
                                                                               : DelayFrom::Film;
}

// When one frame passed each point.
struct FrameTimes {
    double arrived = -1; // handed over (card, Kodi) or taken (film); < 0: not known
    double ready = 0;    // copied and unpacked, waiting for the engine
    double taken = 0;    // the engine took it
    double ingested = 0; // on the GPU, in the working format
};

// A picture between two frames belongs to a moment between theirs.
inline FrameTimes between(const FrameTimes &a, const FrameTimes &b, double f)
{
    if (f <= 0 || a.arrived < 0 || b.arrived < 0)
        return a;
    auto mix = [f](double x, double y) { return x + (y - x) * f; };
    return {mix(a.arrived, b.arrived), mix(a.ready, b.ready), mix(a.taken, b.taken), mix(a.ingested, b.ingested)};
}

struct DelayParts {
    // In order, seconds. Receive and Queue are worked out, not measured: a card
    // hands a frame over once all of it has come in (about one source frame),
    // and a full display queue shows a picture its depth less one refreshes on.
    enum Part { Receive, Capture, Pickup, Intake, Hold, Draw, Queue, Count };
    double s[Count] = {};
    double total() const
    {
        double t = 0;
        for (double v : s)
            t += v;
        return t;
    }
};

// drawn: when the picture was finished; work: how long drawing it took.
inline DelayParts delay_parts(const FrameTimes &f, double drawn, double work, double frame_s, double queue_s)
{
    DelayParts d;
    d.s[DelayParts::Receive] = frame_s;
    d.s[DelayParts::Capture] = f.ready - f.arrived;
    d.s[DelayParts::Pickup] = f.taken - f.ready;
    d.s[DelayParts::Intake] = f.ingested - f.taken;
    d.s[DelayParts::Draw] = std::clamp(work, 0.0, std::max(0.0, drawn - f.ingested));
    d.s[DelayParts::Hold] = drawn - f.ingested - d.s[DelayParts::Draw];
    d.s[DelayParts::Queue] = queue_s;
    return d;
}

// Averages over the last 10 s and the longest of the last minute, kept per second.
class DelayMeter {
public:
    static constexpr int kAverage = 10, kWorst = 60;
    static constexpr double kStale = 2.0; // no new picture for this long: nothing to report

    void reset() { *this = {}; }
    void add(const DelayParts &d, double now)
    {
        const int64_t sec = int64_t(now);
        Second &b = secs_[sec % kWorst];
        if (b.sec != sec)
            b = {sec};
        for (int i = 0; i < DelayParts::Count; i++)
            b.sum.s[i] += d.s[i];
        b.n++;
        b.worst = std::max(b.worst, d.total());
        last_ = now;
    }
    // false: nothing measured lately.
    bool read(double now, DelayParts *average, double *worst) const
    {
        if (last_ < 0 || now - last_ > kStale)
            return false;
        const int64_t sec = int64_t(now);
        *average = {};
        *worst = 0;
        int n = 0;
        for (const Second &b : secs_) {
            if (b.sec < 0 || sec - b.sec >= kWorst)
                continue;
            *worst = std::max(*worst, b.worst);
            if (sec - b.sec >= kAverage)
                continue;
            for (int i = 0; i < DelayParts::Count; i++)
                average->s[i] += b.sum.s[i];
            n += b.n;
        }
        if (n == 0)
            return false;
        for (double &v : average->s)
            v /= n;
        return true;
    }

private:
    struct Second {
        int64_t sec = -1;
        DelayParts sum;
        int n = 0;
        double worst = 0;
    };
    Second secs_[kWorst];
    double last_ = -1;
};

} // namespace kestrel
