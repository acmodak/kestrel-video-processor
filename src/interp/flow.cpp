// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp/flow.hpp"

#include "core/log.hpp"

#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <vector>

#ifndef KESTREL_PLUGIN_DIR
#define KESTREL_PLUGIN_DIR "/usr/lib/kestrel"
#endif

namespace kestrel {

FlowImage to_luma(const FlowImage &in)
{
    if (in.channels == 1)
        return in;
    FlowImage out;
    out.width = in.width;
    out.height = in.height;
    out.channels = 1;
    size_t n = size_t(in.width) * in.height;
    out.data.resize(n);
    const float *r = in.plane(0), *g = in.plane(1), *b = in.plane(2);
    // BT.2020 luma weights on the (PQ) signal: fine for matching.
    for (size_t i = 0; i < n; i++)
        out.data[i] = 0.2627f * r[i] + 0.6780f * g[i] + 0.0593f * b[i];
    return out;
}

// The value nth_element would put at position k, with far fewer moves: count
// into bins first, then sort out only the bin that holds it. Same result.
static float kth_smallest(const std::vector<float> &v, size_t k)
{
    constexpr int kBins = 4096;
    constexpr float kPerPixel = 16.0f; // bins per flow pixel: 1/16 px up to 256 px
    static thread_local std::vector<uint32_t> bins;
    bins.assign(kBins, 0);
    const auto bin = [](float x) { return int(std::min(x * kPerPixel, float(kBins - 1))); };
    for (float x : v)
        bins[size_t(bin(x))]++;
    int b = 0;
    while (k >= bins[size_t(b)])
        k -= bins[size_t(b++)];
    static thread_local std::vector<float> in;
    in.clear();
    in.reserve(v.size()); // once: see `speeds` below
    for (float x : v)
        if (bin(x) == b)
            in.push_back(x);
    std::nth_element(in.begin(), in.begin() + std::ptrdiff_t(k), in.end());
    return in[k];
}

FlowStats measure_flow(const FlowField &f)
{
    FlowStats st;
    if (!f.valid() || f.bwd.size() != f.fwd.size())
        return st;
    const int w = f.width, h = f.height;
    const float *fwd = f.fwd.data(), *bwd = f.bwd.data();
    const float xmax = float(w - 1), ymax = float(h - 1);
    const int right = w > 1 ? 2 : 0;               // to the next pixel, in floats
    const size_t down = h > 1 ? size_t(w) * 2 : 0; // to the next row
    // Kept between calls (one per thread): a fresh 2 MB vector per pair at 960
    // was mapped and given back to the kernel every pair, and those mmap/munmap
    // calls stall the present thread's driver calls (see Engine::flow_retired_).
    static thread_local std::vector<float> speeds;
    speeds.resize(size_t(w) * h);
    size_t counted = 0, bad = 0, good = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++, fwd += 2) {
            const float dx = fwd[0], dy = fwd[1];
            const float tx = x + dx, ty = y + dy;
            // Written so that NaN motion (a broken estimate) goes in here, before
            // it could become an index.
            if (!(tx >= 0 && ty >= 0 && tx <= xmax && ty <= ymax)) {
                if (!std::isfinite(dx) || !std::isfinite(dy)) { // it disagrees
                    counted++;
                    bad++;
                }
                continue; // moved out of the picture: nothing to compare with
            }
            // Bilinear sample of the backward field there, like the synthesis
            // shader's texture().
            const int x0 = std::min(int(tx), std::max(w - 2, 0)), y0 = std::min(int(ty), std::max(h - 2, 0));
            const float fx = tx - x0, fy = ty - y0;
            const float *p = bwd + (size_t(y0) * w + x0) * 2, *q = p + down;
            const float tu = p[0] + (p[right] - p[0]) * fx, tv = p[1] + (p[right + 1] - p[1]) * fx;
            const float bu = q[0] + (q[right] - q[0]) * fx, bv = q[1] + (q[right + 1] - q[1]) * fx;
            const float ex = dx + (tu + (bu - tu) * fy), ey = dy + (tv + (bv - tv) * fy);
            const float mag = std::sqrt(dx * dx + dy * dy);
            const float err = std::sqrt(ex * ex + ey * ey);
            counted++;
            // One flow pixel, plus a little for fast motion (estimates of large
            // motion are less exact without being wrong). Written so a NaN
            // backward motion counts as disagreeing.
            const bool agrees = err <= 1.0f + 0.1f * mag;
            bad += !agrees;
            speeds[good] = mag;
            good += agrees;
        }
    if (counted == 0)
        return st;
    st.inconsistent = float(double(bad) / double(counted));
    speeds.resize(good);
    if (good)
        st.speed = kth_smallest(speeds, std::min(good * 9 / 10, good - 1));
    return st;
}

