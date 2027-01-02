// SPDX-License-Identifier: GPL-3.0-or-later
// Direct display output through VK_KHR_display: no X11/Wayland, no compositor.
// The GPU scans our swapchain straight out to HDMI, presented with FIFO so each
// present lands on exactly one refresh.
//
// Requirements on the box: no desktop session holding the display (the service
// runs on a console-only system), and the Nvidia proprietary driver (which
// supports VK_KHR_display on Linux).
#include "core/log.hpp"
#include "io/display_planes.hpp"
#include "io/sink.hpp"

#include <libplacebo/swapchain.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <dirent.h>
#include <string>
#include <thread>
#include <unistd.h>

namespace kestrel {

// Other programs with a display node (/dev/dri/cardN) open, as "name (pid)".
// The first to open one gets the display, and then Kestrel cannot draw on it.
// Only processes this user may look at are seen (enough for the kestrel user's
// own services, such as Kodi).
static std::string display_node_holders()
{
    std::string out;
    const pid_t self = getpid();
    DIR *proc = opendir("/proc");
    if (!proc)
        return out;
    while (dirent *p = readdir(proc)) {
        char *end = nullptr;
        const long pid = std::strtol(p->d_name, &end, 10);
        if (*end || pid <= 0 || pid == self)
            continue;
        const std::string fd_dir = std::string("/proc/") + p->d_name + "/fd";
        DIR *fds = opendir(fd_dir.c_str());
        if (!fds)
            continue;
        bool holds = false;
        while (dirent *f = readdir(fds)) {
            char target[256];
            const ssize_t n = readlink((fd_dir + "/" + f->d_name).c_str(), target, sizeof target - 1);
            if (n > 0) {
                target[n] = 0;
                if (std::strncmp(target, "/dev/dri/card", 13) == 0)
                    holds = true;
            }
        }
        closedir(fds);
        if (!holds)
            continue;
        char comm[64] = "?";
        if (FILE *c = std::fopen((std::string("/proc/") + p->d_name + "/comm").c_str(), "r")) {
            if (std::fgets(comm, sizeof comm, c))
                comm[std::strcspn(comm, "\n")] = 0;
            std::fclose(c);
        }
        out += (out.empty() ? "" : ", ") + std::string(comm) + " (" + p->d_name + ")";
    }
    closedir(proc);
    return out;
}

PlaneClaims &plane_claims()
{
    static PlaneClaims c;
    return c;
}

std::vector<ConnectedDisplay> displays_of(VkPhysicalDevice device)
{
    uint32_t n = 0;
    if (vkGetPhysicalDeviceDisplayPropertiesKHR(device, &n, nullptr) != VK_SUCCESS || n == 0)
        return {};
    std::vector<VkDisplayPropertiesKHR> props(n);
    vkGetPhysicalDeviceDisplayPropertiesKHR(device, &n, props.data());
    props.resize(n);
    std::vector<ConnectedDisplay> out;
    for (auto &p : props)
        out.push_back({device, p.display, p.displayName ? p.displayName : "(unnamed)"});
    return out;
}

std::vector<VkDisplayModePropertiesKHR> modes_of(VkPhysicalDevice device, VkDisplayKHR display)
{
    uint32_t n = 0;
    vkGetDisplayModePropertiesKHR(device, display, &n, nullptr);
    std::vector<VkDisplayModePropertiesKHR> modes(n);
    vkGetDisplayModePropertiesKHR(device, display, &n, modes.data());
    modes.resize(n);
    return modes;
}

VkSurfaceKHR make_display_surface(VkInstance inst, VkPhysicalDevice device, VkDisplayKHR display,
                                  const VkDisplayModePropertiesKHR &mode, DisplayMode *got)
{
    // The planes that can show this display and show no other.
    uint32_t np = 0;
    vkGetPhysicalDeviceDisplayPlanePropertiesKHR(device, &np, nullptr);
    std::vector<VkDisplayPlanePropertiesKHR> planes(np);
    vkGetPhysicalDeviceDisplayPlanePropertiesKHR(device, &np, planes.data());
    std::vector<uint32_t> usable;
    for (uint32_t i = 0; i < np; i++) {
        if (planes[i].currentDisplay != VK_NULL_HANDLE && planes[i].currentDisplay != display)
            continue;
        uint32_t nd = 0;
        vkGetDisplayPlaneSupportedDisplaysKHR(device, i, &nd, nullptr);
        std::vector<VkDisplayKHR> ds(nd);
        vkGetDisplayPlaneSupportedDisplaysKHR(device, i, &nd, ds.data());
        if (std::find(ds.begin(), ds.end(), display) != ds.end())
            usable.push_back(i);
    }
    const int plane = plane_claims().claim(uint64_t(display), usable);
    if (plane < 0)
        return VK_NULL_HANDLE;
    VkDisplaySurfaceCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR;
    ci.displayMode = mode.displayMode;
    ci.planeIndex = uint32_t(plane);
    ci.planeStackIndex = planes[size_t(plane)].currentStackIndex;
    ci.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    ci.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
    ci.globalAlpha = 1.0f;
    ci.imageExtent = mode.parameters.visibleRegion;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (vkCreateDisplayPlaneSurfaceKHR(inst, &ci, nullptr, &surface) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    *got = {int(ci.imageExtent.width), int(ci.imageExtent.height), mode.parameters.refreshRate / 1000.0};
    return surface;
}

class DisplaySink final : public OutputSink {
public:
    DisplaySink(GpuContext &ctx, int index, std::string wanted) : ctx_(ctx), index_(index), wanted_(std::move(wanted)) {}
    ~DisplaySink() override
    {
        drop_held();
        pl_swapchain_destroy(&sw_);
        destroy_surface();
        plane_claims().release(uint64_t(display_));
    }

    const char *name() const override { return "display"; }
    bool realtime() const override { return true; }
    std::vector<DisplayMode> modes() const override
    {
        std::vector<DisplayMode> out;
        for (auto &m : vk_modes_)
            out.push_back({int(m.parameters.visibleRegion.width), int(m.parameters.visibleRegion.height),
                           m.parameters.refreshRate / 1000.0});
        return out;
    }
    DisplayMode mode() const override { return cur_; }

    // Step 1 (before the device exists): find the display and its modes,
    // create a surface for the wanted mode.
    bool prepare(DisplayMode want)
    {
        VkInstance inst = ctx_.vk_instance();
        uint32_t ndev = 0;
        vkEnumeratePhysicalDevices(inst, &ndev, nullptr);
        std::vector<VkPhysicalDevice> devs(ndev);
        vkEnumeratePhysicalDevices(inst, &ndev, devs.data());
        std::vector<ConnectedDisplay> all;
        for (VkPhysicalDevice d : devs)
            for (auto &c : displays_of(d))
                all.push_back(c);
        std::vector<std::string> names;
        for (size_t i = 0; i < all.size(); i++) {
            names.push_back(all[i].name);
            KLOGI("display", "display output %zu: %s", i, all[i].name.c_str());
        }
        bool found = true;
        const int at = choose_display(names, wanted_, index_, &found);
        if (at < 0) {
            KLOGE("display", "no display %d found (is a desktop session holding it?)", index_);
            return false;
        }
        if (!found)
            KLOGW("display", "%s is not connected: the picture goes to %s", wanted_.c_str(), all[size_t(at)].name.c_str());
        phys_ = all[size_t(at)].device;
        display_ = all[size_t(at)].display;
        name_ = all[size_t(at)].name;
        KLOGI("display", "display %d: %s", at, name_.c_str());
        vk_modes_ = modes_of(phys_, display_);
        for (auto &m : vk_modes_)
            KLOGD("display", "mode %ux%u @ %.3f Hz", m.parameters.visibleRegion.width,
                  m.parameters.visibleRegion.height, m.parameters.refreshRate / 1000.0);
        return create_surface(want);
    }

    VkSurfaceKHR surface() const { return surface_; }
    VkPhysicalDevice physical_device() const { return phys_; }
    VkDisplayKHR handle() const { return display_; }
    const std::string &display() const { return name_; }

    // Step 2 (after the device exists).
    bool finish() { return create_swapchain(); }

    void set_queue_depth(int frames) override
    {
        if (frames == depth_)
            return;
        depth_ = frames;
        if (!sw_)
            return; // used when the swapchain is created
        KLOGI("display", "display queue: %d frames", depth_);
        drop_held();
        pl_swapchain_destroy(&sw_);
        create_swapchain();
    }

    bool set_mode(const DisplayMode &m) override
    {
        const VkDisplayModePropertiesKHR *best = pick(m);
        if (!best)
            return false;
        if (best->displayMode == mode_handle_)
            return true;
        KLOGI("display", "switching to %ux%u @ %.3f Hz", best->parameters.visibleRegion.width,
              best->parameters.visibleRegion.height, best->parameters.refreshRate / 1000.0);
        drop_held();
        pl_swapchain_destroy(&sw_);
        destroy_surface();
        if (!create_surface(m))
            return false;
        return create_swapchain();
    }

    void set_color(const pl_color_space &c) override
    {
        color_ = c;
        drop_held();
        if (sw_)
            pl_swapchain_colorspace_hint(sw_, &color_);
    }

    void wait_ready() override
    {
        if (!held_)
            held_ = start();
    }

    bool begin(pl_frame *t) override
    {
        if (!held_ && !start())
            return false;
        held_ = false;
        pl_frame_from_swapchain(t, &frame_);
        return true;
    }

    // Worked out, not measured: the buffer came free when a refresh began, and
    // the frames still queued (libplacebo asks for one buffer more than the
    // depth) go before this one.
    double shown_at() const override { return cur_.refresh > 0 ? acquired_ + depth_ / cur_.refresh : -1; }

    bool present() override
    {
        if (!pl_swapchain_submit_frame(sw_))
            return false;
        pl_swapchain_swap_buffers(sw_); // FIFO: waits for a free refresh slot
        return true;
    }

private:
    // Take the next buffer; waits until the screen lets go of one.
    bool start()
    {
        if (!sw_)
            return false;
        // After a failure, wait before trying again rather than retrying on
        // every pass of the present loop (which floods the log).
        const auto now = std::chrono::steady_clock::now();
        if (fails_ && now < retry_at_)
            std::this_thread::sleep_until(retry_at_);
        int w = cur_.width, h = cur_.height;
        pl_swapchain_resize(sw_, &w, &h);
        if (!pl_swapchain_start_frame(sw_, &frame_)) {
            failed_frame();
            return false;
        }
        if (fails_) {
            KLOGI("display", "drawing on the display again (after %d failed tries)", fails_);
            fails_ = 0;
        }
        acquired_ = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        return true;
    }

    // A buffer taken by wait_ready() and not drawn on (the signal went, a
    // setting changed): libplacebo's swapchain is locked until it is submitted,
    // so hand it back black before touching the swapchain.
    void drop_held()
    {
        if (!held_)
            return;
        held_ = false;
        const float black[4] = {0, 0, 0, 1};
        pl_tex_clear(ctx_.gpu(), frame_.fbo, black);
        present();
    }

    // The display refused a frame: most often another program holds it (the
    // first to open /dev/dri/cardN gets it). Said once, then every ~10 s.
    void failed_frame()
    {
        retry_at_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
        if (fails_++ % 40 != 0)
            return;
        const std::string who = display_node_holders();
        if (who.empty())
            KLOGW("display", "cannot draw on the display; retrying every 0.25 s");
        else
            KLOGW("display",
                  "cannot draw on the display: it is probably held by %s (the first program to open the "
                  "display gets it); retrying every 0.25 s",
                  who.c_str());
    }

    const VkDisplayModePropertiesKHR *pick(const DisplayMode &m) const
    {
        const VkDisplayModePropertiesKHR *best = nullptr;
        double best_err = 1e9;
        for (auto &vm : vk_modes_) {
            const auto &r = vm.parameters.visibleRegion;
            double hz = vm.parameters.refreshRate / 1000.0;
            double err = (m.width && int(r.width) != m.width ? 1e6 : 0) +
                         (m.height && int(r.height) != m.height ? 1e6 : 0) +
                         (m.refresh > 0 ? std::fabs(hz - m.refresh) * 100 : -hz);
            if (err < best_err) {
                best_err = err;
                best = &vm;
            }
        }
        return best;
    }

    bool create_surface(const DisplayMode &want)
    {
        const VkDisplayModePropertiesKHR *mode = pick(want);
        if (!mode) {
            KLOGE("display", "the display offers no modes");
            return false;
        }
        surface_ = make_display_surface(ctx_.vk_instance(), phys_, display_, *mode, &cur_);
        if (!surface_) {
            KLOGE("display", "no display plane available");
            return false;
        }
        mode_handle_ = mode->displayMode;
        KLOGI("display", "output %dx%d @ %.3f Hz", cur_.width, cur_.height, cur_.refresh);
        return true;
    }

    bool create_swapchain()
    {
        pl_vulkan_swapchain_params p{};
        p.surface = surface_;
        p.present_mode = VK_PRESENT_MODE_FIFO_KHR;
        p.swapchain_depth = depth_;
        sw_ = pl_vulkan_create_swapchain(ctx_.vk(), &p);
        if (!sw_) {
            KLOGE("display", "cannot create the swapchain");
            return false;
        }
        pl_swapchain_colorspace_hint(sw_, &color_);
        return true;
    }

    void destroy_surface()
    {
        if (surface_) {
            vkDestroySurfaceKHR(ctx_.vk_instance(), surface_, nullptr);
            surface_ = VK_NULL_HANDLE;
        }
    }

    GpuContext &ctx_;
    int index_;
    std::string wanted_, name_;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDisplayKHR display_ = VK_NULL_HANDLE;
    VkDisplayModeKHR mode_handle_ = VK_NULL_HANDLE;
    std::vector<VkDisplayModePropertiesKHR> vk_modes_;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    pl_swapchain sw_ = nullptr;
    int depth_ = 3;                     // display queue (swapchain depth)
    pl_swapchain_frame frame_{};
    bool held_ = false;    // frame_ was taken by wait_ready() and waits for begin()
    double acquired_ = 0;  // when frame_ was taken (steady clock, s)
    int fails_ = 0; // frames refused in a row
    std::chrono::steady_clock::time_point retry_at_{};
    pl_color_space color_{};
    DisplayMode cur_;
};

std::vector<const char *> display_instance_extensions()
{
    return {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_DISPLAY_EXTENSION_NAME};
}

std::unique_ptr<OutputSink> prepare_display(GpuContext &ctx, int index, const std::string &name, DisplayMode want)
{
    auto d = std::make_unique<DisplaySink>(ctx, index, name);
    if (!d->prepare(want))
        return nullptr;
    return d;
}

VkSurfaceKHR display_surface(OutputSink *d) { return static_cast<DisplaySink *>(d)->surface(); }
VkPhysicalDevice display_device(OutputSink *d) { return static_cast<DisplaySink *>(d)->physical_device(); }
VkDisplayKHR display_handle(OutputSink *d) { return static_cast<DisplaySink *>(d)->handle(); }
const std::string &display_name(OutputSink *d) { return static_cast<DisplaySink *>(d)->display(); }
bool finish_display(OutputSink *d) { return d && static_cast<DisplaySink *>(d)->finish(); }

} // namespace kestrel
