// SPDX-License-Identifier: GPL-3.0-or-later
// Logging: one line per message on stderr, kept in memory for the web UI.
//
// Under systemd (stderr connected to the journal) each line starts with the
// journal's priority marker (<3> error, <4> warning, <6> info, <7> debug), so
// `journalctl -u kestreld -p warning` shows only problems, and the journal adds
// the time. Elsewhere each line starts with the local time.
//
// The same message repeated within a few seconds is printed once, then
// "(repeated N times)" when something else is logged or the window ends.
// Each module may log bursts of 200 lines, then 50 a second; beyond that
// lines are dropped and counted ("(N lines dropped …)"), so a runaway message
// cannot flood the journal.
//
// The last lines (those passing the level filter) are kept in a ring for the
// control socket's "log" command and the web UI's Logs page.
#pragma once
#include <cstdarg>
#include <cstdint>
#include <string>
#include <vector>

namespace kestrel {

enum class LogLevel { Debug = 0, Info, Warn, Error };

void set_log_level(LogLevel lvl);
LogLevel log_level();
// "debug" | "info" | "warn" | "error" (anything else: info).
LogLevel parse_log_level(const std::string &name);
const char *log_level_name(LogLevel lvl);

void log_msg(LogLevel lvl, const char *module, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
void log_msgv(LogLevel lvl, const char *module, const char *fmt, va_list ap);

struct LogEntry {
    uint64_t seq = 0;   // increases by one per kept line, from 1
    double time = 0;    // seconds since the Unix epoch
    LogLevel level = LogLevel::Info;
    std::string module, message;
};

// Kept lines after `after_seq`, oldest first, at most `max` (the newest ones).
std::vector<LogEntry> recent_log(uint64_t after_seq, size_t max = 500);
uint64_t last_log_seq();

// One output line, without the newline. journal: priority marker and no time.
std::string format_log_line(LogLevel lvl, const char *module, const std::string &msg, double time,
                            bool journal);

// Whether stderr goes to the journal (systemd sets JOURNAL_STREAM to its
// device:inode). Detected once at start; tests can force it.
void set_log_journal(bool on);

// Print any pending "(repeated N times)" now (e.g. at exit).
void flush_log();

// For tests: forget the ring, the repeat and rate state; keep lines off stderr.
void reset_log_for_tests();
void set_log_quiet_for_tests(bool quiet);

#define KLOGD(mod, ...) ::kestrel::log_msg(::kestrel::LogLevel::Debug, mod, __VA_ARGS__)
#define KLOGI(mod, ...) ::kestrel::log_msg(::kestrel::LogLevel::Info, mod, __VA_ARGS__)
#define KLOGW(mod, ...) ::kestrel::log_msg(::kestrel::LogLevel::Warn, mod, __VA_ARGS__)
#define KLOGE(mod, ...) ::kestrel::log_msg(::kestrel::LogLevel::Error, mod, __VA_ARGS__)

} // namespace kestrel
