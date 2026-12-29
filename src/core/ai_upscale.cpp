// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ai_upscale.hpp"

#include <algorithm>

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
    if (w <= 0 || h <= 0 || std::min(double(c.out_w) / w, double(c.out_h) / h) <= kAiMinScale)
        return "the film is not enough smaller than the output";
    return {};
}

bool AiBudget::too_slow(double ms, double fps)
{
    if (ms <= 0)
        return false;
    avg_ = avg_ == 0 ? ms : avg_ * 0.9 + ms * 0.1;
    const double frame = 1000.0 / (fps > 0 ? fps : 24.0);
    over_ = avg_ > limit_ms(fps) ? over_ + 1 : 0;
    return over_ >= (avg_ > frame ? kFramesFar : kFrames);
}

} // namespace kestrel
