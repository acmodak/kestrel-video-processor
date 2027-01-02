// SPDX-License-Identifier: GPL-3.0-or-later
// Fullscreen window output (X11 + Vulkan), for sharing the screen with Kodi.
//
// - The window is shown while something plays and hidden when idle, so Kodi's
//   own screen comes back.
// - Frame-rate matching through XRandR (the screen's mode is switched to the
//   chosen refresh rate and restored afterwards).
// - Keys (keyboard, or CEC / IR remotes mapped to keys): play/pause, seek,
//   stop. Run under X11 without a compositor for clean frame pacing.
// The Vulkan Xlib surface needs the platform define before vulkan.h is first seen.
#define VK_USE_PLATFORM_XLIB_KHR
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/XKBlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#include <X11/keysym.h>
#include <X11/XF86keysym.h>
#include <vulkan/vulkan.h>

#include "core/log.hpp"
#include "io/sink.hpp"

#include <libplacebo/swapchain.h>

#include <cmath>

namespace kestrel {

class WindowSink final : public OutputSink {
public:
    explicit WindowSink(GpuContext &ctx) : ctx_(ctx) {}
    ~WindowSink() override
    {
        pl_swapchain_destroy(&sw_);
        if (surface_)
            vkDestroySurfaceKHR(ctx_.vk_instance(), surface_, nullptr);
        restore_mode();
        if (dpy_) {
            if (win_)
                XDestroyWindow(dpy_, win_);
            XCloseDisplay(dpy_);
        }
    }

    const char *name() const override { return "window"; }
    bool realtime() const override { return true; }

    // Step 1: window and Vulkan surface (before the device exists).
    bool prepare()
    {
        XInitThreads();
        dpy_ = XOpenDisplay(nullptr);
        if (!dpy_) {
            KLOGE("window", "cannot open the X display (is DISPLAY set?)");
            return false;
        }
        int scr = DefaultScreen(dpy_);
        Window root = RootWindow(dpy_, scr);
        cur_ = {DisplayWidth(dpy_, scr), DisplayHeight(dpy_, scr), 60.0};
        read_modes(root);

        XSetWindowAttributes a{};
        a.background_pixel = BlackPixel(dpy_, scr);
        a.event_mask = KeyPressMask | StructureNotifyMask | ExposureMask;
        win_ = XCreateWindow(dpy_, root, 0, 0, cur_.width, cur_.height, 0, CopyFromParent, InputOutput,
                             CopyFromParent, CWBackPixel | CWEventMask, &a);
        XStoreName(dpy_, win_, "Kestrel");
        XClassHint ch{const_cast<char *>("kestrel"), const_cast<char *>("Kestrel")};
        XSetClassHint(dpy_, win_, &ch);
        // Fullscreen (EWMH) and no cursor.
        Atom fs = XInternAtom(dpy_, "_NET_WM_STATE_FULLSCREEN", False);
        XChangeProperty(dpy_, win_, XInternAtom(dpy_, "_NET_WM_STATE", False), XA_ATOM, 32, PropModeReplace,
                        reinterpret_cast<unsigned char *>(&fs), 1);
        static char nodata[8] = {};
        Pixmap blank = XCreateBitmapFromData(dpy_, win_, nodata, 8, 8);
        XColor black{};
        Cursor none = XCreatePixmapCursor(dpy_, blank, blank, &black, &black, 0, 0);
        XDefineCursor(dpy_, win_, none);
        XFreePixmap(dpy_, blank);
        wm_delete_ = XInternAtom(dpy_, "WM_DELETE_WINDOW", False);
        XSetWMProtocols(dpy_, win_, &wm_delete_, 1);

        VkXlibSurfaceCreateInfoKHR ci{};
        ci.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
        ci.dpy = dpy_;
        ci.window = win_;
        if (vkCreateXlibSurfaceKHR(ctx_.vk_instance(), &ci, nullptr, &surface_) != VK_SUCCESS) {
            KLOGE("window", "vkCreateXlibSurfaceKHR failed");
            return false;
        }
        KLOGI("window", "screen %dx%d, %zu modes", cur_.width, cur_.height, modes_.size());
        return true;
    }

    VkSurfaceKHR surface() const { return surface_; }

    void set_queue_depth(int frames) override
    {
        if (frames == depth_)
            return;
        depth_ = frames;
        if (!sw_)
            return; // used when the swapchain is created
        KLOGI("window", "display queue: %d frames", depth_);
        pl_swapchain_destroy(&sw_);
        create_swapchain();
    }

