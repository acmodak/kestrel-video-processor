// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic HDR10 test material: moving highlights (for interpolation),
// scenes of different brightness (for the tone-mapping tracker), a scope
// letterbox scene with a subtitle in the bar (for aspect detection), and
// gradients (for banding). Rendered on the CPU in PQ / BT.2020.
#include "core/color.hpp"
#include "io/source.hpp"

#include <libplacebo/utils/upload.h>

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
    // with subtitles, 3 night scene with a sudden explosion.
    void render(PatternFrame &f, int n)
    {
        const int scene = (n / 48) % 4;
        const float t = float(n % 48) / float(fps_);
        f.rgba.assign(size_t(w_) * h_ * 4, 0);
        const float bar = scene == 2 ? (h_ - w_ / 2.39f) / 2.0f : 0.0f;
        const float base_nits[] = {40.0f, 400.0f, 120.0f, 5.0f};
        // A highlight disc moving left to right at ~ 1/3 screen per second.
        const float cx = w_ * (0.15f + 0.33f * t), cy = h_ * 0.5f, rad = h_ * 0.08f;
        float hl_nits = scene == 1 ? 4000.0f : scene == 3 ? (n % 48 >= 24 ? 3000.0f : 0.0f) : 1000.0f;

        for (int y = 0; y < h_; y++) {
            const bool in_bar = y < bar || y >= h_ - bar;
            for (int x = 0; x < w_; x++) {
                float nits = 0;
                if (!in_bar) {
                    // Smooth gradient plus fine texture.
                    float g = 0.6f + 0.4f * float(x) / w_;
                    float tex = 0.9f + 0.1f * std::sin(x * 0.31f) * std::sin(y * 0.27f);
                    nits = base_nits[scene] * g * tex;
                    float dx = x - cx, dy = y - cy;
                    if (dx * dx + dy * dy < rad * rad && hl_nits > 0)
                        nits = hl_nits;
                } else if (scene == 2 && y >= h_ - bar * 0.6f && y < h_ - bar * 0.45f &&
                           x > w_ * 0.35f && x < w_ * 0.65f && (x / 5) % 3 == 0) {
                    nits = 180.0f; // sparse subtitle "text" in the bottom bar
                }
                uint16_t v = uint16_t(std::lround(pq_from_nits(nits) * 65535.0f));
                uint16_t *p = &f.rgba[(size_t(y) * w_ + x) * 4];
                p[0] = p[1] = p[2] = v;
                p[3] = 65535;
            }
        }
    }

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

} // namespace kestrel