namespace {

// Luma of a flow image at (x, y), bilinear, clamped to the edge. Luma is
// worked out once for the whole picture: every pixel is read several times.
struct LumaSampler {
    int width, height;
    const float *luma;
    LumaSampler(const FlowImage &im, std::vector<float> &store) : width(im.width), height(im.height), luma(im.plane(0))
    {
        if (im.channels < 3)
            return;
        const size_t n = size_t(width) * height;
        store.resize(n);
        const float *r = im.plane(0), *g = im.plane(1), *b = im.plane(2);
        float *out = store.data();
        for (size_t i = 0; i < n; i++)
            out[i] = 0.2627f * r[i] + 0.6780f * g[i] + 0.0593f * b[i];
        luma = out;
    }
    float at(int x, int y) const { return luma[size_t(y) * width + x]; }
    float sample(float x, float y) const
    {
        x = std::clamp(x, 0.0f, float(width - 1));
        y = std::clamp(y, 0.0f, float(height - 1));
        const int x0 = int(x), y0 = int(y);
        const int x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
        const float fx = x - float(x0), fy = y - float(y0);
        const float top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * fx;
        const float bot = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * fx;
        return top + (bot - top) * fy;
    }
};

} // namespace

// Correlation of two block-averaged pictures (no motion applied). NaN when
// either is flat.
static float coarse_match(const LumaSampler &sa, const LumaSampler &sb)
{
    const int w = sa.width, h = sa.height;
    // Blocks of about a 24th of the width: a few pixels of motion move little
    // light between blocks, a different shot changes the whole pattern.
    const int bs = std::max(2, w / 24);
    const int bw = w / bs, bh = h / bs;
    if (bw < 4 || bh < 2)
        return std::numeric_limits<float>::quiet_NaN();
    std::vector<double> va(size_t(bw) * bh, 0.0), vb(va.size(), 0.0);
    for (int y = 0; y < bh * bs; y++) {
        const float *pa = sa.luma + size_t(y) * w, *pb = sb.luma + size_t(y) * w;
        for (int bx = 0; bx < bw; bx++, pa += bs, pb += bs) {
            const size_t k = size_t(y / bs) * bw + bx;
            double ta = va[k], tb = vb[k];
            for (int x = 0; x < bs; x++) {
                ta += pa[x];
                tb += pb[x];
            }
            va[k] = ta;
            vb[k] = tb;
        }
    }
    const double n = double(va.size());
    double ma = 0, mb = 0;
    for (size_t k = 0; k < va.size(); k++) {
        ma += va[k];
        mb += vb[k];
    }
    ma /= n;
    mb /= n;
    double saa = 0, sbb = 0, sab = 0;
    for (size_t k = 0; k < va.size(); k++) {
        const double da = va[k] - ma, db = vb[k] - mb;
        saa += da * da;
        sbb += db * db;
        sab += da * db;
    }
    // Same flatness limit as below, for block sums of bs*bs pixels.
    const double flat = n * (0.01 * bs * bs) * (0.01 * bs * bs);
    if (saa < flat || sbb < flat)
        return std::numeric_limits<float>::quiet_NaN();
    return float(std::clamp(sab / std::sqrt(saa * sbb), -1.0, 1.0));
}

