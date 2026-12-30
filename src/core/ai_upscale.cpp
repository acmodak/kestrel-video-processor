// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ai_upscale.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace kestrel {

std::string ai_choice(const ScalingSettings &s)
{
    if (!s.upscale || s.ai_upscaler == "off")
        return {};
    return s.ai_upscaler == "file" ? "file:" + s.ai_shader_path : s.ai_upscaler;
}

std::string ai_model_name(const ScalingSettings &s)
{
    if (s.ai_upscaler == "artcnn_c4f16")
        return "ArtCNN C4F16";
    if (s.ai_upscaler == "artcnn_c4f32")
        return "ArtCNN C4F32";
    if (s.ai_upscaler == "file")
        return s.ai_shader_path.substr(s.ai_shader_path.find_last_of('/') + 1); // npos + 1 = 0
    return {};
}

std::string ai_not_used(const ScalingSettings &s, const AiContext &c, int w, int h)
{
    if (s.ai_upscaler == "off")
        return "off";
    if (!s.upscale)
        return "Upscale to display size is off";
    if (!c.blocked.empty())
        return c.blocked;
    const double scale = w > 0 && h > 0 ? std::min(double(c.out_w) / w, double(c.out_h) / h) : 1.0;
    if (scale <= 1.0)
        return "not needed: the film is already as large as the display";
    if (scale <= kAiMinScale)
        return "not needed: the film is only slightly smaller than the display";
    return {};
}

void AiBudget::settle(double fps)
{
    *this = {};
    skip_ = int(std::ceil(kSettleS * (fps > 0 ? fps : 24.0)));
}

bool AiBudget::too_slow(double ms, double fps)
{
    if (skip_ > 0) {
        // Shown, but not judged, and not carried into the average after it.
        if (ms > 0)
            avg_ = ms;
        if (--skip_ == 0)
            avg_ = 0;
        return false;
    }
    if (ms <= 0)
        return false;
    avg_ = avg_ == 0 ? ms : avg_ * 0.9 + ms * 0.1;
    const double frame = 1000.0 / (fps > 0 ? fps : 24.0);
    over_ = over_ << 1 | uint64_t(ms > limit_ms(fps));
    far_ = far_ << 1 | uint64_t(ms > frame);
    const auto among = [](uint64_t bits, int window) { return std::popcount(bits & ((uint64_t(1) << window) - 1)); };
    return among(over_, kWindow) >= kOver || among(far_, kWindowFar) >= kOverFar;
}

} // namespace kestrel
