// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/cpu_work.hpp"
#include "test.hpp"

#include <thread>

using namespace kestrel;

TEST(cpu_work_parses_libplacebo_lines)
{
    double ms = -1;
    CHECK(parse_cpu_work("Spent 0.216 ms generating shader LUT", &ms) == CpuWork::Lut);
    CHECK(ms > 0.2159 && ms < 0.2161);
    CHECK(parse_cpu_work("Spent 12.5 ms generating 3DLUT", &ms) == CpuWork::Lut);
    CHECK(parse_cpu_work("Spent 9.458 ms creating pipeline", &ms) == CpuWork::Shader);
    CHECK(ms > 9.45 && ms < 9.46);
    CHECK(parse_cpu_work("Spent 1001.309 ms creating pipeline (slow!)", &ms) == CpuWork::Shader);
    CHECK(ms > 1001 && ms < 1002);
    CHECK(parse_cpu_work("Spent 0.025 ms compiling shader", &ms) == CpuWork::Shader);
    CHECK(parse_cpu_work("Spent 3.000 ms translating GLSL to SPIR-V", &ms) == CpuWork::Shader);
    CHECK(parse_cpu_work("Spent 0.400 ms re-specializing shader", &ms) == CpuWork::Shader);
    // Not CPU work of interest, or not this message at all.
    CHECK(parse_cpu_work("Spent 772.331 ms on shader: polar upscaling", &ms) == CpuWork::None);
    CHECK(parse_cpu_work("Spent 0.5 ms allocating slab", &ms) == CpuWork::None);
    CHECK(parse_cpu_work("LUT invalidated, regenerating..", &ms) == CpuWork::None);
    CHECK(parse_cpu_work("Spent x ms compiling shader", &ms) == CpuWork::None);
    CHECK(parse_cpu_work(nullptr, &ms) == CpuWork::None);
}

TEST(cpu_work_tally_is_per_thread)
{
    take_cpu_work();
    note_cpu_work("Spent 2.0 ms generating shader LUT");
    note_cpu_work("Spent 1.0 ms generating shader LUT");
    note_cpu_work("Spent 5.0 ms creating pipeline");
    note_cpu_work("Vulkan device: x");
    std::thread other([] { note_cpu_work("Spent 100 ms compiling shader"); });
    other.join();
    CpuWorkTally t = take_cpu_work();
    CHECK(t.luts == 2 && t.lut_ms > 2.99 && t.lut_ms < 3.01);
    CHECK(t.shaders == 1 && t.shader_ms > 4.99 && t.shader_ms < 5.01);
    CpuWorkTally again = take_cpu_work();
    CHECK(again.luts == 0 && again.shaders == 0 && again.lut_ms == 0);
}
