// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/log.hpp"
#include "test.hpp"

#include <string>

using namespace kestrel;

namespace {
// Run a test at a known level and restore the old one.
struct LevelScope {
    LogLevel old = log_level();
    explicit LevelScope(LogLevel l) { set_log_level(l); reset_log_for_tests(); set_log_quiet_for_tests(true); }
    ~LevelScope() { set_log_level(old); reset_log_for_tests(); set_log_quiet_for_tests(false); }
};
} // namespace

TEST(log_line_formats)
{
    // In the journal: priority marker, no time (the journal adds it).
    CHECK(format_log_line(LogLevel::Error, "flow", "bad", 0, true) == "<3>error flow      bad");
    CHECK(format_log_line(LogLevel::Warn, "flow", "x", 0, true).rfind("<4>warn ", 0) == 0);
    CHECK(format_log_line(LogLevel::Info, "engine", "x", 0, true).rfind("<6>info ", 0) == 0);
    CHECK(format_log_line(LogLevel::Debug, "engine", "x", 0, true).rfind("<7>debug", 0) == 0);
    // Elsewhere: local time to the millisecond first.
    std::string l = format_log_line(LogLevel::Info, "engine", "hello", 1765100000.25, false);
    CHECK(l.size() > 13 && l[2] == ':' && l[5] == ':' && l[8] == '.');
    CHECK(l.find(" info  engine    hello") != std::string::npos);
}

TEST(log_levels_parse_and_filter)
{
    CHECK(parse_log_level("debug") == LogLevel::Debug);
    CHECK(parse_log_level("warn") == LogLevel::Warn);
    CHECK(parse_log_level("error") == LogLevel::Error);
    CHECK(parse_log_level("nonsense") == LogLevel::Info);
    LevelScope ls(LogLevel::Warn);
    const uint64_t before = last_log_seq();
    KLOGI("test", "hidden");
    KLOGW("test", "shown");
    auto r = recent_log(before);
    CHECK(r.size() == 1);
    if (r.size() == 1) {
        CHECK(r[0].message == "shown");
        CHECK(r[0].level == LogLevel::Warn);
        CHECK(r[0].module == "test");
        CHECK(r[0].time > 1.6e9); // wall clock
    }
}

TEST(log_ring_returns_lines_after_a_seq)
{
    LevelScope ls(LogLevel::Debug);
    const uint64_t s0 = last_log_seq();
    for (int i = 0; i < 5; i++)
        KLOGD("test", "line %d", i);
    CHECK(recent_log(s0).size() == 5);
    auto tail = recent_log(s0 + 3);
    CHECK(tail.size() == 2);
    if (tail.size() == 2)
        CHECK(tail[1].message == "line 4");
    auto two = recent_log(s0, 2); // newest two
    CHECK(two.size() == 2 && two[0].message == "line 3");
}

TEST(log_repeats_are_folded)
{
    LevelScope ls(LogLevel::Debug);
    const uint64_t s0 = last_log_seq();
    for (int i = 0; i < 50; i++)
        KLOGW("ffmpeg", "corrupt packet");
    KLOGI("engine", "something else");
    auto r = recent_log(s0);
    CHECK(r.size() == 3);
    if (r.size() == 3) {
        CHECK(r[0].message == "corrupt packet");
        CHECK(r[1].message == "(last message repeated 49 more times)");
        CHECK(r[1].module == "ffmpeg" && r[1].level == LogLevel::Warn);
        CHECK(r[2].message == "something else");
    }
}

TEST(log_messages_stay_on_one_line)
{
    LevelScope ls(LogLevel::Debug);
    const uint64_t s0 = last_log_seq();
    KLOGI("test", "first\nsecond\n");
    auto r = recent_log(s0);
    CHECK(r.size() == 1 && r[0].message == "first second");
}

TEST(log_floods_are_capped_per_module)
{
    LevelScope ls(LogLevel::Debug);
    const uint64_t s0 = last_log_seq();
    for (int i = 0; i < 1000; i++)
        KLOGD("noisy", "different line %d", i); // not repeats: the rate limit applies
    KLOGI("calm", "still heard");
    auto r = recent_log(s0, 2000);
    size_t noisy = 0;
    for (auto &e : r)
        noisy += e.module == "noisy";
    CHECK(noisy >= 200 && noisy < 260); // the burst, plus what refilled meanwhile
    CHECK(r.back().module == "calm");   // other modules are not held back
    // Once it may log again, the count of dropped lines comes first.
    reset_log_for_tests();
}
