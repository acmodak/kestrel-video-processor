// SPDX-License-Identifier: GPL-3.0-or-later
// RIFE motion estimation with TensorRT: the plugin libkestrel-rife-trt.so
// (built with -DKESTREL_WITH_TENSORRT=ON, shipped as the kestrel-tensorrt package).
// kestreld loads it with dlopen only when interp.flow_backend is "tensorrt", so the
// engine itself never needs TensorRT or CUDA installed. Logging resolves to
// kestreld's own log functions (kestreld exports its symbols).
//
// STATUS: runs on kestrel2 (RTX 5070, TensorRT 11); padding checked in playback (960x520 film)
//
// The engine file comes from tools/export_rife_onnx.py + trtexec:
//   inputs  img0, img1  [1,3,H,W] float, PQ-encoded RGB in 0..1
//   outputs flow [1,4,H,W] (t=0.5 -> frame 0, t=0.5 -> frame 1, pixels), mask [1,1,H,W]
// We turn the midpoint flows into the two fields the synthesis shader uses:
//   motion V = flow[2:4] - flow[0:2] (frame 0 -> 1); fwd = V, bwd = -V.
// Data goes through host memory for now; Vulkan/CUDA interop (no copies) is the
// next step once this runs.
#include "core/log.hpp"
#include "interp/flow.hpp"
#include "interp/flow_pad.hpp"

#include <NvInfer.h>
#include <cuda_runtime_api.h>

#include <fstream>
#include <algorithm>
#include <vector>

namespace kestrel {

namespace {

class TrtLogger final : public nvinfer1::ILogger {
    void log(Severity s, const char *msg) noexcept override
    {
        if (s <= Severity::kWARNING)
            KLOGW("tensorrt", "%s", msg);
    }
};

class TrtFlow final : public FlowEstimator {
public:
    ~TrtFlow() override
    {
        for (void *p : {d_img0_, d_img1_, d_flow_, d_mask_})
            if (p) cudaFree(p);
        if (stream_) cudaStreamDestroy(stream_);
        delete ctx_;
        delete engine_;
        delete runtime_;
    }

