// SPDX-License-Identifier: GPL-3.0-or-later
// The HDMI ports sound can go to. An HDMI port carries sound only while it
// carries a picture, so a port that goes to a receiver alone is lit with a black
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

struct SoundPort {
    std::string device; // ALSA name, for audio.device
    std::string screen; // what is connected, as it names itself ("": nothing active)
};

#ifdef KESTREL_WITH_ALSA
std::vector<SoundPort> list_sound_ports();
#else
inline std::vector<SoundPort> list_sound_ports() { return {}; }
#endif

// Its own thread at normal priority: looks every few seconds which ports there
// are, and lights the ones the picture does not use. Each gets a few black
// frames and is then left alone (the display keeps showing the last one), so
// the picture's output is not disturbed.
class SoundPorts {
public:
    // `picture`: the display the picture is on (VK_NULL_HANDLE: no direct
    // display output, only list the ports).
    SoundPorts(GpuContext *ctx, VkDisplayKHR picture);
    ~SoundPorts();
    void set_light(bool on);

    struct State {
        std::vector<SoundPort> ports;
        std::vector<std::string> lit; // names of the displays lit for sound
    };
    State state() const;

private:
    struct Lit;
    void loop();
    void update_lit(bool want);

    GpuContext *ctx_;
    VkDisplayKHR picture_;
    std::vector<Lit> lit_; // the thread's own
    std::vector<VkDisplayKHR> refused_; // not tried again until unplugged or switched off and on
    mutable std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false, want_ = false;
    State state_;
    std::thread thread_;
};

} // namespace kestrel
