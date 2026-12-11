// SPDX-License-Identifier: GPL-3.0-or-later
// RIFE motion estimation with TensorRT: the plugin libkestrel-rife-trt.so
// (built with -DKESTREL_WITH_TENSORRT=ON, shipped as the kestrel-tensorrt package).
// kestreld loads it with dlopen only when interp.flow_backend is "tensorrt", so the
// engine itself never needs TensorRT or CUDA installed. Logging resolves to
// kestreld's own log functions (kestreld exports its symbols).
//
// STATUS: written against the TensorRT 10 API, not yet compiled or run here
// (TensorRT is not available in the build environment).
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
        nvinfer1::Dims4 in{1, 3, h, w};
        if (!ctx_->setInputShape("img0", in) || !ctx_->setInputShape("img1", in)) {
            KLOGE("tensorrt", "engine does not accept %dx%d (rebuild it for this flow width)", w, h);
            return false;
        }
        const size_t px = size_t(w) * h;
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
        KLOGI("tensorrt", "RIFE engine %s ready at %dx%d", path.c_str(), w, h);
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
        const size_t px = size_t(w_) * h_;
        cudaMemcpyAsync(d_img0_, a.data.data(), px * 3 * sizeof(float), cudaMemcpyHostToDevice, stream_);
        cudaMemcpyAsync(d_img1_, b.data.data(), px * 3 * sizeof(float), cudaMemcpyHostToDevice, stream_);
        if (!ctx_->enqueueV3(stream_))
            return false;
        cudaMemcpyAsync(flow_.data(), d_flow_, px * 4 * sizeof(float), cudaMemcpyDeviceToHost, stream_);
        mask_.resize(px);
        cudaMemcpyAsync(mask_.data(), d_mask_, px * sizeof(float), cudaMemcpyDeviceToHost, stream_);
        if (cudaStreamSynchronize(stream_) != cudaSuccess)
            return false;
        out.width = w_;
        out.height = h_;
        out.fwd.resize(px * 2);
        out.bwd.resize(px * 2);
        // RIFE's midpoint motion and occlusion mask too (see FlowField).
        out.mid0.resize(px * 2);
        out.mid1.resize(px * 2);
        out.mask.resize(px);
        const float *f0x = &flow_[0], *f0y = &flow_[px], *f1x = &flow_[2 * px], *f1y = &flow_[3 * px];
        for (size_t i = 0; i < px; i++) {
            float vx = f1x[i] - f0x[i], vy = f1y[i] - f0y[i];
            out.fwd[i * 2] = vx;
            out.fwd[i * 2 + 1] = vy;
            out.bwd[i * 2] = -vx;
            out.bwd[i * 2 + 1] = -vy;
            out.mid0[i * 2] = f0x[i];
            out.mid0[i * 2 + 1] = f0y[i];
            out.mid1[i * 2] = f1x[i];
            out.mid1[i * 2 + 1] = f1y[i];
            out.mask[i] = std::min(1.0f, std::max(0.0f, mask_[i]));
        }
        return true;
    }

private:
    TrtLogger logger_;
    nvinfer1::IRuntime *runtime_ = nullptr;
    nvinfer1::ICudaEngine *engine_ = nullptr;
    nvinfer1::IExecutionContext *ctx_ = nullptr;
    cudaStream_t stream_ = nullptr;
    void *d_img0_ = nullptr, *d_img1_ = nullptr, *d_flow_ = nullptr, *d_mask_ = nullptr;
    std::vector<float> mask_;
    std::vector<float> flow_;
    int w_ = 0, h_ = 0;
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
