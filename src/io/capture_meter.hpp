// SPDX-License-Identifier: GPL-3.0-or-later
// How well a capture input delivers: frames a second against the signal's own
// rate, frames that went missing, and times the signal went away. Plain
// arithmetic on times given by the caller (seconds on any steady clock), so it
// is tested without a card. Not thread-safe: the caller holds its own lock.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>

namespace kestrel {

struct CaptureStats {
    std::string card;          // as the driver names it
    std::string format;        // e.g. "YCbCr 4:2:2 10-bit"; empty: no signal seen yet
    int width = 0, height = 0; // what the source sends
    double fps = 0;            // the signal's rate
    double fps_in = -1;        // frames arriving a second; -1: too early to say
    int64_t frames = 0;
    int64_t missed = 0;         // sent by the source, never handed over by the card
    int64_t skipped = 0;        // arrived, thrown away: the engine fell behind
    bool missed_lately = false; // either, in the last 10 s
    int losses = 0;             // times the signal went away (the current one included)
    bool lost = false;          // away now
    double loss_ago = -1;       // seconds since the last loss began; -1: none
    double loss_s = 0;          // how long it lasted (so far)
    int temp_c = -1;            // -1: not reported
    int pcie_gen = 0, pcie_lanes = 0; // 0: not reported
    std::string problem;        // why there is no picture, when known
};

class CaptureMeter {
public:
    static constexpr double kLoss = 0.5; // no frame for this long: the signal went away

    // The source's format was detected or changed.
    void format(double fps, double now)
    {
        fps_ = fps;
        prev_hw_ = -1;
        times_.clear();
        changed_ = true;
        format_at_ = now;
        since_format_ = 0;
    }
    // A frame with a picture arrived. hw: the card's own time stamp in seconds, < 0: none.
    void frame(double now, double hw)
    {
        if (last_ >= 0 && now - last_ > kLoss) {
            // A gap around a new format is the source changing modes, not a fault.
            if (!changed_) {
                losses_++;
                loss_at_ = last_;
                loss_s_ = now - last_;
            }
            prev_hw_ = -1;
            times_.clear();
        }
        if (hw >= 0 && prev_hw_ >= 0 && fps_ > 0) {
            const long k = std::lround((hw - prev_hw_) * fps_);
            if (k > 1) {
                missed_ += k - 1;
                missed_at_ = now;
            }
        }
        prev_hw_ = hw;
        changed_ = false;
        last_ = now;
        frames_++;
        since_format_++;
        times_.push_back(now);
        while (now - times_.front() > 2.0)
            times_.pop_front();
    }
    // A frame that arrived was thrown away: the engine fell behind.
    void skip(double now)
    {
        skipped_++;
        missed_at_ = now;
    }
    // A format is known, but no frame has come for `s` seconds since it was reported.
    bool nothing_since_format(double s, double now) const
    {
        return format_at_ >= 0 && since_format_ == 0 && now - format_at_ > s;
    }
    void read(CaptureStats &out, double now) const
    {
        out.fps = fps_;
        out.frames = frames_;
        out.missed = missed_;
        out.skipped = skipped_;
        out.missed_lately = missed_at_ >= 0 && now - missed_at_ < 10;
        out.lost = last_ >= 0 && now - last_ > kLoss;
        const bool counted = out.lost && !changed_; // a loss still going on
        out.losses = losses_ + (counted ? 1 : 0);
        out.loss_ago = counted ? now - last_ : loss_at_ >= 0 ? now - loss_at_ : -1;
        out.loss_s = counted ? now - last_ : loss_s_;
        const double span = times_.size() > 1 ? times_.back() - times_.front() : 0;
        out.fps_in = out.lost ? 0 : span >= 0.9 ? double(times_.size() - 1) / span : -1;
    }

private:
    double fps_ = 0, last_ = -1, prev_hw_ = -1, format_at_ = -1, missed_at_ = -1, loss_at_ = -1, loss_s_ = 0;
    int64_t frames_ = 0, missed_ = 0, skipped_ = 0, since_format_ = 0;
    int losses_ = 0;
    bool changed_ = false;
    std::deque<double> times_;
};

// About what a card's PCI Express link carries, in GB/s, after protocol
// overhead. 0: unknown.
inline double pcie_gbytes(int gen, int lanes)
{
    static const double lane[] = {0, 0.25, 0.5, 0.985, 1.969, 3.938};
    return gen >= 1 && gen <= 5 && lanes > 0 ? 0.85 * lane[gen] * lanes : 0;
}

// Why a detected signal gives no picture: more data than the card's slot
// carries, or (the driver does not say) something else.
inline std::string no_picture_reason(int w, int h, double fps, double bytes_per_pixel, int gen, int lanes)
{
    char sig[64], b[320];
    std::snprintf(sig, sizeof sig, "The source sends %dx%d at %.5g Hz", w, h, std::round(fps * 1000) / 1000);
    const double need = double(w) * h * fps * bytes_per_pixel / 1e9, room = pcie_gbytes(gen, lanes);
    if (room > 0 && need > room)
        std::snprintf(b, sizeof b,
                      "%s, about %.1f GB/s, but the card's slot (PCIe %d.0 x%d) carries about %.1f. "
                      "Set the source to a lower resolution or rate.",
                      sig, need, gen, lanes, room);
    else
        std::snprintf(b, sizeof b,
                      "%s, but no picture arrives. Try another resolution or rate on the source. "
                      "The card does not capture copy-protected (HDCP) sources.",
                      sig);
    return b;
}

} // namespace kestrel
