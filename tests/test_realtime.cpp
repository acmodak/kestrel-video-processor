// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/log.hpp"
#include "core/realtime.hpp"
#include "test.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <thread>
#include <unistd.h>

using namespace kestrel;

TEST(realtime_priorities_ordered_below_irq_threads)
{
    CHECK(rt_priority(RtRole::Present) > rt_priority(RtRole::Capture));
    CHECK(rt_priority(RtRole::Capture) > rt_priority(RtRole::Audio));
    CHECK(rt_priority(RtRole::Audio) > 0);
    // Kernel interrupt threads run at 50; the unit's LimitRTPRIO is 49.
    CHECK(rt_priority(RtRole::Present) < 50);
}

TEST(realtime_switched_off_leaves_thread_normal)
{
    set_log_quiet_for_tests(true);
    set_realtime_enabled(false);
    std::string pol;
    bool ok = true;
    std::thread t([&] {
        ok = make_thread_realtime(RtRole::Present);
        pol = thread_policy();
    });
    t.join();
    set_realtime_enabled(true);
    set_log_quiet_for_tests(false);
    CHECK(!ok);
    CHECK(pol == "normal");
}

TEST(realtime_threads_started_from_raised_thread_are_normal)
{
    // Needs permission (root or RLIMIT_RTPRIO); without it, check the refusal is clean.
    set_log_quiet_for_tests(true);
    bool raised = false;
    std::string mine, child;
    std::thread t([&] {
        raised = make_thread_realtime(RtRole::Audio);
        mine = thread_policy();
        std::thread c([&] { child = thread_policy(); });
        c.join();
    });
    t.join();
    set_log_quiet_for_tests(false);
    if (raised) {
        CHECK(mine == "fifo " + std::to_string(rt_priority(RtRole::Audio)));
        CHECK(child == "normal"); // SCHED_RESET_ON_FORK
    } else {
        CHECK(mine == "normal");
        CHECK(child == "normal");
    }
}

TEST(cpu_latency_hold_writes_and_releases)
{
    set_log_quiet_for_tests(true);
    char path[] = "/tmp/kestrel_cpu_latency_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    {
        CpuLatencyHold h(path);
        CHECK(h.hold(50));
        CHECK(h.held() && h.value_us() == 50);
        CHECK(h.hold(50)); // same value: kept
        int32_t v = -1;
        std::ifstream f(path, std::ios::binary);
        f.read(reinterpret_cast<char *>(&v), sizeof v);
        CHECK(v == 50);
        CHECK(!h.hold(-1)); // negative releases
        CHECK(!h.held());
    }
    CpuLatencyHold missing("/nonexistent/cpu_dma_latency");
    CHECK(!missing.hold(50));
    CHECK(!missing.held());
    std::remove(path);
    set_log_quiet_for_tests(false);
}
