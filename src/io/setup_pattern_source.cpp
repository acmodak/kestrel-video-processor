// SPDX-License-Identifier: GPL-3.0-or-later
// The built-in set-up patterns as a video source. The pattern is drawn once
// and uploaded once; every frame shows the same texture.
#include "core/log.hpp"
#include "io/setup_patterns.hpp"
#include "io/source.hpp"

#include <libplacebo/utils/upload.h>


namespace kestrel {

namespace {

struct SharedPattern {
    PatternImage img;
    pl_gpu gpu = nullptr;
    pl_tex tex = nullptr;
    ~SharedPattern()
    {
        if (gpu)
            pl_tex_destroy(gpu, &tex);
    }
};

class SetupFrame final : public SourceFrame {
public:
    std::shared_ptr<SharedPattern> p;

    bool map(pl_gpu gpu, pl_frame *out) override
    {
        const PatternImage &img = p->img;
        *out = {};
        out->num_planes = 1;
        if (!p->tex || p->gpu != gpu) {
            pl_plane_data pd{};
            pd.type = PL_FMT_UNORM;
            pd.width = img.w;
            pd.height = img.h;
            pd.pixel_stride = 8;
            for (int i = 0; i < 4; i++) {
                pd.component_size[i] = 16;
                pd.component_map[i] = i;
            }
            pd.pixels = img.rgba.data();
            p->gpu = gpu;
            if (!pl_upload_plane(gpu, &out->planes[0], &p->tex, &pd))
                return false;
        } else {
            out->planes[0].texture = p->tex;
            out->planes[0].components = 4;
            for (int i = 0; i < 4; i++)
                out->planes[0].component_mapping[i] = i;
        }
        // Limited-range RGB, as a test disc would send it. Code values sit in
        // the top 10 bits of 16, so 16-bit limited range (black 64 << 6 =
        // 16 << 8) reads them exactly.
        out->repr = pl_color_repr_rgb;
        out->repr.levels = PL_COLOR_LEVELS_LIMITED;
        out->repr.alpha = PL_ALPHA_UNKNOWN;
        if (img.hdr) {
            out->color.primaries = PL_COLOR_PRIM_BT_2020;
            out->color.transfer = PL_COLOR_TRC_PQ;
            out->color.hdr.max_luma = 10000;
            out->color.hdr.min_luma = 0.0001f;
        } else {
            out->color.primaries = PL_COLOR_PRIM_BT_709;
            out->color.transfer = PL_COLOR_TRC_BT_1886;
        }
        out->crop = {0, 0, float(img.w), float(img.h)};
        return true;
    }
};

class SetupPatternSource final : public VideoSource {
public:
    SetupPatternSource(int w, int h, std::string name, bool hdr, float level)
        : w_(w), h_(h), name_(std::move(name)), hdr_(hdr), level_(level)
    {
    }

    bool open() override
    {
        p_ = std::make_shared<SharedPattern>();
        if (!render_setup_pattern(name_, hdr_, level_, w_, h_, p_->img)) {
            KLOGE("patterns", "unknown pattern %s", name_.c_str());
            return false;
        }
        KLOGI("patterns", "%s, %s, %dx%d", name_.c_str(), p_->img.hdr ? "HDR10" : "SDR", w_, h_);
        return true;
    }

    SourceInfo info() const override
    {
        SourceInfo i;
        i.width = w_;
        i.height = h_;
        i.fps = 24.0;
        i.hdr = p_ && p_->img.hdr;
        i.description = "pattern " + name_;
        return i;
    }

    std::unique_ptr<SourceFrame> read(int, bool *eof) override
    {
        *eof = false;
        auto f = std::make_unique<SetupFrame>();
        f->p = p_;
        f->index = n_;
        f->pts = n_ / 24.0;
        f->hdr = p_->img.hdr;
        n_++;
        return f;
    }

    void release_gpu(pl_gpu gpu) override
    {
        if (p_ && p_->gpu == gpu) {
            pl_tex_destroy(gpu, &p_->tex);
            p_->gpu = nullptr;
        }
    }

private:
    int w_, h_;
    std::string name_;
    bool hdr_;
    float level_;
    std::shared_ptr<SharedPattern> p_;
    int64_t n_ = 0;
};

} // namespace

std::unique_ptr<VideoSource> make_setup_pattern_source(int w, int h, const std::string &name, bool hdr, float level)
{
    return std::make_unique<SetupPatternSource>(w, h, name, hdr, level);
}

} // namespace kestrel
