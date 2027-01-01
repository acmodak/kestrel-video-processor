// SPDX-License-Identifier: GPL-3.0-or-later
// The GPU picture path:
//   source frame -> working format (BT.2020 / PQ, RGBA16F)        [make_working]
//           (twice the size when AI upscaling is on: AiUpscaler)
//   working A,B -> synthesised frame at t                          [Synthesizer]
//   working -> tone map + scale + 3D LUT into the output space     [render]
//           -> residual warp (NLS / keystone) + masks              [WarpPass]
// With a comparison, a second picture is rendered the same way and the two
// are joined at a vertical line before the warp (so geometry, subtitles and
// the menu sit on top of both halves).
#pragma once

#include "analysis/peak_tracker.hpp"
#include "core/settings.hpp"
#include "geometry/placement.hpp"
#include "geometry/warp_map.hpp"
#include "gpu/ai_upscaler.hpp"
#include "gpu/gpu_context.hpp"
#include "gpu/warp_pass.hpp"

#include <libplacebo/shaders/lut.h>

#include <memory>
#include <vector>

namespace kestrel {

class Pipeline;

// Side-by-side comparison for one render: on the left the normal picture, on
// the right `b_src` rendered by `b` (another pipeline with other
// settings, or this one for a different frame).
struct CompareView {
    const Pipeline *b = nullptr;
    const WorkingFrame *b_src = nullptr;
    bool unprocessed = false; // HDR10 output: B keeps the film's own levels
    bool whole = false; // the whole picture in each half; else one picture, cut
    float split = 0.5f; // cut: across the picture area (placement dst), 0..1
    bool line = true;
};

class Pipeline {
public:
    explicit Pipeline(GpuContext &ctx);
    ~Pipeline();

    // Apply settings (filters, curve, LUT, output space). Cheap if unchanged.
    void configure(const Settings &s);

    // What AI upscaling needs to know about the film and the output; call before configure().
    void set_ai_context(const AiContext &c) { ai_context_ = c; }
    void ai_set_held(bool held) { ai_.set_held(held); }
    void ai_settle() { ai_.settle(); }
    nlohmann::json ai_status() const { return ai_.status(); }

    // Convert a decoded/captured frame into the working format, enlarged by
    // the AI upscaler when that is on (out.scale = 2).
    bool make_working(const pl_frame &src, WorkingFrame &out);
    // Resize a working frame to `scale` with the normal scalers: the frames
    // already waiting when AI upscaling goes on or off, so that all have one size.
    bool rescale_working(WorkingFrame &w, int scale);

    // Final render into `target`. `target.color` must already describe the output.
    bool render(const WorkingFrame &src, bool source_is_hdr, const ToneDecision &d,
                const Placement &p, const pl_frame &target, const CompareView *cmp = nullptr);
    // Free the comparison's textures (call when it is turned off).
    void drop_compare();
    // The two pictures joined, as last rendered with a comparison: before
    // geometry correction, subtitles and the menu, in the output's encoding.
    pl_tex compared() const { return inter_; }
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
    void note_gamut(pl_color_primaries g); // logs it when it changes
    pl_color_primaries last_gamut_ = PL_COLOR_PRIM_UNKNOWN;

    static pl_hook_res look_hook(void *priv, const pl_hook_params *params);

    // Tone map + scale + LUT of `src` into `dst` (dst.crop is set from p).
    bool draw(const WorkingFrame &src, bool source_is_hdr, const ToneDecision &d, const Placement &p,
              pl_frame dst, bool dither, bool timed) const;
    bool make_enlarged(const pl_frame &src, int w, int h, WorkingFrame &out);
    bool join_compare(const Placement &p, const CompareLine &l, int ow, int oh);

    pl_frame inter_frame(const pl_frame &target_in) const;
    bool warp_to_target(const pl_frame &target_in, const Placement &p);

    GpuContext &ctx_;
    Settings s_;
    AiContext ai_context_;
    AiUpscaler ai_;
    bool configured_ = false;
    pl_color_space out_color_{};
    const pl_filter_config *upscaler_ = nullptr, *downscaler_ = nullptr;
    const pl_tone_map_function *curve_ = nullptr;
    pl_custom_lut *lut_ = nullptr;
    std::string lut_path_;
    std::unique_ptr<WarpPass> warp_;
    pl_tex inter_ = nullptr, final_ = nullptr, patch_tex_ = nullptr;
    pl_tex cmp_b_ = nullptr, cmp_out_ = nullptr; // comparison: side B, joined picture
    double last_post_ms_ = 0;
    // Look controls as a colour hook after tone and gamut mapping; only handed
    // to the renderer while a control is off zero (else bit-identical output).
    pl_hook look_hook_{};
    const pl_hook *look_hooks_[1] = {&look_hook_};
};

} // namespace kestrel
