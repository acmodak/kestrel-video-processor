// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/log.hpp"

#include <sys/stat.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>

namespace kestrel {

namespace {

constexpr size_t kRingSize = 2000;
constexpr double kRepeatWindow = 5.0; // seconds
// Per module: bursts of up to 200 lines, then 50 a second; the rest is
// dropped and counted, so a runaway message cannot flood the journal.
constexpr double kBurst = 200, kRate = 50;

std::atomic<int> g_level{static_cast<int>(LogLevel::Info)};
std::mutex g_mutex;

// Everything below is guarded by g_mutex.
std::deque<LogEntry> g_ring;
uint64_t g_seq = 0;

struct Bucket {
    double tokens = kBurst, at = 0;
    long dropped = 0;
};
std::map<std::string, Bucket> g_buckets;

struct Repeat {
    LogLevel level = LogLevel::Info;
    std::string module, message;
    double first = 0; // when it was printed
    int count = 0;    // held back since
    bool valid = false;
} g_last;

bool detect_journal()
{
    // systemd: JOURNAL_STREAM=<device>:<inode> of the stream it connected.
    const char *js = std::getenv("JOURNAL_STREAM");
    if (!js || !*js)
        return false;
    unsigned long long dev = 0, ino = 0;
    if (std::sscanf(js, "%llu:%llu", &dev, &ino) != 2)
        return false;
    struct stat st{};
    if (fstat(2, &st) != 0)
        return false;
    return (unsigned long long)st.st_dev == dev && (unsigned long long)st.st_ino == ino;
}

int g_journal = -1; // -1: not detected yet
bool g_quiet = false; // tests: keep lines in the ring only

double now_epoch()
{
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

// Print and keep one line (lock held).
void emit(LogLevel lvl, const std::string &module, const std::string &msg, double t)
{
    if (g_journal < 0)
        g_journal = detect_journal() ? 1 : 0;
    if (!g_quiet) {
        const std::string line = format_log_line(lvl, module.c_str(), msg, t, g_journal == 1);
        std::fprintf(stderr, "%s\n", line.c_str());
    }
    LogEntry e;
    e.seq = ++g_seq;
    e.time = t;
    e.level = lvl;
    e.module = module;
    e.message = msg;
    g_ring.push_back(std::move(e));
    while (g_ring.size() > kRingSize)
        g_ring.pop_front();
}

void flush_repeats(double t)
{
    if (g_last.valid && g_last.count > 0) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "(last message repeated %d more time%s)", g_last.count,
                      g_last.count == 1 ? "" : "s");
        emit(g_last.level, g_last.module, buf, t);
    }
    g_last.count = 0;
}

} // namespace

void set_log_level(LogLevel lvl) { g_level = static_cast<int>(lvl); }
LogLevel log_level() { return static_cast<LogLevel>(g_level.load()); }

LogLevel parse_log_level(const std::string &n)
{
    return n == "debug" ? LogLevel::Debug : n == "warn" ? LogLevel::Warn : n == "error" ? LogLevel::Error : LogLevel::Info;
}

const char *log_level_name(LogLevel lvl)
{
    static const char *names[] = {"debug", "info", "warn", "error"};
    return names[static_cast<int>(lvl)];
}

std::string format_log_line(LogLevel lvl, const char *module, const std::string &msg, double time, bool journal)
{
    char head[64];
    if (journal) {
        static const int prio[] = {7, 6, 4, 3}; // sd-daemon: debug, info, warning, err
        std::snprintf(head, sizeof head, "<%d>", prio[static_cast<int>(lvl)]);
    } else {
        const time_t s = time_t(time);
        struct tm tm{};
        localtime_r(&s, &tm);
        const int ms = int((time - double(s)) * 1000.0);
        std::snprintf(head, sizeof head, "%02d:%02d:%02d.%03d ", tm.tm_hour, tm.tm_min, tm.tm_sec,
                      ms < 0 ? 0 : ms > 999 ? 999 : ms);
    }
    char mid[48];
    std::snprintf(mid, sizeof mid, "%-5s %-9s ", log_level_name(lvl), module ? module : "");
    return std::string(head) + mid + msg;
}

void set_log_journal(bool on)
{
    std::lock_guard<std::mutex> lk(g_mutex);
    g_journal = on ? 1 : 0;
}

void log_msgv(LogLevel lvl, const char *module, const char *fmt, va_list ap)
{
    if (static_cast<int>(lvl) < g_level.load())
        return;
    char buf[2048];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    // One line per message: fold any newlines (e.g. from library messages).
    std::string msg(buf);
    while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r'))
        msg.pop_back();
    for (char &c : msg)
        if (c == '\n' || c == '\r')
            c = ' ';
    const std::string mod = module ? module : "";
    const double t = now_epoch();

    std::lock_guard<std::mutex> lk(g_mutex);
    if (g_last.valid && g_last.level == lvl && g_last.module == mod && g_last.message == msg &&
        t - g_last.first < kRepeatWindow) {
        g_last.count++;
        return;
    }
    Bucket &b = g_buckets[mod];
    if (b.at > 0)
        b.tokens = std::min(kBurst, b.tokens + (t - b.at) * kRate);
    b.at = t;
    if (b.tokens < 1) {
        b.dropped++;
        return;
    }
    b.tokens -= 1;
    flush_repeats(t);
    if (b.dropped > 0) {
        char note[96];
        std::snprintf(note, sizeof note, "(%ld lines dropped: more than %d a second)", b.dropped, int(kRate));
        emit(LogLevel::Warn, mod, note, t);
        b.dropped = 0;
    }
    emit(lvl, mod, msg, t);
    g_last.level = lvl;
    g_last.module = mod;
    g_last.message = msg;
    g_last.first = t;
    g_last.count = 0;
    g_last.valid = true;
}

void log_msg(LogLevel lvl, const char *module, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_msgv(lvl, module, fmt, ap);
    va_end(ap);
}

std::vector<LogEntry> recent_log(uint64_t after, size_t max)
{
    std::lock_guard<std::mutex> lk(g_mutex);
    std::vector<LogEntry> out;
    for (const auto &e : g_ring)
        if (e.seq > after)
            out.push_back(e);
    if (out.size() > max)
        out.erase(out.begin(), out.end() - std::ptrdiff_t(max));
    return out;
}

uint64_t last_log_seq()
{
    std::lock_guard<std::mutex> lk(g_mutex);
    return g_seq;
}

void flush_log()
{
    std::lock_guard<std::mutex> lk(g_mutex);
    flush_repeats(now_epoch());
    std::fflush(stderr);
}

void set_log_quiet_for_tests(bool quiet)
{
    std::lock_guard<std::mutex> lk(g_mutex);
    g_quiet = quiet;
}

void reset_log_for_tests()
{
    std::lock_guard<std::mutex> lk(g_mutex);
    g_ring.clear();
    g_last = Repeat{};
    g_buckets.clear();
}

} // namespace kestrel
