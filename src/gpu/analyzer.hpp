// SPDX-License-Identifier: GPL-3.0-or-later
// Small copies of each working frame for measurement and motion estimation.
#pragma once

#include "analysis/frame_stats.hpp"
#include "gpu/gpu_context.hpp"
#include "interp/flow.hpp"

namespace kestrel {

class Analyzer {
public:
    explicit Analyzer(GpuContext &ctx) : ctx_(ctx) {}
    ~Analyzer();

    // Downscaled PQ copy for statistics (histogram, bars, subtitles).
    bool measure_image(const WorkingFrame &f, int w, int h, AnalysisImage &out);
    // A larger PQ copy for the web UI's picture (its own texture, so the
    // measurement and motion copies keep theirs).
    bool preview_image(const WorkingFrame &f, int w, int h, AnalysisImage &out);
    // Downscaled RGB (planar) copy for motion estimation.
    bool flow_image(const WorkingFrame &f, int w, int h, FlowImage &out);

private:
    bool render_small(const WorkingFrame &f, int w, int h, std::vector<float> &rgba, pl_tex *tex = nullptr);
    GpuContext &ctx_;
    pl_tex small_ = nullptr;
    pl_tex preview_ = nullptr;
};

} // namespace kestrel
