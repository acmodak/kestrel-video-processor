// SPDX-License-Identifier: GPL-3.0-or-later
// Motion (optical flow) between two frames, estimated at reduced resolution.
//
// The synthesis shader only needs two dense fields:
//   fwd: for each pixel of A, its motion to B (pixels at flow resolution)
//   bwd: for each pixel of B, its motion to A
// Any estimator that fills these (CPU reference, RIFE via TensorRT, Nvidia's
// optical-flow engine) plugs into the same synthesis.
#pragma once

#include "core/settings.hpp"

#include <memory>
#include <string>
#include <vector>

namespace kestrel {

// Small image used for motion estimation: PQ-encoded, `channels` 1 (luma) or 3 (RGB), planar.
struct FlowImage {
    int width = 0, height = 0, channels = 1;
    std::vector<float> data; // channels * width * height
    float *plane(int c) { return data.data() + size_t(c) * width * height; }
    const float *plane(int c) const { return data.data() + size_t(c) * width * height; }
};

struct FlowField {
    int width = 0, height = 0;
    std::vector<float> fwd; // interleaved (dx, dy), A -> B
    std::vector<float> bwd; // interleaved (dx, dy), B -> A
    // Optional, from estimators that work at the midpoint (RIFE): the motion
    // from the in-between picture back to A and on to B, and which of the two
    // each in-between pixel should come from (1 = A, 0 = B: occlusions). When
    // present the synthesis uses these instead of fwd/bwd, whose consistency
    // check can't see occlusions when bwd is just -fwd.
    std::vector<float> mid0; // interleaved (dx, dy), midpoint -> A
    std::vector<float> mid1; // interleaved (dx, dy), midpoint -> B
    std::vector<float> mask; // one per pixel, 0..1
    bool valid() const { return width > 0 && fwd.size() == size_t(width) * height * 2; }
    bool has_mid() const
    {
        const size_t px = size_t(width) * height;
        return mid0.size() == px * 2 && mid1.size() == px * 2 && mask.size() == px;
    }
};

// The interface every motion backend implements (built in or plugin).
//
// Threading: one instance belongs to the engine's flow worker thread. It is
// created, used and destroyed there, one pair at a time; it never needs locks.
// It is built for one pair size (the `width`, `height` given to the factory)
// and replaced when the size or the backend changes.
class FlowEstimator {
public:
    virtual ~FlowEstimator() = default;
    // Short name for logs and status ("cpu-lk", "rife-trt" ...).
    virtual const char *name() const = 0;
    // Informational only: the engine always passes 3-channel (RGB) images.
    // An estimator that works on luma converts with to_luma() itself.
    virtual int wanted_channels() const { return 1; }
    // Motion between `a` (earlier) and `b` (later): same size, the size the
    // estimator was built for, PQ-encoded RGB. Fills `out` at that size, motion
    // in pixels of that size. Returning false is not an error for the engine:
    // the pair shows real frames instead (counted with flow_late: no motion
    // arrived for it). Must not throw.
    virtual bool estimate(const FlowImage &a, const FlowImage &b, FlowField &out) = 0;
};

std::unique_ptr<FlowEstimator> make_cpu_flow();

// Optional estimators live in plugins (shared libraries) so the engine runs on
// machines without their libraries: RIFE on TensorRT is libkestrel-rife-trt*.so,
// shipped in the kestrel-tensorrt package. A plugin exports two C functions:
//   int kestrel_plugin_abi();   // must equal KESTREL_PLUGIN_ABI
//   kestrel::FlowEstimator *kestrel_make_flow(const char *model, int w, int h);
// Plugins are searched in $KESTREL_PLUGIN_DIR, next to kestreld (build tree),
// then the installed plugin directory. Bump the ABI number whenever FlowEstimator,
// FlowImage or FlowField change.
constexpr int KESTREL_PLUGIN_ABI = 2; // 2: FlowField mid0/mid1/mask
using PluginAbiFn = int (*)();
using MakeFlowFn = FlowEstimator *(*)(const char *model, int width, int height);

// Loads plugin `file` (e.g. "libkestrel-rife-trt.so") and asks it for an estimator.
// On failure returns nullptr and puts the reason in *why.
// *result (optional) says how far it got: not there, there but one of its
// libraries is missing, or loaded (then a failure is about the model or version).
enum class PluginLoad { NotInstalled, LibraryMissing, Loaded };
std::unique_ptr<FlowEstimator> load_flow_plugin(const std::string &file, const std::string &model,
                                                int width, int height, std::string *why,
                                                PluginLoad *result = nullptr);

// The same plugin built for different versions of a library: uses the first
// whose libraries are all on this box.
std::unique_ptr<FlowEstimator> load_first_flow_plugin(const std::vector<std::string> &files,
                                                      const std::string &model, int width, int height,
                                                      std::string *why);

// Chooses the backend from settings, falling back to the CPU estimator.
// "auto" tries TensorRT (when interp.model_path is set), then ncnn (when
// interp.ncnn_model_path is set), then the CPU.
std::unique_ptr<FlowEstimator> make_flow_estimator(const InterpSettings &s, int width, int height);

// How far one motion estimate can be trusted, measured on the CPU in the
// analysis lane (not part of the plugin ABI).
struct FlowStats {
    // Share (0..1) of pixels whose forward and backward motion disagree. Pixels
    // that move out of the picture are not counted either way.
    float inconsistent = 0;
    // 90th percentile of motion among the consistent pixels, in flow pixels per frame.
    float speed = 0;
};
FlowStats measure_flow(const FlowField &f);

// How well two pictures agree once their motion is applied: the normalised
// correlation (-1..1) of A and B both warped to the midpoint (mid0 / mid1 when
// the estimator has them, else B warped back onto A with fwd), on luma, over
// pixels whose motion stays inside the picture. Correlation ignores a change
// of overall brightness or contrast, so a flash or a light switched on keeps a
// high value, while a cut to another shot drops it towards 0 whatever the
// estimator made of it. Because an estimator can bend one shot into
// something like another, the pictures must also agree coarsely (blocks of
// about a 24th of the width) without the motion: the lower value is returned.
// NaN when either picture is too flat to tell (a fade to black, a full-screen
// flash) or the sizes don't match.
float motion_match(const FlowImage &a, const FlowImage &b, const FlowField &f);

// Luma (or first channel) of an RGB flow image.
FlowImage to_luma(const FlowImage &rgb);

} // namespace kestrel
