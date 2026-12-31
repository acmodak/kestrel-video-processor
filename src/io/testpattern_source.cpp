// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic HDR10 test material: moving highlights (for interpolation),
// scenes of different brightness (for the tone-mapping tracker), a scope
// letterbox scene with a subtitle in the bar (for aspect detection), and
// gradients (for banding). Rendered on the CPU in PQ / BT.2020.
#include "core/color.hpp"
#include "io/source.hpp"

#include <libplacebo/utils/upload.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>
#include <vector>

namespace kestrel {

namespace {

class PatternFrame final : public SourceFrame {
public:
    int w = 0, h = 0;
    std::vector<uint16_t> rgba; // 16-bit PQ code values
    pl_tex tex[1] = {nullptr};

    bool map(pl_gpu gpu, pl_frame *out) override
    {
        pl_plane_data pd{};
        pd.type = PL_FMT_UNORM;
        pd.width = w;
        pd.height = h;
        pd.pixel_stride = 8;
        for (int i = 0; i < 4; i++) {
            pd.component_size[i] = 16;
            pd.component_map[i] = i;
        }
        pd.pixels = rgba.data();
        *out = {};
        out->num_planes = 1;
        if (!pl_upload_plane(gpu, &out->planes[0], &tex[0], &pd))
            return false;
        out->repr = pl_color_repr_rgb;
        out->repr.alpha = PL_ALPHA_UNKNOWN;
        out->color.primaries = PL_COLOR_PRIM_BT_2020;
        out->color.transfer = PL_COLOR_TRC_PQ;
        out->color.hdr.max_luma = 4000;
        out->color.hdr.min_luma = 0.005f;
        out->crop = {0, 0, float(w), float(h)};
        return true;
    }
    void unmap(pl_gpu gpu, pl_frame *) override { pl_tex_destroy(gpu, &tex[0]); }
};

class TestPattern final : public VideoSource {
public:
    TestPattern(int w, int h, double fps, int frames) : w_(w), h_(h), fps_(fps), frames_(frames) {}
    bool open() override { return true; }
    SourceInfo info() const override
    {
        SourceInfo i;
        i.width = w_;
        i.height = h_;
        i.fps = fps_;
        i.hdr = true;
        i.description = "test pattern";
        return i;
    }

    std::unique_ptr<SourceFrame> read(int, bool *eof) override
    {
        if (frames_ > 0 && n_ >= frames_) {
            *eof = true;
            return nullptr;
        }
        *eof = false;
        auto f = std::make_unique<PatternFrame>();
        f->w = w_;
        f->h = h_;
        f->index = n_;
        f->pts = n_ / fps_;
        f->hdr = true;
        render(*f, n_);
        n_++;
        return f;
    }

private:
    // Scenes of 48 frames: 0 dim interior, 1 bright exterior, 2 scope letterbox
    // with subtitles, 3 night scene with a sudden explosion. Each scene's static
    // background is computed once (PQ per pixel is costly); a frame is a copy of
    // it plus the moving highlight.
    void render(PatternFrame &f, int n)
    {
        const int scene = (n / 48) % 4;
        const float t = float(n % 48) / float(fps_);
        const std::vector<uint16_t> &bg = background(scene);
        f.rgba = bg;
        const float bar = bar_height(scene);
        // A highlight disc moving left to right at ~ 1/3 screen per second.
        const float cx = w_ * (0.15f + 0.33f * t), cy = h_ * 0.5f, rad = h_ * 0.08f;
        const float hl_nits = scene == 1 ? 4000.0f : scene == 3 ? (n % 48 >= 24 ? 3000.0f : 0.0f) : 1000.0f;
        if (hl_nits <= 0)
            return;
        const uint16_t v = uint16_t(std::lround(pq_from_nits(hl_nits) * 65535.0f));
        const int y0 = std::max(0, int(std::floor(cy - rad))), y1 = std::min(h_ - 1, int(std::ceil(cy + rad)));
        const int x0 = std::max(0, int(std::floor(cx - rad))), x1 = std::min(w_ - 1, int(std::ceil(cx + rad)));
        for (int y = y0; y <= y1; y++) {
            if (y < bar || y >= h_ - bar)
                continue;
            for (int x = x0; x <= x1; x++) {
                const float dx = x - cx, dy = y - cy;
                if (dx * dx + dy * dy < rad * rad) {
                    uint16_t *p = &f.rgba[(size_t(y) * w_ + x) * 4];
                    p[0] = p[1] = p[2] = v;
                }
            }
        }
    }

