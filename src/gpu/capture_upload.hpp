// SPDX-License-Identifier: GPL-3.0-or-later
// Captured frames to the GPU without unpacking them on the CPU: the card's
// packed frame is copied as it is into memory the GPU can read, and a small
// shader takes it apart there. At 4K60 that leaves one plain copy (22 MB) for
// the CPU instead of unpacking to 33 MB and copying that.
#pragma once

#include "io/capture_unpack.hpp"

#include <libplacebo/dispatch.h>
#include <libplacebo/renderer.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

namespace kestrel {

// One packed frame: in a buffer shared with the GPU, or in plain memory when
// none is free (the first frames, or a queue that is running full).
struct RawFrame {
    RawLayout layout = RawLayout::V210;
    int w = 0, h = 0;
    size_t stride = 0;
    pl_buf buf = nullptr;
    std::vector<uint8_t> mem;
    uint8_t *data() { return buf ? buf->data : mem.data(); }
    size_t bytes() const { return stride * size_t(h); }
};

// Threads: take() and give() from any; the rest only from the thread that owns
// the GPU (the engine's present thread).
class CaptureUpload {
public:
    // Memory for a frame of f.stride x f.h bytes, to be filled by the caller.
    void take(RawFrame &f);
    // Back again: the frame was used, or dropped.
    void give(RawFrame &f);

    // Upload and take apart: sets out's planes (Y + CbCr, or RGB), 16-bit, the
    // same values the CPU versions give. False: this GPU can't.
    bool run(pl_gpu gpu, RawFrame &f, pl_frame *out);

    // Frees everything on the GPU. `drop` lets go of frames that wait in the
    // caller's queue. take() goes on with plain memory.
    template <class Drop> void close(pl_gpu gpu, Drop drop)
    {
        {
            std::lock_guard<std::mutex> lk(m_);
            closed_ = true;
        }
        for (int i = 0; i < 200; i++) { // at most a second: a callback filling one
            drop();
            std::unique_lock<std::mutex> lk(m_);
            if (cv_.wait_for(lk, std::chrono::milliseconds(5), [&] { return out_ == 0; }))
                break;
        }
        destroy(gpu);
    }

private:
    void service(pl_gpu gpu, size_t bytes);
    bool pass(pl_gpu gpu, int part, int w, int h, int comps, pl_tex *dst);
    void destroy(pl_gpu gpu);

    std::mutex m_;
    std::condition_variable cv_;
    std::vector<pl_buf> free_, busy_; // ready to fill; used, the GPU may still read
    std::vector<std::vector<uint8_t>> spare_; // plain memory, kept (22 MB each)
    size_t size_ = 0;                 // of each buffer
    int out_ = 0;                     // buffers held by frames
    bool closed_ = false, no_buffers_ = false;

    pl_dispatch dp_ = nullptr;
    pl_tex raw_ = nullptr, a_ = nullptr, b_ = nullptr;
};

} // namespace kestrel