    bool init(const std::string &path, int w, int h)
    {
        std::ifstream f(path, std::ios::binary);
        if (!f) {
            KLOGE("tensorrt", "cannot read engine %s", path.c_str());
            return false;
        }
        std::vector<char> blob((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        runtime_ = nvinfer1::createInferRuntime(logger_);
        engine_ = runtime_ ? runtime_->deserializeCudaEngine(blob.data(), blob.size()) : nullptr;
        ctx_ = engine_ ? engine_->createExecutionContext() : nullptr;
        if (!ctx_) {
            KLOGE("tensorrt", "cannot load engine %s (built for another GPU / TensorRT version?)", path.c_str());
            return false;
        }
        w_ = w;
        h_ = h;
        // A RIFE export has a fixed size; the picture's height follows the film's
        // shape. Run at the engine's own size: shrink a picture that is bigger
        // (a 4:3 or DVD source), then centre it (flow_pad.hpp), so one engine
        // serves every shape.
        const nvinfer1::Dims dims = engine_->getTensorShape("img0");
        if (dims.nbDims == 4 && dims.d[2] > 0 && dims.d[3] > 0) {
            ew_ = int(dims.d[3]);
            eh_ = int(dims.d[2]);
        } else {
            ew_ = w;
            eh_ = h;
        }
        const FitSize fit = fit_size(w, h, ew_, eh_);
        fw_ = fit.w;
        fh_ = fit.h;
        nvinfer1::Dims4 in{1, 3, eh_, ew_};
        if (!ctx_->setInputShape("img0", in) || !ctx_->setInputShape("img1", in)) {
            KLOGE("tensorrt", "engine does not accept %dx%d", ew_, eh_);
            return false;
        }
        const size_t px = size_t(ew_) * eh_;
        cudaStreamCreate(&stream_);
        cudaMalloc(&d_img0_, px * 3 * sizeof(float));
        cudaMalloc(&d_img1_, px * 3 * sizeof(float));
        cudaMalloc(&d_flow_, px * 4 * sizeof(float));
        cudaMalloc(&d_mask_, px * sizeof(float));
        ctx_->setTensorAddress("img0", d_img0_);
        ctx_->setTensorAddress("img1", d_img1_);
        ctx_->setTensorAddress("flow", d_flow_);
        ctx_->setTensorAddress("mask", d_mask_);
        flow_.resize(px * 4);
        mask_.resize(px);
        if (padded()) {
            pad0_.resize(px * 3);
            pad1_.resize(px * 3);
        }
        if (scaled()) {
            fit0_.resize(size_t(fw_) * fh_ * 3);
            fit1_.resize(size_t(fw_) * fh_ * 3);
            KLOGI("tensorrt", "RIFE engine %s ready: %dx%d shrunk to %dx%d%s in its %dx%d", path.c_str(), w, h, fw_,
                  fh_, padded() ? " and centred" : "", ew_, eh_);
        } else if (padded()) {
            KLOGI("tensorrt", "RIFE engine %s ready: %dx%d centred in its %dx%d", path.c_str(), w, h, ew_, eh_);
        } else {
            KLOGI("tensorrt", "RIFE engine %s ready at %dx%d", path.c_str(), w, h);
        }
        return true;
    }

    const char *name() const override { return "rife-tensorrt"; }
    int wanted_channels() const override { return 3; }

    bool estimate(const FlowImage &a, const FlowImage &b, FlowField &out) override
    {
        // Both pictures, not only the first: the copies below read w x h x 3 floats
        // from each, and a smaller b (the pair across a flow_width change) was
        // once read past its end, which fed garbage, then NaN motion, onwards.
        if (a.width != w_ || a.height != h_ || a.channels != 3 || b.width != w_ || b.height != h_ ||
            b.channels != 3 || a.data.size() < size_t(w_) * h_ * 3 || b.data.size() < size_t(w_) * h_ * 3)
            return false;
        const size_t epx = size_t(ew_) * eh_;
        const float *in0 = a.data.data(), *in1 = b.data.data();
        if (scaled()) {
            resize_planes(in0, 3, w_, h_, fit0_.data(), fw_, fh_);
            resize_planes(in1, 3, w_, h_, fit1_.data(), fw_, fh_);
            in0 = fit0_.data();
            in1 = fit1_.data();
        }
        if (padded()) {
            pad_planes(in0, 3, fw_, fh_, pad0_.data(), ew_, eh_);
            pad_planes(in1, 3, fw_, fh_, pad1_.data(), ew_, eh_);
            in0 = pad0_.data();
            in1 = pad1_.data();
        }
        cudaMemcpyAsync(d_img0_, in0, epx * 3 * sizeof(float), cudaMemcpyHostToDevice, stream_);
        cudaMemcpyAsync(d_img1_, in1, epx * 3 * sizeof(float), cudaMemcpyHostToDevice, stream_);
        if (!ctx_->enqueueV3(stream_))
            return false;
        cudaMemcpyAsync(flow_.data(), d_flow_, epx * 4 * sizeof(float), cudaMemcpyDeviceToHost, stream_);
        cudaMemcpyAsync(mask_.data(), d_mask_, epx * sizeof(float), cudaMemcpyDeviceToHost, stream_);
        if (cudaStreamSynchronize(stream_) != cudaSuccess)
            return false;
        const size_t px = size_t(w_) * h_, fpx = size_t(fw_) * fh_;
        const float *flow = flow_.data(), *mask = mask_.data();
        if (padded()) {
            crop_flow_.resize(fpx * 4);
            crop_mask_.resize(fpx);
            crop_planes(flow_.data(), 4, ew_, eh_, crop_flow_.data(), fw_, fh_);
            crop_planes(mask_.data(), 1, ew_, eh_, crop_mask_.data(), fw_, fh_);
            flow = crop_flow_.data();
            mask = crop_mask_.data();
        }
        if (scaled()) {
            big_flow_.resize(px * 4);
            big_mask_.resize(px);
            resize_planes(flow, 4, fw_, fh_, big_flow_.data(), w_, h_);
            resize_planes(mask, 1, fw_, fh_, big_mask_.data(), w_, h_);
            flow = big_flow_.data();
            mask = big_mask_.data();
        }
        // Motion is in pixels of the size it was estimated at: back to the picture's.
        const float kx = float(w_) / fw_, ky = float(h_) / fh_;
        out.width = w_;
        out.height = h_;
        out.fwd.resize(px * 2);
        out.bwd.resize(px * 2);
        // RIFE's midpoint motion and occlusion mask too (see FlowField).
        out.mid0.resize(px * 2);
        out.mid1.resize(px * 2);
        out.mask.resize(px);
        const float *f0x = flow, *f0y = flow + px, *f1x = flow + 2 * px, *f1y = flow + 3 * px;
        for (size_t i = 0; i < px; i++) {
            const float m0x = f0x[i] * kx, m0y = f0y[i] * ky, m1x = f1x[i] * kx, m1y = f1y[i] * ky;
            const float vx = m1x - m0x, vy = m1y - m0y;
            out.fwd[i * 2] = vx;
            out.fwd[i * 2 + 1] = vy;
            out.bwd[i * 2] = -vx;
            out.bwd[i * 2 + 1] = -vy;
            out.mid0[i * 2] = m0x;
            out.mid0[i * 2 + 1] = m0y;
            out.mid1[i * 2] = m1x;
            out.mid1[i * 2 + 1] = m1y;
            out.mask[i] = std::min(1.0f, std::max(0.0f, mask[i]));
        }
        return true;
    }

private:
    bool scaled() const { return fw_ != w_ || fh_ != h_; } // shrunk to fit the engine
    bool padded() const { return ew_ != fw_ || eh_ != fh_; } // centred in the engine

    TrtLogger logger_;
    nvinfer1::IRuntime *runtime_ = nullptr;
    nvinfer1::ICudaEngine *engine_ = nullptr;
    nvinfer1::IExecutionContext *ctx_ = nullptr;
    cudaStream_t stream_ = nullptr;
    void *d_img0_ = nullptr, *d_img1_ = nullptr, *d_flow_ = nullptr, *d_mask_ = nullptr;
    std::vector<float> mask_, flow_;                   // engine size
    std::vector<float> pad0_, pad1_;                   // inputs, engine size (when padded)
    std::vector<float> fit0_, fit1_;                   // inputs, fitted size (when scaled)
    std::vector<float> crop_flow_, crop_mask_;         // outputs, fitted size (when padded)
    std::vector<float> big_flow_, big_mask_;           // outputs, picture size (when scaled)
    int w_ = 0, h_ = 0;   // the picture
    int fw_ = 0, fh_ = 0; // the picture shrunk to fit the engine (= w_, h_ when it fits)
    int ew_ = 0, eh_ = 0; // the engine's input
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
    auto t = std::make_unique<kestrel::TrtFlow>();
    if (!model || !*model || !t->init(model, w, h))
        return nullptr;
    return t.release();
}
