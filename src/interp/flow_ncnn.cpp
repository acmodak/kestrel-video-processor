// SPDX-License-Identifier: GPL-3.0-or-later
// RIFE motion estimation with ncnn on Vulkan: the plugin libkestrel-rife-ncnn.so
// (built with -DKESTREL_WITH_NCNN=ON, shipped as the kestrel-ncnn package).
// kestreld loads it with dlopen when interp.flow_backend is "ncnn" (or "auto"
// and TensorRT is not available), so the engine never needs ncnn itself.
//
// Runs on any GPU with a Vulkan driver, including NVIDIA cards that TensorRT
// no longer supports (GTX 9xx / 10xx). ncnn is linked in statically and loads
// the Vulkan driver itself, so the plugin needs nothing else installed. Without
// a Vulkan GPU it runs on the CPU (slowly).
//
// The model comes from tools/export_rife_ncnn.py:
//   inputs  in0, in1  [3,Hp,Wp] float, PQ-encoded RGB in 0..1
//   output  out0      [4,Hp,Wp] midpoint flows in pixels (-> in0, -> in1)
// Hp, Wp = the motion size rounded up to multiples of 64; we pad by repeating
// the edges and crop. The midpoint flows become the two fields the synthesis
// shader uses, as in the TensorRT back end: V = flow[2:4] - flow[0:2]; fwd = V,
// bwd = -V.
#include "core/log.hpp"
#include "interp/flow.hpp"

#include <gpu.h>
#include <net.h>

#include <algorithm>
#include <memory>
#include <mutex>
#include <string>

namespace kestrel {

namespace {

int pad64(int n) { return (n + 63) / 64 * 64; }

// One Vulkan instance per process, made on first use and kept (the plugin
// stays loaded for the life of kestreld).
bool vulkan_ready()
{
    static std::once_flag once;
    static int gpus = 0;
    std::call_once(once, [] {
        ncnn::create_gpu_instance();
        gpus = ncnn::get_gpu_count();
    });
    return gpus > 0;
}

class NcnnFlow final : public FlowEstimator {
public:
    bool init(const std::string &param, int w, int h)
    {
        w_ = w;
        h_ = h;
        pw_ = pad64(w);
        ph_ = pad64(h);
        const bool gpu = vulkan_ready();
        net_.opt.use_vulkan_compute = gpu;
        // Defaults otherwise: ncnn uses half-precision storage and arithmetic
        // only where the GPU supports them (GTX 10xx: storage only).
        if (gpu) {
            const int dev = ncnn::get_default_gpu_index();
            net_.set_vulkan_device(dev);
            device_ = ncnn::get_gpu_info(dev).device_name();
        } else {
            KLOGW("ncnn", "no Vulkan GPU found: running RIFE on the CPU (slow; the CPU estimator may keep up better)");
            device_ = "CPU";
        }
        std::string bin = param;
        if (bin.size() > 6 && bin.compare(bin.size() - 6, 6, ".param") == 0)
            bin.replace(bin.size() - 6, 6, ".bin");
        else
            bin += ".bin";
        if (net_.load_param(param.c_str()) != 0) {
            KLOGE("ncnn", "cannot read model %s (make it with tools/export_rife_ncnn.py)", param.c_str());
            return false;
        }
        if (net_.load_model(bin.c_str()) != 0) {
            KLOGE("ncnn", "cannot read weights %s (it belongs next to the .param file)", bin.c_str());
            return false;
        }
        // A trial run: the model is exported for one size (its warp grids are
        // fixed), so a model for another size shows up here and not mid-film.
        ncnn::Mat probe, probe_mask;
        if (!run_padded(nullptr, nullptr, probe, probe_mask) || probe.w != pw_ || probe.h != ph_ || probe.c != 4) {
            KLOGE("ncnn", "%s does not fit motion at %dx%d (export it with --width %d --height %d)",
                  param.c_str(), w, h, w, h);
            return false;
        }
        KLOGI("ncnn", "RIFE %s ready at %dx%d on %s (%s)", param.c_str(), w, h, device_.c_str(),
              has_mask_ ? "with its occlusion mask" : "no mask output: occlusions will show double images");
        return true;
    }

