// SPDX-License-Identifier: GPL-3.0-or-later
// CPU work libplacebo does inside a call (building LUTs, compiling shaders,
// creating pipelines). libplacebo reports each as a log line "Spent X ms
// <operation>"; these are counted per thread so a step can say how much of
// its time went there and how much was waiting.
#pragma once

namespace kestrel {

enum class CpuWork { None, Lut, Shader };

struct CpuWorkTally {
    double lut_ms = 0, shader_ms = 0;
    int luts = 0, shaders = 0;
};

// Reads one libplacebo log message. Returns the kind (None for any other
// message) and its milliseconds.
CpuWork parse_cpu_work(const char *msg, double *ms);

// Adds a parsed message to the calling thread's tally.
void note_cpu_work(const char *msg);
// The calling thread's tally since the last take, then zeroed.
CpuWorkTally take_cpu_work();

} // namespace kestrel
