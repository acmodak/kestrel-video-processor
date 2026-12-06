// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdarg>
#include <string>

namespace kestrel {

enum class LogLevel { Debug = 0, Info, Warn, Error };

void set_log_level(LogLevel lvl);
LogLevel log_level();
void log_msg(LogLevel lvl, const char *module, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#define KLOGD(mod, ...) ::kestrel::log_msg(::kestrel::LogLevel::Debug, mod, __VA_ARGS__)
#define KLOGI(mod, ...) ::kestrel::log_msg(::kestrel::LogLevel::Info, mod, __VA_ARGS__)
#define KLOGW(mod, ...) ::kestrel::log_msg(::kestrel::LogLevel::Warn, mod, __VA_ARGS__)
#define KLOGE(mod, ...) ::kestrel::log_msg(::kestrel::LogLevel::Error, mod, __VA_ARGS__)

} // namespace kestrel
