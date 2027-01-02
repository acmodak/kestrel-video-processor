// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/display_choice.hpp"

#include <algorithm>
#include <cctype>

namespace kestrel {

static std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

int choose_display(const std::vector<std::string> &names, const std::string &wanted, int index, bool *found)
{
    *found = true;
    if (!wanted.empty()) {
        for (size_t i = 0; i < names.size(); i++)
            if (names[i] == wanted)
                return int(i);
        for (size_t i = 0; i < names.size(); i++)
            if (lower(names[i]).find(lower(wanted)) != std::string::npos)
                return int(i);
        *found = false;
    }
    return index >= 0 && index < int(names.size()) ? index : -1;
}

std::string socket_of(const std::string &name)
{
    const size_t a = name.rfind('(');
    return a != std::string::npos && name.back() == ')' ? name.substr(a + 1, name.size() - a - 2) : "";
}

std::string sound_device(const std::vector<SoundPort> &ports, const std::string &screen, const std::string &device)
{
    const SoundPort *one = nullptr;
    if (!screen.empty())
        for (auto &p : ports)
            if (p.screen == screen) {
                if (one || p.device == device)
                    return device;
                one = &p;
            }
    return one ? one->device : device;
}

std::string hdmi_device(const std::string &card, const std::string &pcm_id)
{
    if (card.empty() || pcm_id.size() < 6 || pcm_id.compare(0, 5, "HDMI ") != 0 ||
        !std::all_of(pcm_id.begin() + 5, pcm_id.end(), [](unsigned char c) { return std::isdigit(c); }))
        return "";
    return "hdmi:CARD=" + card + ",DEV=" + pcm_id.substr(5);
}

bool parse_hdmi_device(const std::string &device, std::string *card, unsigned *number)
{
    if (device.rfind("hdmi:", 0) != 0)
        return false;
    card->clear();
    *number = 0;
    for (size_t at = 5; at < device.size();) {
        const size_t end = std::min(device.find(',', at), device.size());
        const std::string arg = device.substr(at, end - at);
        if (arg.rfind("CARD=", 0) == 0)
            *card = arg.substr(5);
        else if (arg.rfind("DEV=", 0) == 0 && arg.size() > 4 && arg.size() < 7 &&
                 std::all_of(arg.begin() + 4, arg.end(), [](unsigned char c) { return std::isdigit(c); }))
            *number = unsigned(std::stoi(arg.substr(4)));
        at = end + 1;
    }
    return !card->empty();
}

int PlaneClaims::claim(uint64_t display, const std::vector<uint32_t> &usable)
{
    std::lock_guard<std::mutex> lk(m_);
    if (auto it = planes_.find(display); it != planes_.end()) {
        if (std::find(usable.begin(), usable.end(), it->second) != usable.end())
            return int(it->second);
        planes_.erase(it);
    }
    for (uint32_t p : usable)
        if (std::none_of(planes_.begin(), planes_.end(), [&](auto &c) { return c.second == p; })) {
            planes_[display] = p;
            return int(p);
        }
    return -1;
}

void PlaneClaims::release(uint64_t display)
{
    std::lock_guard<std::mutex> lk(m_);
    planes_.erase(display);
}

} // namespace kestrel
