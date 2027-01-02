// SPDX-License-Identifier: GPL-3.0-or-later
// Where finished frames go: the display (paced by its refresh) or a file.
#pragma once

#include "gpu/gpu_context.hpp"

#include <memory>
#include <string>
#include <vector>

namespace kestrel {

struct DisplayMode {
    int width = 0, height = 0;
    double refresh = 0;
};

class OutputSink {
public:
    virtual ~OutputSink() = default;
    virtual const char *name() const = 0;
    // True when present() waits for the display (the engine then follows its clock).
    virtual bool realtime() const = 0;
    virtual std::vector<DisplayMode> modes() const { return {}; }
    virtual DisplayMode mode() const = 0;
    // Switch resolution / refresh (frame-rate matching). Cheap if unchanged.
    virtual bool set_mode(const DisplayMode &m) = 0;
    // Colour space the display should be told about (HDR10 or SDR).
    virtual void set_color(const pl_color_space &c) = 0;
    // Acquire the next target. `target.color` describes what the sink expects.
    virtual bool begin(pl_frame *target) = 0;
    // Wait until begin() would not have to: a display hands over a free buffer
    // only when a refresh comes round. For choosing the picture after that wait
    // instead of before it (game mode). begin() must follow soon.
    virtual void wait_ready() {}
    // When the last frame presented comes on screen (steady clock, s); < 0: not known.
    virtual double shown_at() const { return -1; }
    // Submit; for displays this returns after the frame was queued for scan-out.
    virtual bool present() = 0;
    // Frames the display queue may hold (rendered ahead of their refresh).
    // Displays rebuild their swapchain when it changes; files ignore it.
    virtual void set_queue_depth(int frames) { (void)frames; }
    // Show / hide (windowed output: hide when idle so Kodi's screen returns).
    virtual void set_active(bool) {}
    // User actions from the output (keys / remote): "pause", "stop", "seek:+10" ...
    virtual std::vector<std::string> take_actions() { return {}; }
};

std::unique_ptr<OutputSink> make_y4m_sink(GpuContext &ctx, const std::string &path, DisplayMode m);
std::unique_ptr<OutputSink> make_null_sink(GpuContext &ctx, DisplayMode m, bool paced = false);

// Direct display output (VK_KHR_display, no window system). Two steps because
// the Vulkan device must be created for the display's surface.
std::unique_ptr<OutputSink> prepare_display(GpuContext &ctx, int display_index, const std::string &display_name,
                                            DisplayMode want);
VkSurfaceKHR display_surface(OutputSink *display);
VkPhysicalDevice display_device(OutputSink *display);
bool finish_display(OutputSink *display);
// Instance extensions needed for direct display output.
std::vector<const char *> display_instance_extensions();

#ifdef KESTREL_WITH_X11
// Fullscreen X11 window (shares the screen with Kodi). Same two-step setup.
std::vector<const char *> window_instance_extensions();
std::unique_ptr<OutputSink> prepare_window(GpuContext &ctx);
VkSurfaceKHR window_surface(OutputSink *window);
bool finish_window(OutputSink *window);
#endif

} // namespace kestrel
