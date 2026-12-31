// SPDX-License-Identifier: GPL-3.0-or-later
// Captured frames taken apart on the GPU against the CPU version: every bit.
#include "gpu/capture_upload.hpp"
#include "gpu/gpu_context.hpp"
#include "test.hpp"

#include <cstring>
#include <random>

using namespace kestrel;

static GpuContext *gpu_context()
{
    static GpuContext *ctx = [] {
        auto *c = new GpuContext; // kept for the whole run
        return c->create_instance({}) && c->create_device() ? c : nullptr;
    }();
    return ctx;
}

// Component c of a plane texture, as 16-bit values.
static std::vector<uint16_t> read(pl_gpu gpu, pl_tex t, int comps, int c)
{
    pl_tex_params p{};
    p.w = t->params.w;
    p.h = t->params.h;
    p.format = pl_find_fmt(gpu, PL_FMT_UNORM, comps, 16, 16, pl_fmt_caps(PL_FMT_CAP_BLITTABLE | PL_FMT_CAP_HOST_READABLE));
    p.blit_dst = p.host_readable = true;
    std::vector<uint16_t> all(size_t(p.w) * p.h * comps), out(size_t(p.w) * p.h);
    pl_tex host = p.format ? pl_tex_create(gpu, &p) : nullptr;
    CHECK(host != nullptr);
    if (!host)
        return out;
    pl_tex_blit_params b{};
    b.src = t;
    b.dst = host;
    pl_tex_blit(gpu, &b);
    CHECK(tex_download(gpu, host, all.data()));
    pl_tex_destroy(gpu, &host);
    for (size_t i = 0; i < out.size(); i++)
        out[i] = all[i * comps + c];
    return out;
}

TEST(capture_unpack_widths_that_leave_a_part_group)
{
    // 1280 = 213 groups of 6 and 2 pixels: the last ones used to stay empty.
    std::vector<uint8_t> raw(3456, 0xFF);
    std::vector<uint16_t> pl[3];
    unpack_v210(raw.data(), 1280, 1, raw.size(), pl);
    CHECK(pl[0][1279] == 0xFFC0 && pl[1][639] == 0xFFC0 && pl[2][639] == 0xFFC0);
}

TEST(capture_upload_matches_the_cpu)
{
    GpuContext *ctx = gpu_context();
    CHECK(ctx != nullptr);
    if (!ctx)
        return;
    pl_gpu gpu = ctx->gpu();
    CaptureUpload up;
    std::mt19937 rnd(5);
    const struct { RawLayout l; int w, h; } cases[] = {
        {RawLayout::V210, 384, 216}, {RawLayout::V210, 384, 216}, {RawLayout::V210, 384, 216},
        {RawLayout::R12L, 384, 216}, {RawLayout::V210, 1280, 20}, {RawLayout::V210, 4096, 8},
        {RawLayout::R12L, 1920, 12}, {RawLayout::V210, 7680, 6},  {RawLayout::R12L, 7680, 6},
        {RawLayout::V210, 384, 216}, {RawLayout::R12L, 3840, 16}, {RawLayout::V210, 3840, 16},
    };
    bool shared = false;
    for (const auto &c : cases) {
        RawFrame f;
        f.layout = c.l;
        f.w = c.w;
        f.h = c.h;
        // Rows as the SDK lays them out: v210 in blocks of 48 pixels, 128 bytes.
        f.stride = c.l == RawLayout::V210 ? size_t((c.w + 47) / 48) * 128 : size_t(c.w) * 36 / 8;
        up.take(f);
        shared |= f.buf != nullptr;
        for (size_t i = 0; i < f.bytes(); i += 4) {
            const uint32_t v = rnd();
            std::memcpy(f.data() + i, &v, 4);
        }
        std::vector<uint16_t> want[3];
        (c.l == RawLayout::V210 ? unpack_v210 : unpack_r12l)(f.data(), c.w, c.h, f.stride, want);
        pl_frame out{};
        CHECK(up.run(gpu, f, &out));
        up.give(f);
        if (c.l == RawLayout::V210) {
            CHECK(out.num_planes == 2);
            CHECK(read(gpu, out.planes[0].texture, 1, 0) == want[0]);
            CHECK(read(gpu, out.planes[1].texture, 2, 0) == want[1]);
            CHECK(read(gpu, out.planes[1].texture, 2, 1) == want[2]);
        } else {
            CHECK(out.num_planes == 1);
            for (int k = 0; k < 3; k++)
                CHECK(read(gpu, out.planes[0].texture, 4, k) == want[k]);
        }
    }
    CHECK(shared); // buffers the GPU reads itself were used, not only plain memory
    // Closing waits for a frame still held, and take() goes on in plain memory.
    RawFrame held;
    held.w = 384;
    held.h = 216;
    held.stride = 1024;
    up.take(held);
    CHECK(held.buf != nullptr);
    up.close(gpu, [&] { up.give(held); });
    up.take(held);
    CHECK(held.buf == nullptr && held.mem.size() == held.bytes());
    up.give(held);
}
