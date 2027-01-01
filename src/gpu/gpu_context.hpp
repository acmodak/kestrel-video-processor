// SPDX-License-Identifier: GPL-3.0-or-later
// Vulkan device and libplacebo objects shared by the whole pipeline.
#pragma once

#include "gpu/shader_cache.hpp"

#include <libplacebo/dispatch.h>
#include <libplacebo/log.h>
#include <libplacebo/renderer.h>
#include <libplacebo/vulkan.h>

#include <string>
#include <vector>

namespace kestrel {

// What the GPU spends its time on, per stage. Results arrive a frame or two
// after the work (GPU timers are read back later), so the numbers are only
// meaningful as averages over many frames.
enum class GpuStage { Upload, Upscale, Measure, Synth, Render, Warp, Count };
const char *gpu_stage_name(GpuStage s);

class GpuContext {
public:
    GpuContext() = default;
    ~GpuContext();
    GpuContext(const GpuContext &) = delete;
    GpuContext &operator=(const GpuContext &) = delete;

    // Step 1: Vulkan instance (with extra instance extensions, e.g. for direct display).
    bool create_instance(const std::vector<const char *> &extensions, bool debug = false);
    // Step 2: device. `surface` (optional) makes sure the chosen queue can present to it.
    bool create_device(VkSurfaceKHR surface = VK_NULL_HANDLE, bool allow_software = true,
                       const std::string &device_name = {},
                       VkPhysicalDevice device = VK_NULL_HANDLE);

    pl_log log() const { return log_; }
    pl_vk_inst inst() const { return inst_; }
    VkInstance vk_instance() const { return inst_ ? inst_->instance : VK_NULL_HANDLE; }
    pl_vulkan vk() const { return vk_; }
    pl_gpu gpu() const { return vk_ ? vk_->gpu : nullptr; }
    pl_dispatch dispatch() const { return dp_; }
    pl_renderer renderer() const { return rr_; }
    std::string device_name() const { return device_name_; }

    // Shaders kept between runs; does nothing outside the service.
    ShaderCache &shader_cache() { return shader_cache_; }

    // Common formats.
    pl_fmt fmt_working() const { return fmt_working_; } // rgba16f: storable + sampleable
    pl_fmt fmt_readback() const { return fmt_readback_; } // rgba32f host-readable
    pl_fmt fmt_flow() const { return fmt_flow_; }         // rg32f sampleable, host-writable
    pl_fmt fmt_mask() const { return fmt_mask_; }         // r32f (else rg32f), sampleable, host-writable
    bool flow_linear() const { return flow_linear_; }

    pl_tex create_tex(int w, int h, pl_fmt fmt, bool storable, bool host_readable = false,
                      bool host_writable = false) const;

    // Once per presented frame, after Kestrel's own dispatches for it.
    void end_frame();

    // GPU timing. Renderer passes are counted through `params` (sets its info
    // callback); Kestrel's own compute passes take a timer from `timer()`.
    // Main thread only.
    void time_render(pl_render_params &params, GpuStage s);
    pl_timer timer(GpuStage s, int slot = 0);
    // Time measured by the caller (gpu/ai_upscaler).
    void add_gpu_ns(GpuStage s, uint64_t ns) { stage_ns_[int(s)] += ns; }
    // GPU nanoseconds recorded for the stage since the last call (0 when the
    // GPU has no timers).
    uint64_t take_gpu_ns(GpuStage s);

private:
    ShaderCache shader_cache_;
    pl_log log_ = nullptr;
    pl_vk_inst inst_ = nullptr;
    pl_vulkan vk_ = nullptr;
    pl_dispatch dp_ = nullptr;
    pl_renderer rr_ = nullptr;
    pl_fmt fmt_working_ = nullptr, fmt_readback_ = nullptr, fmt_flow_ = nullptr, fmt_mask_ = nullptr;
    bool flow_linear_ = false;
    std::string device_name_;
    static constexpr int kTimerSlots = 4;
    pl_timer timers_[int(GpuStage::Count)][kTimerSlots] = {};
    uint64_t stage_ns_[int(GpuStage::Count)] = {};
};

// C++-friendly helpers (libplacebo's convenience macros are C99 compound literals).
inline pl_tex_params tex_desc(int w, int h, pl_fmt fmt, bool renderable, bool storable,
                              bool host_writable = false, bool host_readable = false)
{
    pl_tex_params p{};
    p.w = w;
    p.h = h;
    p.format = fmt;
    p.sampleable = bool(fmt->caps & PL_FMT_CAP_SAMPLEABLE);
    p.renderable = renderable;
    p.storable = storable;
    // Needed for clearing borders (letterbox/pillarbox) and for copies.
    p.blit_dst = bool(fmt->caps & PL_FMT_CAP_BLITTABLE);
    p.blit_src = bool(fmt->caps & PL_FMT_CAP_BLITTABLE);
    p.host_writable = host_writable;
    p.host_readable = host_readable;
    return p;
}
inline bool tex_ensure(pl_gpu gpu, pl_tex *t, const pl_tex_params &p) { return pl_tex_recreate(gpu, t, &p); }
inline bool tex_upload(pl_gpu gpu, pl_tex t, const void *data)
{
    pl_tex_transfer_params p{};
    p.tex = t;
    p.ptr = const_cast<void *>(data);
    return pl_tex_upload(gpu, &p);
}
inline bool tex_download(pl_gpu gpu, pl_tex t, void *data)
{
    pl_tex_transfer_params p{};
    p.tex = t;
    p.ptr = data;
    return pl_tex_download(gpu, &p);
}
inline bool dispatch_run(pl_dispatch dp, pl_shader *sh, pl_tex target, pl_timer timer = nullptr)
{
    pl_dispatch_params p{};
    p.shader = sh;
    p.target = target;
    p.timer = timer;
    return pl_dispatch_finish(dp, &p);
}

// A frame in the pipeline's working format: RGBA16F, BT.2020 primaries, PQ.
struct WorkingFrame {
    pl_tex tex = nullptr;
    int width = 0, height = 0; // of the texture
    // Texture pixels per film pixel: 2 after AI upscaling. Placement, motion
    // thresholds and subtitles count in film pixels.
    int scale = 1;
    // The colours the picture can hold, inside the BT.2020 it is stored as (film_gamut).
    pl_color_primaries gamut = PL_COLOR_PRIM_BT_2020;
    int film_w() const { return width / scale; }
    int film_h() const { return height / scale; }
};

// Wrap a working texture as a libplacebo frame (BT.2020 / PQ, full range RGB).
pl_frame working_pl_frame(const WorkingFrame &w);

// The gamut a film's colours lie in: that of its colour space, or P3 for a
// BT.2020 film mastered on a P3 display (nearly every HDR film). BT.2020 when
// not known or unusual: colours are then pulled in more than needed, never clipped.
pl_color_primaries film_gamut(const pl_color_space &src);

// The mastering display's primaries as HDMI sends them: three points in any
// order, told apart by their place (CTA-861). Empty when they make no sense,
// e.g. all 0 for "not known".
pl_raw_primaries mastering_primaries(const pl_cie_xy (&points)[3], pl_cie_xy white);

} // namespace kestrel
