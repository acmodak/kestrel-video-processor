// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/log.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>

namespace kestrel {

static std::atomic<int> g_level{static_cast<int>(LogLevel::Info)};
static std::mutex g_mutex;

void set_log_level(LogLevel lvl) { g_level = static_cast<int>(lvl); }
LogLevel log_level() { return static_cast<LogLevel>(g_level.load()); }

void log_msg(LogLevel lvl, const char *module, const char *fmt, ...)
{
    if (static_cast<int>(lvl) < g_level.load())
        return;
    static const char *names[] = {"debug", "info", "warn", "error"};
    using clk = std::chrono::steady_clock;
    static const auto t0 = clk::now();
    double t = std::chrono::duration<double>(clk::now() - t0).count();

    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    std::lock_guard<std::mutex> lk(g_mutex);
    fprintf(stderr, "[%9.3f] %-5s %-9s %s\n", t, names[static_cast<int>(lvl)], module, buf);
}

} // namespace kestrel
