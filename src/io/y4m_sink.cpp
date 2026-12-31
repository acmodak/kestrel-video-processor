// SPDX-License-Identifier: GPL-3.0-or-later
// Offscreen outputs: y4m (10-bit 4:4:4) for checking results with any player,
// and a null sink for benchmarks.
#include "core/log.hpp"
#include "io/sink.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <thread>

namespace kestrel {

namespace {

class OffscreenSink : public OutputSink {
public:
    OffscreenSink(GpuContext &ctx, DisplayMode m) : ctx_(ctx), mode_(m) {}
    ~OffscreenSink() override { pl_tex_destroy(ctx_.gpu(), &tex_); }
    bool realtime() const override { return false; }
    DisplayMode mode() const override { return mode_; }
    bool set_mode(const DisplayMode &m) override
    {
        if (m.width != mode_.width || m.height != mode_.height)
            KLOGW(name(), "file outputs keep their size (%dx%d)", mode_.width, mode_.height);
        mode_.refresh = m.refresh;
        return true;
    }
    void set_color(const pl_color_space &c) override { color_ = c; }
    bool begin(pl_frame *t) override
    {
        if (!tex_ensure(ctx_.gpu(), &tex_, tex_desc(mode_.width, mode_.height, ctx_.fmt_readback(),
                                                    true, false, false, true)))
            return false;
        *t = {};
        t->num_planes = 1;
        t->planes[0].texture = tex_;
        t->planes[0].components = 3;
        for (int i = 0; i < 3; i++)
            t->planes[0].component_mapping[i] = i;
        t->repr = pl_color_repr_rgb;
        t->color = color_;
        t->crop = {0, 0, float(mode_.width), float(mode_.height)};
        return true;
    }

protected:
    GpuContext &ctx_;
    DisplayMode mode_;
    pl_color_space color_{};
    pl_tex tex_ = nullptr;
};

class NullSink final : public OffscreenSink {
public:
    NullSink(GpuContext &ctx, DisplayMode m, bool paced) : OffscreenSink(ctx, m), paced_(paced) {}
    const char *name() const override { return paced_ ? "null-paced" : "null"; }
    // Paced: behaves like a display, for testing real-time behaviour without a
    // screen. Like a FIFO swapchain with one buffer more than its depth (what
    // libplacebo asks for): each frame takes the next free refresh, and a buffer
    // comes free when the refresh that replaces it on screen does.
    bool realtime() const override { return paced_; }
    void set_queue_depth(int frames) override { depth_ = std::max(1, frames); }
    bool set_mode(const DisplayMode &m) override
    {
        if (m.refresh != mode_.refresh)
            last_ = -1; // new refresh times
        return OffscreenSink::set_mode(m);
    }
    void wait_ready() override
    {
        if (paced_ && last_ >= 0)
            std::this_thread::sleep_until(at(last_ - depth_ + 1));
    }
    bool begin(pl_frame *t) override
    {
        wait_ready();
        return OffscreenSink::begin(t);
    }
    bool present() override
    {
        pl_gpu_finish(ctx_.gpu());
        if (paced_) {
            if (last_ < 0)
                first_ = clk::now(), last_ = 0;
            const double gone = std::chrono::duration<double>(clk::now() - first_).count() * hz();
            last_ = std::max(last_ + 1, int64_t(std::floor(gone)) + 1);
        }
        return true;
    }
    double shown_at() const override
    {
        return paced_ && last_ >= 0 ? std::chrono::duration<double>(at(last_).time_since_epoch()).count() : -1;
    }

private:
    using clk = std::chrono::steady_clock;
    double hz() const { return std::max(mode_.refresh, 1.0); }
    clk::time_point at(int64_t refresh) const
    {
        return first_ + std::chrono::duration_cast<clk::duration>(std::chrono::duration<double>(double(refresh) / hz()));
    }
    bool paced_;
    int depth_ = 3;
    int64_t last_ = -1; // refresh the last frame is shown on
    clk::time_point first_{};
};

class Y4mSink final : public OffscreenSink {
public:
    Y4mSink(GpuContext &ctx, const std::string &path, DisplayMode m) : OffscreenSink(ctx, m)
    {
        f_ = std::fopen(path.c_str(), "wb");
        if (!f_)
            KLOGE("y4m", "cannot write %s", path.c_str());
    }
    ~Y4mSink() override
    {
        if (f_)
            std::fclose(f_);
    }
    const char *name() const override { return "y4m"; }

    bool present() override
    {
        if (!f_)
            return false;
        const int w = mode_.width, h = mode_.height;
        rgba_.resize(size_t(w) * h * 4);
        if (!tex_download(ctx_.gpu(), tex_, rgba_.data()))
            return false;
        if (!header_) {
            int num = int(std::lround(mode_.refresh * 1000)), den = 1000;
            std::fprintf(f_, "YUV4MPEG2 W%d H%d F%d:%d Ip A1:1 C444p10 XYSCSS=444P10\n", w, h, num, den);
            header_ = true;
        }
        // RGB (already in the output encoding) -> Y'CbCr, limited range, 10 bit.
        const bool bt2020 = color_.primaries == PL_COLOR_PRIM_BT_2020;
        const float kr = bt2020 ? 0.2627f : 0.2126f, kb = bt2020 ? 0.0593f : 0.0722f;
        const float kg = 1.0f - kr - kb;
        planes_.resize(size_t(w) * h * 3);
        uint16_t *Y = planes_.data(), *U = Y + size_t(w) * h, *V = U + size_t(w) * h;
        for (size_t i = 0; i < size_t(w) * h; i++) {
            float r = std::clamp(rgba_[i * 4], 0.0f, 1.0f), g = std::clamp(rgba_[i * 4 + 1], 0.0f, 1.0f),
                  b = std::clamp(rgba_[i * 4 + 2], 0.0f, 1.0f);
            float y = kr * r + kg * g + kb * b;
            float cb = (b - y) / (2.0f * (1.0f - kb)), cr = (r - y) / (2.0f * (1.0f - kr));
            Y[i] = uint16_t(std::lround(64 + 876 * y));
            U[i] = uint16_t(std::lround(512 + 896 * cb));
            V[i] = uint16_t(std::lround(512 + 896 * cr));
        }
        std::fputs("FRAME\n", f_);
        std::fwrite(planes_.data(), 2, planes_.size(), f_);
        return true;
    }

private:
    FILE *f_ = nullptr;
    bool header_ = false;
    std::vector<float> rgba_;
    std::vector<uint16_t> planes_;
};

} // namespace

std::unique_ptr<OutputSink> make_y4m_sink(GpuContext &ctx, const std::string &path, DisplayMode m)
{
    return std::make_unique<Y4mSink>(ctx, path, m);
}

std::unique_ptr<OutputSink> make_null_sink(GpuContext &ctx, DisplayMode m, bool paced)
{
    return std::make_unique<NullSink>(ctx, m, paced);
}

} // namespace kestrel
