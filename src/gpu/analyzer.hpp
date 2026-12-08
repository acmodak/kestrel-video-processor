// SPDX-License-Identifier: GPL-3.0-or-later
// Small copies of each working frame for measurement and motion estimation.
//
// The copies are made on the GPU and read back without blocking: start_*()
// queues the downscale and a download into a host-mapped buffer and returns at
// once; ready() polls; take() collects the pixels (waiting only if the GPU is
// not done yet). A blocking download would wait for everything queued before
// it, including the frames already rendered for the display.
#pragma once

#include "analysis/frame_stats.hpp"
#include "gpu/gpu_context.hpp"
#include "interp/flow.hpp"

#include <vector>

namespace kestrel {

class Analyzer;

// A small copy on its way from the GPU. Move-only; dropping it returns the
// buffer to the analyzer (safe while the GPU still writes it: libplacebo
// orders the next use after this one). Must not outlive its Analyzer.
class Readback {
public:
    Readback() = default;
    Readback(Readback &&o) noexcept { *this = std::move(o); }
    Readback &operator=(Readback &&o) noexcept;
    Readback(const Readback &) = delete;
    Readback &operator=(const Readback &) = delete;
    ~Readback() { reset(); }

    void reset();
    bool pending() const { return buf_ != nullptr; }
    int width() const { return w_; }
    int height() const { return h_; }

private:
    friend class Analyzer;
    Analyzer *owner_ = nullptr;
    pl_buf buf_ = nullptr;
    int w_ = 0, h_ = 0;
};

class Analyzer {
public:
    explicit Analyzer(GpuContext &ctx) : ctx_(ctx) {}
    ~Analyzer();

    // Downscaled PQ copy (RGBA float, area-averaged) of the working frame:
    // for statistics (histogram, bars, subtitles), for motion estimation and
    // for the web UI's picture. Each kind has its own texture, so their sizes
    // never fight. false: nothing was started (`out` is left empty).
    enum class Kind { Measure, Flow, Preview };
    bool start(Kind kind, const WorkingFrame &f, int w, int h, Readback &out);
    // The copy has arrived (never blocks). An empty Readback is "ready".
    bool ready(const Readback &r) const;
    // Collects the pixels (w * h * 4 floats), waiting for the GPU if needed, and
    // releases the buffer. false: nothing pending or the GPU failed.
    bool take(Readback &r, std::vector<float> &rgba);

    // RGBA float pixels to the planar RGB the motion estimators take.
    static void flow_from_rgba(const std::vector<float> &rgba, int w, int h, FlowImage &out);

private:
    friend class Readback;
    void release(pl_buf buf);
    pl_buf get_buf(size_t size);

    GpuContext &ctx_;
    pl_tex tex_[3] = {};          // per Kind
    std::vector<pl_buf> free_;    // returned buffers, reused by size
};

} // namespace kestrel
