// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/ai_upscaler.hpp"

#include "core/log.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string_view>

// The bundled shaders (third_party/artcnn, MIT), built into the program so a
// copied kestreld needs no files next to it.
#define KESTREL_EMBED(name, file)                                                                  \
    __asm__(".pushsection .rodata\n.global " #name "\n.global " #name "_end\n" #name              \
            ":\n.incbin \"" file "\"\n" #name "_end:\n.byte 0\n.popsection\n");                    \
    extern "C" const char name[], name##_end[];
KESTREL_EMBED(kestrel_artcnn_c4f16, KESTREL_ARTCNN_DIR "/ArtCNN_C4F16.glsl")
KESTREL_EMBED(kestrel_artcnn_c4f32, KESTREL_ARTCNN_DIR "/ArtCNN_C4F32.glsl")

namespace kestrel {

namespace {

// The luma plane on its own: what the shaders hook. RGB sources and formats
// with colour in the same plane have none.
bool has_luma_plane(const pl_frame &f)
{
    if (!pl_color_system_is_ycbcr_like(f.repr.sys))
        return false;
    for (int i = 0; i < f.num_planes; i++)
        if (f.planes[i].components == 1 && f.planes[i].component_mapping[0] == PL_CHANNEL_Y)
            return true;
    return false;
}

// Adds up the GPU time of one frame's passes.
void add_pass(void *priv, const pl_render_info *info)
{
    if (info && info->pass)
        *static_cast<uint64_t *>(priv) += info->pass->last;
}

} // namespace

void AiUpscaler::configure(const ScalingSettings &s, const AiContext &c)
{
    const std::string choice = ai_choice(s);
    const std::string key = c.film + "\n" + choice + (c.deadline ? "" : "\nno limit");
    s_ = s;
    c_ = c;
    if (key != key_) {
        key_ = key;
        gave_up_ = logged_active_ = false;
        settle();
        std::lock_guard<std::mutex> lk(m_);
        gpu_ms_ = 0;
        state_ = "off"; // until the next film frame says otherwise
        reason_.clear();
    }
    // Upscale switched off keeps the model: loading it again would hold the
    // picture when it is switched back on.
    if (s.ai_upscaler == "off" || (!choice.empty() && choice != loaded_))
        release();
    std::lock_guard<std::mutex> lk(m_);
    setting_ = s.ai_upscaler;
    model_ = ai_model_name(s);
    limit_ms_ = AiBudget::limit_ms(c.fps);
    // What is known before a film frame arrives (any small size: 1 x 1).
    const std::string why = ai_not_used(s, c, 1, 1);
    if (!gave_up_ && (state_ != "active" || !why.empty())) {
        state_ = s.ai_upscaler == "off" ? "off" : "idle";
        reason_ = state_ == "off" ? "" : why;
    }
}

void AiUpscaler::set_held(bool held)
{
    if (held_ != held)
        settle();
    held_ = held;
}

void AiUpscaler::say(const char *state, const std::string &reason)
{
    std::lock_guard<std::mutex> lk(m_);
    state_ = state;
    reason_ = reason;
}

void AiUpscaler::give_up(const char *state, const std::string &reason)
{
    gave_up_ = true;
    release();
    say(state, reason);
    if (c_.main)
        KLOGW("ai", "AI upscaling with %s off for this film: %s; using the normal upscaler",
              ai_model_name(s_).c_str(), reason.c_str());
}

bool AiUpscaler::wanted(const pl_frame &src, int w, int h)
{
    if (s_.ai_upscaler == "off" || gave_up_)
        return false;
    std::string why = ai_not_used(s_, c_, w, h);
    if (why.empty() && !has_luma_plane(src))
        why = "the source has no separate luma plane (RGB)";
    if (!why.empty()) {
        say("idle", why);
        logged_active_ = false;
        return false;
    }
    return load();
}

bool AiUpscaler::load()
{
    if (shader_)
        return true;
    std::string file;
    std::string_view text;
    if (s_.ai_upscaler == "file") {
        if (s_.ai_shader_path.empty()) {
            give_up("failed", "no shader file is set");
            return false;
        }
        std::ifstream f(s_.ai_shader_path, std::ios::binary);
        constexpr size_t kMax = 32u << 20;
        file.resize(kMax + 1);
        f.read(file.data(), std::streamsize(file.size()));
        file.resize(size_t(f.gcount()));
        if (file.empty() || file.size() > kMax) {
            give_up("failed", file.empty() ? "cannot read " + s_.ai_shader_path : s_.ai_shader_path + " is too large");
            return false;
        }
        text = file;
    } else if (s_.ai_upscaler == "artcnn_c4f32") {
        text = {kestrel_artcnn_c4f32, size_t(kestrel_artcnn_c4f32_end - kestrel_artcnn_c4f32)};
    } else {
        text = {kestrel_artcnn_c4f16, size_t(kestrel_artcnn_c4f16_end - kestrel_artcnn_c4f16)};
    }
    shader_ = pl_mpv_user_shader_parse(ctx_.gpu(), text.data(), text.size());
    rr_ = shader_ ? pl_renderer_create(ctx_.log(), ctx_.gpu()) : nullptr;
    if (!rr_) {
        give_up("failed", "the shader could not be read (is it an mpv user shader?)");
        return false;
    }
    loaded_ = ai_choice(s_);
    settle();
    hook_ = *shader_;
    hook_.priv = this;
    hook_.hook = &AiUpscaler::run_hook;
    hook_.reset = &AiUpscaler::reset_hook;
    return true;
}

void AiUpscaler::release()
{
    pl_renderer_destroy(&rr_);
    pl_mpv_user_shader_destroy(&shader_);
    loaded_.clear();
}

// The shader's own hook, noting whether it did anything: libplacebo only logs
// an error in one and carries on without it.
pl_hook_res AiUpscaler::run_hook(void *priv, const pl_hook_params *params)
{
    auto *self = static_cast<AiUpscaler *>(priv);
    pl_hook_res r = self->shader_->hook(self->shader_->priv, params);
    if (r.failed)
        self->failed_ = true;
    else if (r.output != PL_HOOK_SIG_NONE)
        self->ran_ = true;
    return r;
}

void AiUpscaler::reset_hook(void *priv)
{
    auto *self = static_cast<AiUpscaler *>(priv);
    if (self->shader_->reset)
        self->shader_->reset(self->shader_->priv);
}

bool AiUpscaler::render(const pl_frame &src, const pl_frame &dst, pl_render_params rp)
{
    const auto t0 = std::chrono::steady_clock::now();
    const pl_hook *hooks[1] = {&hook_};
    uint64_t ns = 0;
    rp.hooks = hooks;
    rp.num_hooks = 1;
    rp.info_callback = add_pass;
    rp.info_priv = &ns;
    ran_ = failed_ = false;
    const bool ok = pl_render_image(rr_, &src, &dst, &rp);
    if (!ok || failed_ || pl_renderer_get_errors(rr_).errors != PL_RENDER_ERR_NONE) {
        give_up("failed", "the shader failed on this GPU (see the log above)");
        return false;
    }
    if (!ran_) {
        give_up("failed", "the shader does nothing at this stage (it must hook LUMA)");
        return false;
    }
    if (c_.main)
        ctx_.add_gpu_ns(GpuStage::Upscale, ns);
    if (!logged_active_ && c_.main) {
        logged_active_ = true;
        KLOGI("ai", "AI upscaling: %s, %.0fx%.0f -> %.0fx%.0f (first frame took %.0f ms to prepare)",
              ai_model_name(s_).c_str(), dst.crop.x1 / 2, dst.crop.y1 / 2, dst.crop.x1, dst.crop.y1,
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        ctx_.shader_cache().save_soon();
    }
    const bool slow = !held_ && budget_.too_slow(double(ns) / 1e6, c_.fps);
    {
        std::lock_guard<std::mutex> lk(m_);
        state_ = "active";
        reason_.clear();
        if (budget_.average() > 0)
            gpu_ms_ = budget_.average();
    }
    if (slow && c_.deadline && c_.main) {
        char b[160];
        std::snprintf(b, sizeof b, "too slow, %.1f ms of GPU time per film frame (limit %.1f ms)", budget_.average(),
                      AiBudget::limit_ms(c_.fps));
        give_up("too_slow", b); // this frame is done and good: the next ones are made the normal way
    }
    return true;
}

nlohmann::json AiUpscaler::status() const
{
    std::lock_guard<std::mutex> lk(m_);
    return {{"setting", setting_}, {"model", model_}, {"state", state_},
            {"reason", reason_},   {"gpu_ms", gpu_ms_}, {"limit_ms", limit_ms_}};
}

} // namespace kestrel
