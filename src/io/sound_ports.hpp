// SPDX-License-Identifier: GPL-3.0-or-later
// The HDMI ports sound can go to. An HDMI port carries sound only while it
// carries a picture, so a port that goes to a receiver alone is lit with a still
// one (audio.light_ports).
#pragma once
#include "gpu/gpu_context.hpp"
#include "io/display_choice.hpp"

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kestrel {

#ifdef KESTREL_WITH_ALSA
std::vector<SoundPort> list_sound_ports();
#else
inline std::vector<SoundPort> list_sound_ports() { return {}; }
#endif

// Its own thread at normal priority: looks every few seconds which ports there
// are, and lights the ones the picture does not use. Each gets a still
// picture and is then left alone (the display keeps showing the last one), so
// the picture's output is not disturbed.
class SoundPorts {
public:
    // `picture`: the display the picture is on (VK_NULL_HANDLE: no direct
    // display output, only list the ports).
    SoundPorts(GpuContext *ctx, VkDisplayKHR picture, std::string picture_name);
    ~SoundPorts();
    void set_light(bool on);

    struct State {
        std::vector<SoundPort> ports;
        std::vector<std::string> lit; // names of the displays lit for sound
        std::vector<std::string> screens; // every display connected to the card
    };
    State state() const;

private:
    struct Lit;
    void loop();
    void update_lit(bool want);

    GpuContext *ctx_;
    VkDisplayKHR picture_;
    std::string picture_name_;
    std::vector<std::string> screens_;
    std::vector<Lit> lit_; // the thread's own
    std::vector<VkDisplayKHR> refused_; // not tried again until unplugged or switched off and on
    mutable std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false, want_ = false;
    State state_;
    std::thread thread_;
};

} // namespace kestrel
