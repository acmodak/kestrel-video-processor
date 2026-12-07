// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/realtime.hpp"

#include "core/log.hpp"

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#ifndef SCHED_RESET_ON_FORK
#define SCHED_RESET_ON_FORK 0x40000000
#endif

namespace kestrel {

namespace {
std::atomic<bool> g_enabled{true};
std::atomic<bool> g_denied_logged{false};
} // namespace

int rt_priority(RtRole role)
{
    switch (role) {
    case RtRole::Present: return 40; // misses show as judder: highest
    case RtRole::Capture: return 35; // the card drops frames if the callback is late
    case RtRole::Audio: return 30;   // ALSA holds 100 ms, so it can wait longest
    }
    return 30;
}

const char *rt_role_name(RtRole role)
{
    switch (role) {
    case RtRole::Present: return "present";
    case RtRole::Capture: return "capture";
    case RtRole::Audio: return "audio";
    }
    return "?";
}

void set_realtime_enabled(bool on) { g_enabled = on; }
bool realtime_enabled() { return g_enabled; }

bool make_thread_realtime(RtRole role)
{
    const std::string name = std::string("kestrel-") + rt_role_name(role);
    pthread_setname_np(pthread_self(), name.substr(0, 15).c_str());
    if (!g_enabled)
        return false;
    sched_param p{};
    p.sched_priority = rt_priority(role);
    // pid 0 = the calling thread. Reset-on-fork: threads it starts (decoders,
    // library worker threads) begin at normal priority.
    if (sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &p) == 0) {
        KLOGI("realtime", "%s thread: real-time priority %d", rt_role_name(role), p.sched_priority);
        return true;
    }
    const int err = errno;
    if (!g_denied_logged.exchange(true)) {
        // Under systemd the unit grants it, so a refusal there is worth a warning;
        // run by hand (development) it is expected.
        const bool service = std::getenv("INVOCATION_ID") != nullptr;
        log_msg(service ? LogLevel::Warn : LogLevel::Info, "realtime",
                "no real-time priority (%s); timing threads run at normal priority%s", std::strerror(err),
                service ? " - check LimitRTPRIO in kestreld.service" : "");
    }
    return false;
}

std::string thread_policy()
{
    int pol = sched_getscheduler(0);
    if (pol < 0)
        return "unknown";
    pol &= ~SCHED_RESET_ON_FORK;
    if (pol == SCHED_FIFO || pol == SCHED_RR) {
        sched_param p{};
        sched_getparam(0, &p);
        return std::string(pol == SCHED_FIFO ? "fifo " : "rr ") + std::to_string(p.sched_priority);
    }
    return "normal";
}

bool CpuLatencyHold::hold(int us)
{
    if (us < 0) {
        release();
        return false;
    }
    if (fd_ >= 0 && us_ == us)
        return true;
    release();
    int fd = ::open(path_.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        if (!warned_) {
            warned_ = true;
            KLOGI("realtime", "cannot hold a CPU latency limit (%s: %s); deep CPU sleep stays allowed",
                  path_.c_str(), std::strerror(errno));
        }
        return false;
    }
    const int32_t v = us;
    if (::write(fd, &v, sizeof v) != ssize_t(sizeof v)) {
        KLOGI("realtime", "CPU latency limit not accepted: %s", std::strerror(errno));
        ::close(fd);
        return false;
    }
    fd_ = fd;
    us_ = us;
    KLOGD("realtime", "CPU wake-up latency limited to %d us", us);
    return true;
}

void CpuLatencyHold::release()
{
    if (fd_ >= 0) {
        ::close(fd_);
        KLOGD("realtime", "CPU latency limit released");
    }
    fd_ = -1;
    us_ = -1;
}

} // namespace kestrel
