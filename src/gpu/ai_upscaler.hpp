// SPDX-License-Identifier: GPL-3.0-or-later
// Enlarges a film frame to twice its size with a neural network, an mpv-style
// user shader on the luma plane (ArtCNN, or the user's own file). Runs once per
// film frame, on the film's own Y'CbCr planes, so its cost does not repeat on
// every refresh and motion works on the enlarged pictures.
//
// It has a renderer of its own, made on first use: nothing here touches the
// normal picture path while it is off, and an error in a shader stays here.
#pragma once

#include "core/ai_upscale.hpp"
#include "gpu/gpu_context.hpp"

#include <libplacebo/shaders/custom.h>

#include <mutex>

namespace kestrel {

class AiUpscaler {
public:
    explicit AiUpscaler(GpuContext &ctx) : ctx_(ctx) {}
    ~AiUpscaler() { release(); }

    // Another film, model or Upscale switch gives a model that failed or was
    // too slow another try.
    void configure(const ScalingSettings &s, const AiContext &c);

    // The picture is held (paused): its frames are not judged for speed, nor
    // are the first ones after it goes on.
    void set_held(bool held);
    // The film goes on somewhere else (a seek): start judging again.
    void settle() { budget_.settle(c_.fps); }

    // Whether the w x h frame `src` is enlarged by the model (loads it on first use).
    bool wanted(const pl_frame &src, int w, int h);
    // Render `src` into `dst` (twice the size). false: it failed, and is off
    // from now on; render the frame the normal way.
    bool render(const pl_frame &src, const pl_frame &dst, pl_render_params rp);

    // {setting, model, state: off | idle | active | failed | too_slow, reason,
    //  gpu_ms, limit_ms}. Thread-safe.
    nlohmann::json status() const;

private:
    static pl_hook_res run_hook(void *priv, const pl_hook_params *params);
    static void reset_hook(void *priv);
    bool load();
    void release();
    void give_up(const char *state, const std::string &reason);
    void say(const char *state, const std::string &reason);

    GpuContext &ctx_;
    ScalingSettings s_;
    AiContext c_;
    std::string key_;                 // film, model and Upscale the state below is for
    bool gave_up_ = false;
    bool held_ = false;
    bool logged_active_ = false;
    pl_renderer rr_ = nullptr;
    const pl_hook *shader_ = nullptr; // as parsed
    std::string loaded_;              // the ai_choice() it was parsed for
    pl_hook hook_{};                  // shader_, watched: see run_hook
    bool ran_ = false, failed_ = false;
    AiBudget budget_;

    mutable std::mutex m_;
    std::string state_ = "off", reason_, setting_ = "off", model_; // under m_
    double gpu_ms_ = 0, limit_ms_ = 0;                             // under m_
};

} // namespace kestrel