    const char *name() const override { return "rife-ncnn"; }
    int wanted_channels() const override { return 3; }

    bool estimate(const FlowImage &a, const FlowImage &b, FlowField &out) override
    {
        if (a.width != w_ || a.height != h_ || a.channels != 3 || b.width != w_ || b.height != h_ ||
            b.channels != 3)
            return false;
        ncnn::Mat flow, mask;
        if (!run_padded(&a, &b, flow, mask) || flow.w != pw_ || flow.h != ph_ || flow.c != 4)
            return false;
        const bool with_mask = mask.w == pw_ && mask.h == ph_ && mask.c == 1;
        const size_t px = size_t(w_) * h_;
        out.width = w_;
        out.height = h_;
        out.fwd.resize(px * 2);
        out.bwd.resize(px * 2);
        out.mid0.resize(with_mask ? px * 2 : 0);
        out.mid1.resize(with_mask ? px * 2 : 0);
        out.mask.resize(with_mask ? px : 0);
        for (int y = 0; y < h_; y++) {
            const float *f0x = flow.channel(0).row(y), *f0y = flow.channel(1).row(y);
            const float *f1x = flow.channel(2).row(y), *f1y = flow.channel(3).row(y);
            const float *m = with_mask ? mask.channel(0).row(y) : nullptr;
            for (int x = 0; x < w_; x++) {
                const size_t p1 = size_t(y) * w_ + x, i = p1 * 2;
                const float vx = f1x[x] - f0x[x], vy = f1y[x] - f0y[x];
                out.fwd[i] = vx;
                out.fwd[i + 1] = vy;
                out.bwd[i] = -vx;
                out.bwd[i + 1] = -vy;
                if (m) {
                    out.mid0[i] = f0x[x];
                    out.mid0[i + 1] = f0y[x];
                    out.mid1[i] = f1x[x];
                    out.mid1[i + 1] = f1y[x];
                    out.mask[p1] = std::clamp(m[x], 0.0f, 1.0f);
                }
            }
        }
        if (!with_mask && !warned_mask_) {
            warned_mask_ = true;
            KLOGW("ncnn", "this RIFE model has no mask output (out1): occlusions will show double images; "
                          "export it again with tools/export_rife_ncnn.py");
        }
        return true;
    }

private:
    // The picture padded to the model's size by repeating its last row and
    // column (grey when there is no picture: the trial run).
    void fill(const FlowImage *im, ncnn::Mat &m) const
    {
        m.create(pw_, ph_, 3);
        for (int c = 0; c < 3; c++) {
            const float *src = im ? im->plane(c) : nullptr;
            for (int y = 0; y < ph_; y++) {
                float *row = m.channel(c).row(y);
                const float *s = src ? src + size_t(std::min(y, h_ - 1)) * w_ : nullptr;
                for (int x = 0; x < pw_; x++)
                    row[x] = s ? s[std::min(x, w_ - 1)] : 0.5f;
            }
        }
    }

    bool run_padded(const FlowImage *a, const FlowImage *b, ncnn::Mat &flow, ncnn::Mat &mask)
    {
        fill(a, in0_);
        fill(b, in1_);
        ncnn::Extractor ex = net_.create_extractor();
        if (ex.input("in0", in0_) != 0 || ex.input("in1", in1_) != 0)
            return false;
        if (ex.extract("out0", flow) != 0)
            return false;
        if (has_mask_ && ex.extract("out1", mask) != 0) {
            has_mask_ = false; // older export: flow only
            mask.release();
        }
        return true;
    }
    bool has_mask_ = true, warned_mask_ = false;

    ncnn::Net net_;
    ncnn::Mat in0_, in1_;
    std::string device_;
    int w_ = 0, h_ = 0, pw_ = 0, ph_ = 0;
};

} // namespace

} // namespace kestrel

extern "C" __attribute__((visibility("default"))) int kestrel_plugin_abi()
{
    return kestrel::KESTREL_PLUGIN_ABI;
}

extern "C" __attribute__((visibility("default"))) kestrel::FlowEstimator *
kestrel_make_flow(const char *model, int w, int h)
{
    auto e = std::make_unique<kestrel::NcnnFlow>();
    if (!model || !*model || !e->init(model, w, h))
        return nullptr;
    return e.release();
}
