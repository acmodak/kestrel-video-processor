// SPDX-License-Identifier: GPL-3.0-or-later
// Soft real-time: real-time priority for the few threads that keep time, and a
// CPU wake-up latency limit while the box is showing a picture.
//
// Only the threads with a deadline are raised (present loop, capture callback,
// audio writer); everything else (decoders, motion worker, control socket)
// stays at normal priority, so heavy work can never starve the system. A raised
// thread uses SCHED_RESET_ON_FORK, so threads it starts are normal again.
// Priorities stay below 50, where the kernel's interrupt threads run.
#pragma once

#include <string>

namespace kestrel {

enum class RtRole { Present, Capture, Audio };

// SCHED_FIFO priority for a role (present 40 > capture 35 > audio 30).
int rt_priority(RtRole role);
const char *rt_role_name(RtRole role);

// Global switch (kestreld --no-realtime turns it off). On by default.
void set_realtime_enabled(bool on);
bool realtime_enabled();

// Raise the calling thread to SCHED_FIFO at the role's priority and name it
// ("kestrel-present" ...). Returns false when switched off or not permitted
// (the service grants it with LimitRTPRIO); that is logged once, not an error.
bool make_thread_realtime(RtRole role);

// "fifo 40" or "normal" for the calling thread (logs, tests).
std::string thread_policy();

// Holds a CPU wake-up latency limit (PM QoS, /dev/cpu_dma_latency) while open,
// so the CPU does not sleep in deep idle states between frames. The limit ends
// when the hold is released or the process exits. The package's udev rule lets
// the kestrel group open the device.
class CpuLatencyHold {
public:
    explicit CpuLatencyHold(std::string path = "/dev/cpu_dma_latency") : path_(std::move(path)) {}
    ~CpuLatencyHold() { release(); }
    CpuLatencyHold(const CpuLatencyHold &) = delete;
    CpuLatencyHold &operator=(const CpuLatencyHold &) = delete;

    // Hold a limit of `us` microseconds (< 0 releases). Returns true when held.
    bool hold(int us);
    void release();
    bool held() const { return fd_ >= 0; }
    int value_us() const { return us_; }

private:
    std::string path_;
    int fd_ = -1;
    int us_ = -1;
    bool warned_ = false;
};

} // namespace kestrel
