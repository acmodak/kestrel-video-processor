// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/gpu_context.hpp"

#include "core/cpu_work.hpp"
#include "core/log.hpp"

#include <cmath>

namespace kestrel {

static void pl_log_cb(void *, enum pl_log_level lvl, const char *msg)
{
    // CPU work libplacebo did on this thread (LUTs, shader builds): counted
    // so the render step can say where its time went.
    if (lvl == PL_LOG_DEBUG || lvl == PL_LOG_INFO)
        note_cpu_work(msg);
    switch (lvl) {
    case PL_LOG_FATAL:
    case PL_LOG_ERR: KLOGE("placebo", "%s", msg); break;
    case PL_LOG_WARN: KLOGW("placebo", "%s", msg); break;
    case PL_LOG_INFO: KLOGD("placebo", "%s", msg); break;
    default: break;
    }
}

GpuContext::~GpuContext()
{
    if (gpu())
        for (auto &stage : timers_)
            for (pl_timer &t : stage)
                pl_timer_destroy(gpu(), &t);
    pl_renderer_destroy(&rr_);
    pl_dispatch_destroy(&dp_);
    shader_cache_.save();
    pl_vulkan_destroy(&vk_);
    pl_vk_inst_destroy(&inst_);
    pl_log_destroy(&log_);
}

bool GpuContext::create_instance(const std::vector<const char *> &extensions, bool debug)
{
    pl_log_params lp{};
    lp.log_cb = pl_log_cb;
    // Debug level always: libplacebo reports its CPU work ("Spent X ms ...")
    // there. Debug lines themselves are not printed (see pl_log_cb).
    lp.log_level = PL_LOG_DEBUG;
    log_ = pl_log_create(PL_API_VER, &lp);
    pl_vk_inst_params ip{};
    ip.debug = debug;
    ip.extensions = extensions.data();
    ip.num_extensions = int(extensions.size());
    inst_ = pl_vk_inst_create(log_, &ip);
    if (!inst_) {
        KLOGE("gpu", "failed to create the Vulkan instance");
        return false;
    }
    return true;
}

bool GpuContext::create_device(VkSurfaceKHR surface, bool allow_software, const std::string &name,
                               VkPhysicalDevice device)
{
    if (!inst_ && !create_instance({}))
        return false;
    pl_vulkan_params vp = pl_vulkan_default_params;
    vp.instance = inst_->instance;
    vp.get_proc_addr = inst_->get_proc_addr;
    vp.surface = surface;
    vp.device = device;
    vp.device_name = name.empty() ? nullptr : name.c_str();
    vp.allow_software = allow_software;
    vk_ = pl_vulkan_create(log_, &vp);
    if (!vk_) {
        KLOGE("gpu", "no usable Vulkan device");
        return false;
    }
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(vk_->phys_device, &props);
    device_name_ = props.deviceName;
    KLOGI("gpu", "Vulkan device: %s", device_name_.c_str());

    shader_cache_.open(log_, gpu(), ShaderCache::default_dir());
    dp_ = pl_dispatch_create(log_, gpu());
    rr_ = pl_renderer_create(log_, gpu());

    const auto tex_caps = PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_LINEAR | PL_FMT_CAP_RENDERABLE;
    fmt_working_ = pl_find_fmt(gpu(), PL_FMT_FLOAT, 4, 16, 16, pl_fmt_caps(tex_caps | PL_FMT_CAP_STORABLE));
    fmt_readback_ = pl_find_fmt(gpu(), PL_FMT_FLOAT, 4, 32, 32,
                                pl_fmt_caps(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_HOST_READABLE));
    fmt_flow_ = pl_find_fmt(gpu(), PL_FMT_FLOAT, 2, 32, 32,
                            pl_fmt_caps(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_LINEAR));
    flow_linear_ = fmt_flow_ != nullptr;
    if (!fmt_flow_)
        fmt_flow_ = pl_find_fmt(gpu(), PL_FMT_FLOAT, 2, 32, 32, PL_FMT_CAP_SAMPLEABLE);
    // The occlusion mask is one value per pixel: half the bytes of a motion
    // texture. Filtered like the motion when it can be.
    fmt_mask_ = pl_find_fmt(gpu(), PL_FMT_FLOAT, 1, 32, 32,
                            pl_fmt_caps(PL_FMT_CAP_SAMPLEABLE | (flow_linear_ ? PL_FMT_CAP_LINEAR : 0)));
    if (!fmt_mask_)
        fmt_mask_ = fmt_flow_;
    if (!fmt_working_ || !fmt_readback_ || !fmt_flow_) {
        KLOGE("gpu", "required texture formats are missing (rgba16f storable, rgba32f, rg32f)");
        return false;
    }
    return true;
}

pl_tex GpuContext::create_tex(int w, int h, pl_fmt fmt, bool storable, bool readable,
                              bool writable) const
{
    pl_tex_params p = tex_desc(w, h, fmt, bool(fmt->caps & PL_FMT_CAP_RENDERABLE), storable,
                               writable, readable);
    return pl_tex_create(gpu(), &p);
}

pl_frame working_pl_frame(const WorkingFrame &w)
{
    pl_frame f{};
    f.num_planes = 1;
    f.planes[0].texture = w.tex;
    f.planes[0].components = 3; // alpha is unused
    f.planes[0].component_mapping[0] = 0;
    f.planes[0].component_mapping[1] = 1;
    f.planes[0].component_mapping[2] = 2;
    f.repr = pl_color_repr_rgb;
    f.repr.alpha = PL_ALPHA_UNKNOWN;
    f.color.primaries = PL_COLOR_PRIM_BT_2020;
    f.color.transfer = PL_COLOR_TRC_PQ;
    f.crop = {0, 0, float(w.width), float(w.height)};
    return f;
}

pl_color_primaries film_gamut(const pl_color_space &src)
{
    pl_color_space c = src;
    pl_color_space_infer(&c); // no colour space given: what libplacebo takes it for
    switch (c.primaries) {
    case PL_COLOR_PRIM_BT_601_525:
    case PL_COLOR_PRIM_BT_601_625:
    case PL_COLOR_PRIM_BT_709:
    case PL_COLOR_PRIM_DISPLAY_P3:
        return c.primaries;
    case PL_COLOR_PRIM_BT_2020:
        break;
    default:
        return PL_COLOR_PRIM_BT_2020;
    }
    // Close is enough (the metadata is rounded), and the exact values are used:
    // a hair outside the display's P3 would count as needing gamut mapping.
    const pl_raw_primaries &m = c.hdr.prim, &p3 = *pl_raw_primaries_get(PL_COLOR_PRIM_DISPLAY_P3);
    auto near = [](const pl_cie_xy &a, const pl_cie_xy &b) {
        return std::fabs(a.x - b.x) < 0.005f && std::fabs(a.y - b.y) < 0.005f;
    };
    const bool is_p3 = near(m.red, p3.red) && near(m.green, p3.green) && near(m.blue, p3.blue) &&
                       near(m.white, p3.white);
    return is_p3 ? PL_COLOR_PRIM_DISPLAY_P3 : PL_COLOR_PRIM_BT_2020;
}

pl_raw_primaries mastering_primaries(const pl_cie_xy (&points)[3], pl_cie_xy white)
{
    auto ok = [](const pl_cie_xy &p) { return p.x > 0 && p.y > 0 && p.x + p.y <= 1.0f; };
    int red = 0, green = 0;
    for (int i = 0; i < 3; ++i) {
        if (!ok(points[i]))
            return {};
        if (points[i].x > points[red].x)
            red = i;
        if (points[i].y > points[green].y)
            green = i;
    }
    if (red == green || !ok(white))
        return {};
    return {points[red], points[green], points[3 - red - green], white};
}

} // namespace kestrel

