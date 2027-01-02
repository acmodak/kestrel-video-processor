// SPDX-License-Identifier: GPL-3.0-or-later
// Vulkan side of direct display output, shared by the picture's output and the
// ports lit for sound. Implemented in display_vk.cpp.
#pragma once
#include "gpu/gpu_context.hpp"
#include "io/display_choice.hpp"
#include "io/sink.hpp"

#include <string>
#include <vector>

namespace kestrel {

struct ConnectedDisplay {
    VkPhysicalDevice device = VK_NULL_HANDLE;
    VkDisplayKHR display = VK_NULL_HANDLE;
    std::string name;
};

PlaneClaims &plane_claims();
std::vector<ConnectedDisplay> displays_of(VkPhysicalDevice device);
std::vector<VkDisplayModePropertiesKHR> modes_of(VkPhysicalDevice device, VkDisplayKHR display);
// Claims a plane for the display and makes a surface in that mode.
VkSurfaceKHR make_display_surface(VkInstance inst, VkPhysicalDevice device, VkDisplayKHR display,
                                  const VkDisplayModePropertiesKHR &mode, DisplayMode *got);
// The picture's display, once prepared.
VkDisplayKHR display_handle(OutputSink *display);
const std::string &display_name(OutputSink *display);

} // namespace kestrel
