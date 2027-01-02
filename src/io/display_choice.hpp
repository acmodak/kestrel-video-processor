// SPDX-License-Identifier: GPL-3.0-or-later
// Which connected display shows the picture, and which display plane each port
// uses. No Vulkan calls here.
#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace kestrel {

// The display whose name contains `wanted` (any case), else number `index`.
// -1: none. `found` says whether the name was there (true for an empty one).
int choose_display(const std::vector<std::string> &names, const std::string &wanted, int index, bool *found);

// "HDMI 2" on sound card "NVidia" -> "hdmi:CARD=NVidia,DEV=2"; "" when the ALSA
// device is not an HDMI port.
std::string hdmi_device(const std::string &card, const std::string &pcm_id);

// The other way round, with or without more arguments: false when `device` is
// not such a name.
bool parse_hdmi_device(const std::string &device, std::string *card, unsigned *number);

// A plane belongs to one display at a time. The picture's output gives its
// surface back for a moment at every mode switch: without this, a port lit for
// sound could take its plane then.
class PlaneClaims {
public:
    // A plane out of `usable` for `display`: the one it had, else the first that
    // no other display claimed. -1: none.
    int claim(uint64_t display, const std::vector<uint32_t> &usable);
    void release(uint64_t display);

private:
    std::mutex m_;
    std::map<uint64_t, uint32_t> planes_;
};

} // namespace kestrel