namespace kestrel {

const char *gpu_stage_name(GpuStage s)
{
    switch (s) {
    case GpuStage::Upload: return "upload";
    case GpuStage::Upscale: return "upscale";
    case GpuStage::Measure: return "measure";
    case GpuStage::Synth: return "synth";
    case GpuStage::Render: return "render";
    case GpuStage::Warp: return "warp";
    default: return "?";
    }
}

static void count_pass(void *priv, const pl_render_info *info)
{
    // `last` is the pass's most recent measured run (usually an earlier frame's):
    // fine for averages.
    if (info && info->pass)
        *static_cast<uint64_t *>(priv) += info->pass->last;
}

void GpuContext::end_frame()
{
    // Lets the dispatch free passes that have not been used for a while.
    if (dp_)
        pl_dispatch_reset_frame(dp_);
}

void GpuContext::time_render(pl_render_params &params, GpuStage s)
{
    params.info_callback = count_pass;
    params.info_priv = &stage_ns_[int(s)];
}

pl_timer GpuContext::timer(GpuStage s, int slot)
{
    if (!gpu() || slot < 0 || slot >= kTimerSlots)
        return nullptr;
    pl_timer &t = timers_[int(s)][slot];
    if (!t)
        t = pl_timer_create(gpu()); // NULL without timer support: then nothing is timed
    return t;
}

uint64_t GpuContext::take_gpu_ns(GpuStage s)
{
    if (gpu())
        for (pl_timer t : timers_[int(s)])
            if (t)
                for (uint64_t ns; (ns = pl_timer_query(gpu(), t)) != 0;)
                    stage_ns_[int(s)] += ns;
    uint64_t v = stage_ns_[int(s)];
    stage_ns_[int(s)] = 0;
    return v;
}

} // namespace kestrel