    float bar_height(int scene) const { return scene == 2 ? (h_ - w_ / 2.39f) / 2.0f : 0.0f; }

    const std::vector<uint16_t> &background(int scene)
    {
        std::vector<uint16_t> &bg = bg_[scene];
        if (!bg.empty())
            return bg;
        bg.assign(size_t(w_) * h_ * 4, 0);
        const float bar = bar_height(scene);
        const float base_nits[] = {40.0f, 400.0f, 120.0f, 5.0f};
        for (int y = 0; y < h_; y++) {
            const bool in_bar = y < bar || y >= h_ - bar;
            for (int x = 0; x < w_; x++) {
                float nits = 0;
                if (!in_bar) {
                    // Smooth gradient plus fine texture.
                    float g = 0.6f + 0.4f * float(x) / w_;
                    float tex = 0.9f + 0.1f * std::sin(x * 0.31f) * std::sin(y * 0.27f);
                    nits = base_nits[scene] * g * tex;
                } else if (scene == 2 && y >= h_ - bar * 0.6f && y < h_ - bar * 0.45f &&
                           x > w_ * 0.35f && x < w_ * 0.65f && (x / 5) % 3 == 0) {
                    nits = 180.0f; // sparse subtitle "text" in the bottom bar
                }
                uint16_t v = uint16_t(std::lround(pq_from_nits(nits) * 65535.0f));
                uint16_t *p = &bg[(size_t(y) * w_ + x) * 4];
                p[0] = p[1] = p[2] = v;
                p[3] = 65535;
            }
        }
        return bg;
    }

    std::vector<uint16_t> bg_[4];
    int w_, h_;
    double fps_;
    int frames_;
    int n_ = 0;
};

} // namespace

std::unique_ptr<VideoSource> make_testpattern_source(int w, int h, double fps, int frames)
{
    return std::make_unique<TestPattern>(w, h, fps, frames);
}

namespace {

// The test pattern as a live capture input: frames arrive in real time, and
// none arrive between gap_start and gap_end seconds after opening (a cable
// pulled, a source switching modes). For testing the engine's capture paths
// without a card.
class TestCapture final : public VideoSource {
public:
    TestCapture(double gap_start, double gap_end)
        : pat_(480, 270, 24000.0 / 1001.0, 0), gap0_(gap_start), gap1_(gap_end) {}
    bool open() override
    {
        t0_ = std::chrono::steady_clock::now();
        meter_.format(24000.0 / 1001.0, 0);
        return true;
    }
    SourceInfo info() const override
    {
        SourceInfo i = pat_.info();
        i.live = true;
        i.description = "test capture";
        return i;
    }
    bool capture_stats(CaptureStats *out) const override
    {
        meter_.read(*out, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count());
        out->card = "test capture";
        out->format = "test pattern";
        out->width = 480;
        out->height = 270;
        return true;
    }
    std::unique_ptr<SourceFrame> read(int timeout_ms, bool *eof) override
    {
        *eof = false;
        namespace ch = std::chrono;
        const double fps = 24000.0 / 1001.0;
        const auto limit = ch::steady_clock::now() + ch::milliseconds(timeout_ms);
        for (;;) {
            const double due = n_ / fps;
            const auto due_at = t0_ + ch::duration_cast<ch::steady_clock::duration>(ch::duration<double>(due));
            if (due_at > limit) {
                std::this_thread::sleep_until(limit);
                return nullptr;
            }
            std::this_thread::sleep_until(due_at);
            n_++;
            if (due >= gap0_ && due < gap1_)
                continue; // no signal: this frame never arrives
            bool e = false;
            auto f = pat_.read(0, &e);
            f->pts = due;
            f->arrived = f->ready = ch::duration<double>(due_at.time_since_epoch()).count();
            meter_.frame(due, due);
            return f;
        }
    }

private:
    TestPattern pat_;
    double gap0_, gap1_;
    CaptureMeter meter_;
    std::chrono::steady_clock::time_point t0_;
    int64_t n_ = 0;
};

} // namespace

std::unique_ptr<VideoSource> make_testcapture_source(double gap_start, double gap_end)
{
    return std::make_unique<TestCapture>(gap_start, gap_end);
}

} // namespace kestrel