float motion_match(const FlowImage &a, const FlowImage &b, const FlowField &f)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    if (!f.valid() || a.width != f.width || a.height != f.height || b.width != f.width ||
        b.height != f.height || a.data.empty() || b.data.empty())
        return nan;
    const int w = f.width, h = f.height;
    const bool mid = f.has_mid();
    static thread_local std::vector<float> la, lb; // kept: see measure_flow
    const LumaSampler sa(a, la), sb(b, lb);
    // Every second pixel each way is plenty for one number, and keeps this
    // well under a millisecond at the usual flow sizes.
    double n = 0, ma = 0, mb = 0, saa = 0, sbb = 0, sab = 0;
    for (int y = 0; y < h; y += 2)
        for (int x = 0; x < w; x += 2) {
            const size_t i = (size_t(y) * w + x) * 2;
            float ax, ay, bx, by;
            if (mid) {
                ax = x + f.mid0[i];
                ay = y + f.mid0[i + 1];
                bx = x + f.mid1[i];
                by = y + f.mid1[i + 1];
            } else {
                ax = float(x);
                ay = float(y);
                bx = x + f.fwd[i];
                by = y + f.fwd[i + 1];
            }
            // Written so NaN motion (a broken estimate) is skipped too: it
            // fails every comparison and must never reach the sampler's index.
            if (!(ax >= 0 && ay >= 0 && bx >= 0 && by >= 0 && ax <= w - 1 && ay <= h - 1 && bx <= w - 1 &&
                  by <= h - 1))
                continue; // moved out of the picture: nothing to compare with
            const double va = sa.sample(ax, ay), vb = sb.sample(bx, by);
            n++;
            ma += va;
            mb += vb;
            saa += va * va;
            sbb += vb * vb;
            sab += va * vb;
        }
    if (n < 16)
        return nan;
    ma /= n;
    mb /= n;
    const double var_a = saa / n - ma * ma, var_b = sbb / n - mb * mb;
    // Below about 1 % PQ of spread there is no picture to compare.
    constexpr double kFlat = 0.01 * 0.01;
    if (var_a < kFlat || var_b < kFlat)
        return nan;
    const double cov = sab / n - ma * mb;
    const float warped = float(std::clamp(cov / std::sqrt(var_a * var_b), -1.0, 1.0));
    // An estimator can bend one shot into something like another (large,
    // made-up motion across a cut), so the pictures must also agree coarsely
    // without any motion: the lower of the two counts.
    const float coarse = coarse_match(sa, sb);
    if (!std::isfinite(coarse))
        return nan;
    return std::min(warped, coarse);
}

static std::vector<std::string> plugin_dirs()
{
    std::vector<std::string> dirs;
    if (const char *env = std::getenv("KESTREL_PLUGIN_DIR"); env && *env)
        dirs.push_back(env);
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) {
        std::string p(exe, size_t(n));
        dirs.push_back(p.substr(0, p.rfind('/')));
    }
    dirs.push_back(KESTREL_PLUGIN_DIR);
    return dirs;
}