    // Step 2: swapchain (after the device exists).
    bool finish()
    {
        if (!create_swapchain())
            return false;
        set_active(true);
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
            KLOGE("window", "cannot create the swapchain");
            return false;
        }
        pl_swapchain_colorspace_hint(sw_, &color_);
        return true;
    }

    std::vector<DisplayMode> modes() const override
    {
        std::vector<DisplayMode> out;
        for (auto &m : modes_)
            out.push_back(m.mode);
        return out;
    }
    DisplayMode mode() const override { return cur_; }

    bool set_mode(const DisplayMode &want) override
    {
        const XMode *best = nullptr;
        double err = 1e9;
        for (auto &m : modes_) {
            if (want.width && (m.mode.width != want.width || m.mode.height != want.height))
                continue;
            double e = std::fabs(m.mode.refresh - want.refresh);
            if (e < err) { err = e; best = &m; }
        }
        if (!best || err > 0.05) {
            if (!modes_.empty())
                KLOGW("window", "no %.3f Hz mode at %dx%d; keeping %.3f Hz", want.refresh, want.width,
                      want.height, cur_.refresh);
            return true;
        }
        if (best->id == cur_mode_)
            return true;
        Window root = DefaultRootWindow(dpy_);
        XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy_, root);
        XRRCrtcInfo *ci = XRRGetCrtcInfo(dpy_, res, crtc_);
        if (!orig_mode_)
            orig_mode_ = ci->mode;
        Status st = XRRSetCrtcConfig(dpy_, res, crtc_, CurrentTime, ci->x, ci->y, best->id, ci->rotation,
                                     ci->outputs, ci->noutput);
        XRRFreeCrtcInfo(ci);
        XRRFreeScreenResources(res);
        if (st != Success) {
            KLOGW("window", "XRandR could not switch to %.3f Hz", best->mode.refresh);
            return true;
        }
        cur_mode_ = best->id;
        cur_ = best->mode;
        KLOGI("window", "screen mode %dx%d @ %.3f Hz", cur_.width, cur_.height, cur_.refresh);
        return true;
    }

    void set_color(const pl_color_space &c) override
    {
        color_ = c;
        if (sw_)
            pl_swapchain_colorspace_hint(sw_, &color_);
    }

    void set_active(bool on) override
    {
        if (on == mapped_ || !dpy_)
            return;
        if (on) {
            XMapRaised(dpy_, win_);
            XSetInputFocus(dpy_, win_, RevertToParent, CurrentTime);
        } else {
            XUnmapWindow(dpy_, win_);
        }
        XFlush(dpy_);
        mapped_ = on;
    }

    bool begin(pl_frame *t) override
    {
        if (!sw_)
            return false;
        int w = cur_.width, h = cur_.height;
        pl_swapchain_resize(sw_, &w, &h);
        if (!pl_swapchain_start_frame(sw_, &frame_))
            return false;
        pl_frame_from_swapchain(t, &frame_);
        return true;
    }

    bool present() override
    {
        if (!pl_swapchain_submit_frame(sw_))
            return false;
        pl_swapchain_swap_buffers(sw_);
        pump_events();
        return true;
    }

    std::vector<std::string> take_actions() override
    {
        pump_events();
        std::vector<std::string> out;
        out.swap(actions_);
        return out;
    }

