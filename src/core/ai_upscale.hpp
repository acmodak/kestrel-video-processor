// SPDX-License-Identifier: GPL-3.0-or-later
// AI upscaling: the rules that need no GPU. When a film frame is enlarged by a
// neural network, and when that is given up because it takes too long. The
// shader itself runs in gpu/ai_upscaler.
#pragma once

#include "core/settings.hpp"

#include <string>

namespace kestrel {

// What the engine knows about the picture to be enlarged.
struct AiContext {
    std::string film;          // changes with the film or the signal: a new one gets a new try
    double fps = 24.0;
    int out_w = 0, out_h = 0;  // the picture sent to the display
    std::string blocked;       // why it may not be used now ("" = it may)
    bool deadline = false;     // shown in real time: give up when too slow
    bool main = true;          // the picture itself, not a comparison's right half
};

// The model asked for, as one string: "" when none is (off, or Upscale off).
// Two settings with the same choice make the same picture from a film frame.
std::string ai_choice(const ScalingSettings &s);

// "ArtCNN C4F16", or the file's name.
std::string ai_model_name(const ScalingSettings &s);

// Why a w x h film frame is not enlarged by the model; "" when it is.
// The film must be smaller than the output by more than kAiMinScale both ways.
constexpr double kAiMinScale = 1.3;
std::string ai_not_used(const ScalingSettings &s, const AiContext &c, int w, int h);

// Decides from the GPU time of each film frame that the model is too slow.
class AiBudget {
public:
    // The share of one film frame's time the model may take. The rest is for
    // motion estimation, made frames, tone mapping and the display.
    static constexpr double kShare = 0.4;
    static double limit_ms(double fps) { return 1000.0 * kShare / (fps > 0 ? fps : 24.0); }

    void reset() { *this = {}; }
    // One film frame's time (0: not measured, ignored). True once the average
    // has stayed over the limit for kFrames frames, or for kFramesFar when it
    // takes longer than the whole film frame lasts.
    bool too_slow(double ms, double fps);
    double average() const { return avg_; }

    static constexpr int kFrames = 48, kFramesFar = 12;

private:
    double avg_ = 0;
    int over_ = 0;
};

} // namespace kestrel