std::unique_ptr<FlowEstimator> load_flow_plugin(const std::string &file, const std::string &model,
                                                int w, int h, std::string *why, PluginLoad *result)
{
    if (result)
        *result = PluginLoad::NotInstalled;
    for (const auto &dir : plugin_dirs()) {
        const std::string path = dir + "/" + file;
        if (access(path.c_str(), F_OK) != 0)
            continue;
        // Plugins stay loaded for the life of the process (an estimator's code
        // lives in them), so the handle is never closed.
        void *h_lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!h_lib) {
            // Usually a missing NVIDIA library, e.g. "libnvinfer.so.10: cannot open shared object file".
            *why = dlerror();
            if (result)
                *result = PluginLoad::LibraryMissing;
            return nullptr;
        }
        if (result)
            *result = PluginLoad::Loaded;
        auto abi = reinterpret_cast<PluginAbiFn>(dlsym(h_lib, "kestrel_plugin_abi"));
        auto make = reinterpret_cast<MakeFlowFn>(dlsym(h_lib, "kestrel_make_flow"));
        if (!abi || !make) {
            *why = path + " is not a Kestrel plugin";
            return nullptr;
        }
        if (abi() != KESTREL_PLUGIN_ABI) {
            *why = path + " was built for another Kestrel version (reinstall it with the same version as kestreld)";
            return nullptr;
        }
        std::unique_ptr<FlowEstimator> e(make(model.c_str(), w, h));
        if (!e)
            *why = "the plugin could not load model '" + model + "' (see the messages above)";
        return e;
    }
    if (file.find("ncnn") != std::string::npos)
        *why = file + " is not installed (package kestrel-ncnn, or build with -DKESTREL_WITH_NCNN=ON)";
    else
        *why = file + " is not installed (package kestrel-tensorrt, or build with -DKESTREL_WITH_TENSORRT=ON)";
    return nullptr;
}

std::unique_ptr<FlowEstimator> load_first_flow_plugin(const std::vector<std::string> &files,
                                                      const std::string &model, int w, int h,
                                                      std::string *why)
{
    std::string missing, none;
    for (const auto &file : files) {
        std::string err;
        PluginLoad result;
        auto e = load_flow_plugin(file, model, w, h, &err, &result);
        if (result == PluginLoad::Loaded) { // this is the one for this box, whether or not the model works
            *why = err;
            return e;
        }
        if (result == PluginLoad::LibraryMissing && missing.find(err) == std::string::npos)
            missing += (missing.empty() ? "" : "; ") + err;
        else if (result == PluginLoad::NotInstalled && none.empty())
            none = err;
    }
    *why = missing.empty() ? none : missing;
    return nullptr;
}

// A build from source makes the first, for the TensorRT on that machine. The
// package has one per pair of TensorRT and CUDA major versions (CMakeLists.txt):
// only the one that matches the installed libraries loads. Newest first.
static const std::vector<std::string> kTensorrtPlugins = {
    "libkestrel-rife-trt.so",       "libkestrel-rife-trt-11-13.so", "libkestrel-rife-trt-11-12.so",
    "libkestrel-rife-trt-10-13.so", "libkestrel-rife-trt-10-12.so"};

std::unique_ptr<FlowEstimator> make_flow_estimator(const InterpSettings &s, int w, int h)
{
    const bool any = s.flow_backend == "auto";
    // RIFE on TensorRT: RTX 20xx and newer (TensorRT 10 dropped GTX 9xx / 10xx).
    if (s.flow_backend == "tensorrt" || (any && !s.model_path.empty())) {
        std::string why;
        if (auto e = load_first_flow_plugin(kTensorrtPlugins, s.model_path, w, h, &why))
            return e;
        KLOGW("flow", "RIFE on TensorRT unavailable: %s%s", why.c_str(),
              any ? "" : "; using the CPU estimator");
    }
    // RIFE on ncnn (Vulkan): any GPU with a Vulkan driver.
    if (s.flow_backend == "ncnn" || (any && !s.ncnn_model_path.empty())) {
        std::string why;
        if (auto e = load_flow_plugin("libkestrel-rife-ncnn.so", s.ncnn_model_path, w, h, &why))
            return e;
        KLOGW("flow", "RIFE on ncnn unavailable: %s%s", why.c_str(), any ? "" : "; using the CPU estimator");
    }
    if (any)
        KLOGI("flow", "%s: using the CPU estimator",
              s.model_path.empty() && s.ncnn_model_path.empty()
                  ? "no RIFE model set (interp.model_path / interp.ncnn_model_path)"
                  : "no RIFE back end could start");
    if (s.flow_backend == "nvof")
        KLOGW("flow", "Nvidia optical flow backend not built yet; using the CPU estimator");
    return make_cpu_flow();
}

} // namespace kestrel
