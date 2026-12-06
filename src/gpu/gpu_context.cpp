// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/gpu_context.hpp"

#include "core/log.hpp"

namespace kestrel {

static void pl_log_cb(void *, enum pl_log_level lvl, const char *msg)
{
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
    pl_renderer_destroy(&rr_);
    pl_dispatch_destroy(&dp_);
    pl_vulkan_destroy(&vk_);
    pl_vk_inst_destroy(&inst_);
    pl_log_destroy(&log_);
}

bool GpuContext::create_instance(const std::vector<const char *> &extensions, bool debug)
{
    pl_log_params lp{};
    lp.log_cb = pl_log_cb;
    lp.log_level = debug ? PL_LOG_DEBUG : PL_LOG_WARN;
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

} // namespace kestrel