private:
    struct XMode {
        RRMode id;
        DisplayMode mode;
    };

    void read_modes(Window root)
    {
        XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy_, root);
        if (!res)
            return;
        RROutput primary = XRRGetOutputPrimary(dpy_, root);
        for (int i = 0; i < res->noutput && !crtc_; i++) {
            XRROutputInfo *oi = XRRGetOutputInfo(dpy_, res, res->outputs[i]);
            if (oi->connection == RR_Connected && oi->crtc && (!primary || res->outputs[i] == primary || i == 0)) {
                crtc_ = oi->crtc;
                for (int m = 0; m < oi->nmode; m++)
                    for (int k = 0; k < res->nmode; k++) {
                        const XRRModeInfo &mi = res->modes[k];
                        if (mi.id != oi->modes[m] || !mi.hTotal || !mi.vTotal)
                            continue;
                        double hz = double(mi.dotClock) / (double(mi.hTotal) * mi.vTotal);
                        modes_.push_back({mi.id, {int(mi.width), int(mi.height), hz}});
                    }
                XRRCrtcInfo *ci = XRRGetCrtcInfo(dpy_, res, crtc_);
                cur_mode_ = ci->mode;
                for (auto &m : modes_)
                    if (m.id == cur_mode_)
                        cur_ = m.mode;
                XRRFreeCrtcInfo(ci);
            }
            XRRFreeOutputInfo(oi);
        }
        XRRFreeScreenResources(res);
    }

    void restore_mode()
    {
        if (!dpy_ || !orig_mode_ || orig_mode_ == cur_mode_)
            return;
        Window root = DefaultRootWindow(dpy_);
        XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy_, root);
        XRRCrtcInfo *ci = XRRGetCrtcInfo(dpy_, res, crtc_);
        XRRSetCrtcConfig(dpy_, res, crtc_, CurrentTime, ci->x, ci->y, orig_mode_, ci->rotation, ci->outputs,
                         ci->noutput);
        XRRFreeCrtcInfo(ci);
        XRRFreeScreenResources(res);
        XFlush(dpy_);
    }

    void pump_events()
    {
        while (dpy_ && XPending(dpy_)) {
            XEvent ev;
            XNextEvent(dpy_, &ev);
            if (ev.type == ClientMessage && Atom(ev.xclient.data.l[0]) == wm_delete_) {
                actions_.push_back("stop");
            } else if (ev.type == KeyPress) {
                KeySym k = XkbKeycodeToKeysym(dpy_, ev.xkey.keycode, 0, 0);
                const char *a = action_for(k);
                if (a)
                    actions_.push_back(a);
            }
        }
    }

    static const char *action_for(KeySym k)
    {
        switch (k) {
        case XK_Return: return "key:ok";
        case XK_space: case XK_p: case XF86XK_AudioPlay: case XF86XK_AudioPause:
            return "pause";
        // Arrows, OK, Back and Menu drive the on-screen menu when it is open;
        // otherwise the engine turns them into seeking, pause and stop.
        case XK_Right: return "key:right";
        case XK_Left: return "key:left";
        case XK_Up: return "key:up";
        case XK_Down: return "key:down";
        case XK_KP_Enter: return "key:ok";
        case XK_Escape: case XK_BackSpace: case XF86XK_Back: return "key:back";
        case XK_m: case XK_Menu: case XF86XK_MenuKB: return "key:menu";
        case XK_i: case XF86XK_Option: return "key:info";
        case XK_F1: return "key:undo"; // in the menu
        case XK_F2: return "key:save";
        case XK_F3: return "key:profiles";
        case XK_F4: return "key:patterns";
        case XF86XK_AudioForward: return "seek:+10";
        case XF86XK_AudioRewind: return "seek:-10";
        case XK_Page_Up: case XF86XK_AudioNext: return "seek:+60";
        case XK_Page_Down: case XF86XK_AudioPrev: return "seek:-60";
        case XK_x: case XK_q: case XF86XK_AudioStop: return "stop";
        case XK_s: case XK_t: case XF86XK_Subtitle: return "subs:next";
        case XK_a: case XF86XK_AudioCycleTrack: return "audio:next";
        default: return nullptr;
        }
    }

    GpuContext &ctx_;
    Display *dpy_ = nullptr;
    Window win_ = 0;
    Atom wm_delete_ = 0;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    pl_swapchain sw_ = nullptr;
    int depth_ = 3;                     // display queue (swapchain depth)
    pl_swapchain_frame frame_{};
    pl_color_space color_{};
    DisplayMode cur_;
    std::vector<XMode> modes_;
    RRCrtc crtc_ = 0;
    RRMode cur_mode_ = 0, orig_mode_ = 0;
    bool mapped_ = false;
    std::vector<std::string> actions_;
};

std::vector<const char *> window_instance_extensions()
{
    return {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_XLIB_SURFACE_EXTENSION_NAME};
}

std::unique_ptr<OutputSink> prepare_window(GpuContext &ctx)
{
    auto w = std::make_unique<WindowSink>(ctx);
    if (!w->prepare())
        return nullptr;
    return w;
}

VkSurfaceKHR window_surface(OutputSink *w) { return static_cast<WindowSink *>(w)->surface(); }
bool finish_window(OutputSink *w) { return w && static_cast<WindowSink *>(w)->finish(); }

} // namespace kestrel
