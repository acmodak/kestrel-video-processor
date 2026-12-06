// SPDX-License-Identifier: GPL-3.0-or-later
#include "geometry/placement.hpp"

#include <algorithm>
#include <cmath>

namespace kestrel {

static float smoothstep01(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// ---- NLS ------------------------------------------------------------------------
//
// The picture arrives stretched uniformly by `expansion` to fill the screen
// width. NLS redistributes that stretch: the centre gets slope kc (< 1 means
// less stretched, i.e. closer to the true shape), the edges more, so the total
// width is unchanged. kc = 1 - strength * (1 - 1/expansion): at strength 1 the
// centre shows the original aspect ratio.

NlsCurve::NlsCurve(const NlsParams &p, int n)
{
    n = std::max(n, 16);
    fwd_.assign(n, 0.0f);
    if (!p.enabled || p.expansion <= 1.0f + 1e-4f) {
        for (int i = 0; i < n; i++)
            fwd_[i] = float(i) / float(n - 1);
        return;
    }
    const float c = std::clamp(p.center, 0.0f, 0.95f);
    kc_ = 1.0f - std::clamp(p.strength, 0.0f, 1.0f) * (1.0f - 1.0f / p.expansion);

    // Weight profile: 0 inside the centre, smooth ramp to 1 at the edges.
    auto w = [&](float s) {
        float d = std::fabs(s - 0.5f) * 2.0f; // 0 centre .. 1 edge
        if (d <= c)
            return 0.0f;
        return smoothstep01((d - c) / (1.0f - c));
    };
    // Integral of w over [0,1] (numerical), then pick ke so that the integral
    // of the slope kc + (ke - kc) w(s) equals 1.
    double iw = 0;
    const int m = 4096;
    for (int i = 0; i < m; i++)
        iw += w((i + 0.5f) / m) / m;
    ke_ = iw > 1e-6 ? float(kc_ + (1.0 - kc_) / iw) : 1.0f;

    double acc = 0;
    fwd_[0] = 0;
    for (int i = 1; i < n; i++) {
        float s0 = float(i - 1) / (n - 1), s1 = float(i) / (n - 1);
        // Simpson on each interval.
        float sm = 0.5f * (s0 + s1);
        auto slope = [&](float s) { return kc_ + (ke_ - kc_) * w(s); };
        acc += (s1 - s0) / 6.0 * (slope(s0) + 4 * slope(sm) + slope(s1));
        fwd_[i] = float(acc);
    }
    for (auto &v : fwd_)
        v /= fwd_.back(); // exact normalisation
}

float NlsCurve::forward(float s) const
{
    s = std::clamp(s, 0.0f, 1.0f);
    float f = s * (fwd_.size() - 1);
    size_t i = std::min(size_t(f), fwd_.size() - 2);
    float t = f - float(i);
    return fwd_[i] + (fwd_[i + 1] - fwd_[i]) * t;
}

float NlsCurve::inverse(float o) const
{
    o = std::clamp(o, 0.0f, 1.0f);
    auto it = std::lower_bound(fwd_.begin(), fwd_.end(), o);
    if (it == fwd_.begin())
        return 0.0f;
    if (it == fwd_.end())
        return 1.0f;
    size_t i = size_t(it - fwd_.begin());
    float a = fwd_[i - 1], b = fwd_[i];
    float t = b > a ? (o - a) / (b - a) : 0.0f;
    return (float(i - 1) + t) / float(fwd_.size() - 1);
}

// ---- placement ----------------------------------------------------------------

static RectF fit_rect(float aspect, const RectF &box)
{
    // Largest rect of `aspect` inside box, centred.
    RectF r = box;
    if (box.w() / box.h() > aspect) {
        float w = box.h() * aspect;
        r.x0 = box.x0 + (box.w() - w) / 2;
        r.x1 = r.x0 + w;
    } else {
        float h = box.w() / aspect;
        r.y0 = box.y0 + (box.h() - h) / 2;
        r.y1 = r.y0 + h;
    }
    return r;
}

Placement compute_placement(const PlacementInput &in, const AspectSettings &a,
                            const GeometrySettings &g)
{
    Placement p;
    const float ow = float(in.out_w), oh = float(in.out_h);
    const float af = std::max(a.anamorphic_factor, 1.0f);

    // Screen area in output pixels. With an anamorphic lens the lens widens the
    // raster by af, so the screen's shape in raster pixels is screen_aspect / af.
    float screen_raster_aspect = a.screen_aspect / af;
    RectF raster{0, 0, ow, oh};
    p.screen = fit_rect(screen_raster_aspect, raster);
    // Vertical anchor of the screen band (CIW: picture to the top or bottom).
    if (p.screen.h() < oh - 0.5f) {
        float h = p.screen.h();
        if (a.vertical_anchor == "top") { p.screen.y0 = 0; p.screen.y1 = h; }
        else if (a.vertical_anchor == "bottom") { p.screen.y1 = oh; p.screen.y0 = oh - h; }
    }

    // Active picture in source pixels.
    const float sw = float(in.src_w), sh = float(in.src_h);
    ActiveArea act = a.auto_detect ? in.active : ActiveArea{};
    RectF src{act.left * sw, act.top * sh, (1 - act.right) * sw, (1 - act.bottom) * sh};
    if (src.empty())
        src = {0, 0, sw, sh};

    // Keep subtitles that sit in a bar: extend the content to include them, so
    // the fit below shrinks the picture just enough to show them.
    RectF content = src;
    if (a.keep_subtitles && act.has_subtitles) {
        content.y0 = std::min(content.y0, act.sub_top * sh);
        content.y1 = std::max(content.y1, act.sub_bottom * sh);
    }

    // Aspect ratios: in the source (display) sense, then in raster pixels.
    float content_aspect = content.w() * in.src_par / content.h();
    p.content_aspect = content_aspect;
    float content_raster_aspect = content_aspect / af;

    RectF dst;
    const std::string &mode = a.mode;
    const RectF &S = p.screen;
    if (mode == "fill_height") {
        float h = S.h(), w = h * content_raster_aspect;
        dst = {S.x0 + (S.w() - w) / 2, S.y0, S.x0 + (S.w() + w) / 2, S.y1};
    } else if (mode == "fill_width") {
        float w = S.w(), h = w / content_raster_aspect;
        dst = {S.x0, S.y0 + (S.h() - h) / 2, S.x1, S.y0 + (S.h() + h) / 2};
    } else if (mode == "crop_fill") {
        float sa = S.w() / S.h();
        if (content_raster_aspect > sa) { // wider: fill height, crop sides
            float w = S.h() * content_raster_aspect;
            dst = {S.x0 + (S.w() - w) / 2, S.y0, S.x0 + (S.w() + w) / 2, S.y1};
        } else {
            float h = S.w() / content_raster_aspect;
            dst = {S.x0, S.y0 + (S.h() - h) / 2, S.x1, S.y0 + (S.h() + h) / 2};
        }
    } else if (mode == "nls") {
        // Fill the screen without cropping: height-fit, then stretch the width
        // to the screen; the stretch is distributed non-linearly.
        float sa = S.w() / S.h();
        if (content_raster_aspect < sa) {
            dst = S;
            p.nls.enabled = true;
            p.nls.expansion = sa / content_raster_aspect;
            p.nls.center = a.nls_center;
            p.nls.strength = a.nls_strength;
        } else {
            dst = fit_rect(content_raster_aspect, S);
        }
    } else { // fit
        dst = fit_rect(content_raster_aspect, S);
    }
    // Anchor the picture vertically inside the screen when it is shorter.
    if (dst.h() < S.h() - 0.5f && mode != "crop_fill") {
        float h = dst.h();
        if (a.vertical_anchor == "top") { dst.y0 = S.y0; dst.y1 = S.y0 + h; }
        else if (a.vertical_anchor == "bottom") { dst.y1 = S.y1; dst.y0 = S.y1 - h; }
    }

    // Map content -> dst, but the crop sent to the scaler is the content rect;
    // then clip both to the visible screen so nothing is drawn off-screen.
    RectF vis = {std::max(dst.x0, S.x0), std::max(dst.y0, S.y0), std::min(dst.x1, S.x1),
                 std::min(dst.y1, S.y1)};
    auto lerp = [](float a0, float a1, float t) { return a0 + (a1 - a0) * t; };
    RectF csrc;
    csrc.x0 = lerp(content.x0, content.x1, (vis.x0 - dst.x0) / dst.w());
    csrc.x1 = lerp(content.x0, content.x1, (vis.x1 - dst.x0) / dst.w());
    csrc.y0 = lerp(content.y0, content.y1, (vis.y0 - dst.y0) / dst.h());
    csrc.y1 = lerp(content.y0, content.y1, (vis.y1 - dst.y0) / dst.h());
    p.src = csrc;
    p.dst = vis;

    // User masks (fractions of the output).
    auto add_mask = [&](RectF r) {
        if (!r.empty())
            p.masks[p.num_masks++] = r;
    };
    add_mask({0, 0, ow, a.mask_top * oh});
    add_mask({0, oh - a.mask_bottom * oh, ow, oh});
    add_mask({0, 0, a.mask_left * ow, oh});
    add_mask({ow - a.mask_right * ow, 0, ow, oh});

    bool geo = g.enabled && (g.barrel != 0.0f || [&] {
        for (auto &pt : g.points)
            if (pt[0] != 0 || pt[1] != 0) return true;
        return false;
    }());
    p.needs_warp = p.nls.enabled || geo;
    return p;
}

} // namespace kestrel
