// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/cpu_work.hpp"

#include <cstdlib>
#include <cstring>

namespace kestrel {

CpuWork parse_cpu_work(const char *msg, double *ms)
{
    static const char kPrefix[] = "Spent ";
    if (!msg || std::strncmp(msg, kPrefix, sizeof kPrefix - 1) != 0)
        return CpuWork::None;
    const char *p = msg + sizeof kPrefix - 1;
    char *end = nullptr;
    const double v = std::strtod(p, &end);
    if (end == p || std::strncmp(end, " ms ", 4) != 0)
        return CpuWork::None;
    const char *op = end + 4;
    CpuWork kind = CpuWork::None;
    // "generating shader LUT", "generating 3DLUT", "generating LUT", "generating inverse LUT"
    if (std::strncmp(op, "generating ", 11) == 0 && std::strstr(op, "LUT"))
        kind = CpuWork::Lut;
    // "compiling shader", "translating GLSL to SPIR-V", "creating pipeline", "re-specializing shader"
    else if (std::strncmp(op, "compiling shader", 16) == 0 || std::strncmp(op, "translating GLSL", 16) == 0 ||
             std::strncmp(op, "creating pipeline", 17) == 0 || std::strncmp(op, "re-specializing shader", 22) == 0)
        kind = CpuWork::Shader;
    if (kind != CpuWork::None && ms)
        *ms = v;
    return kind;
}

static thread_local CpuWorkTally t_tally;

void note_cpu_work(const char *msg)
{
    double ms = 0;
    switch (parse_cpu_work(msg, &ms)) {
    case CpuWork::Lut:
        t_tally.lut_ms += ms;
        t_tally.luts++;
        break;
    case CpuWork::Shader:
        t_tally.shader_ms += ms;
        t_tally.shaders++;
        break;
    case CpuWork::None:
        break;
    }
}

CpuWorkTally take_cpu_work()
{
    CpuWorkTally t = t_tally;
    t_tally = {};
    return t;
}

} // namespace kestrel
