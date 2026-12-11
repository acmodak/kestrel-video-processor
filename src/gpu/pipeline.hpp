// SPDX-License-Identifier: GPL-3.0-or-later
// The GPU picture path:
//   source frame -> working format (BT.2020 / PQ, RGBA16F)        [make_working]
//   working A,B -> synthesised frame at t                          [Synthesizer]
//   working -> tone map + scale + 3D LUT into the output space     [render]
//           -> residual warp (NLS / keystone) + masks              [WarpPass]
#pragma once

#include "analysis/peak_tracker.hpp"
#include "core/settings.hpp"
#include "geometry/placement.hpp"
#include "geometry/warp_map.hpp"
#include "gpu/gpu_context.hpp"
#include "gpu/warp_pass.hpp"

#include <libplacebo/shaders/lut.h>

#include <memory>
#include <vector>

namespace kestrel {

class Pipeline {
public:
    explicit Pipeline(GpuContext &ctx);
    ~Pipeline();

    // Apply settings (filters, curve, LUT, output space). Cheap if unchanged.
    void configure(const Settings &s);

    // Convert a decoded/captured frame into the working format.
    bool make_working(const pl_frame &src, WorkingFrame &out);

    // Final render into `target`. `target.color` must already describe the output.
    bool render(const WorkingFrame &src, bool source_is_hdr, const ToneDecision &d,
                const Placement &p, const pl_frame &target);
    // CPU ms the last render() spent on the warp/overlay pass (0 when it had none).
    double last_post_ms() const { return last_post_ms_; }

    // The output colour space the settings ask for.
    pl_color_space output_color() const { return out_color_; }

    // The luminance curve in use, sampled at `in_nits` (for the UI). Thread-safe.
    // scene_target_nits: the tracker's scene target (0 = none).
    static std::vector<float> sample_curve(const Settings &s, float target_peak_nits, float scene_target_nits,
                                           const std::vector<float> &in_nits);

    // Calibration patch: fg inside rect (x, y, w, h fractions), bg elsewhere,
    // as code values of the output signal (0..1), nothing else applied.
    bool render_patch(const pl_frame &target, const float fg[3], const float bg[3], const float rect[4],
                      bool apply_lut);

    // Draw only the geometry alignment pattern (no picture), e.g. while idle.
    bool render_pattern(const Placement &p, const pl_frame &target);

    // Subtitle image for the frames that follow (empty: none).
    void set_subtitles(const SubImage &img);
    void set_osd(const SubImage &img);
    bool needs_post(const Placement &p) const;

    // Rebuild the warp map (call when placement or geometry changes).
    void update_warp(const Placement &p, const GeometrySettings &g, int out_w, int out_h);

private:
    static pl_hook_res look_hook(void *priv, const pl_hook_params *params);

    pl_frame inter_frame(const pl_frame &target_in) const;
    bool warp_to_target(const pl_frame &target_in, const Placement &p);

    GpuContext &ctx_;
    Settings s_;
    bool configured_ = false;
    pl_color_space out_color_{};
    const pl_filter_config *upscaler_ = nullptr, *downscaler_ = nullptr;
    const pl_tone_map_function *curve_ = nullptr;
    pl_custom_lut *lut_ = nullptr;
    std::string lut_path_;
    std::unique_ptr<WarpPass> warp_;
    pl_tex inter_ = nullptr, final_ = nullptr, patch_tex_ = nullptr;
    double last_post_ms_ = 0;
    // Look controls as a colour hook after tone and gamut mapping; only handed
    // to the renderer while a control is off zero (else bit-identical output).
    pl_hook look_hook_{};
    const pl_hook *look_hooks_[1] = {&look_hook_};
};

} // namespace kestrel
