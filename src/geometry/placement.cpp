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
// Along one axis the picture arrives stretched uniformly by `expansion`
// (relative to its true shape). NLS redistributes that: the centre gets slope
// kc and the edges ke (both relative to the uniform stretch) so the total
// length is unchanged. kc = 1 - strength * (1 - 1/expansion): at strength 1 the
// centre shows the true shape. expansion > 1 (the widened axis): kc < 1 and
// the edges take more. expansion < 1 (the squeezed axis of a two-axis NLS):
// kc > 1 and the edges are squeezed harder; ke is kept at or above kMinEdge.

static constexpr float kMinEdge = 0.3f;

NlsCurve::NlsCurve(const NlsParams &p, int n)
{
    n = std::max(n, 16);
    fwd_.assign(n, 0.0f);
    if (!p.enabled || std::fabs(p.expansion - 1.0f) <= 1e-4f || p.expansion <= 0.0f) {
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
    if (iw <= 1e-6) {
        kc_ = ke_ = 1.0f; // no edge region to take the stretch
    } else {
        ke_ = float(kc_ + (1.0 - kc_) / iw);
        if (ke_ < kMinEdge) {
            // Squeezed axis with a wide centre: the edges can't absorb it all.
            // Give the centre less than its true shape instead.
            double a = 1.0 / iw;
            kc_ = float((a - kMinEdge) / (a - 1.0));
            ke_ = kMinEdge;
        }
    }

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
    // When the projector zooms, the panel is the shape to fill, as it is.
    float screen_raster_aspect = a.projector_zoom ? ow / oh : a.screen_aspect / af;
    RectF raster{0, 0, ow, oh};
    p.screen = fit_rect(screen_raster_aspect, raster);
    // Vertical anchor of the screen band (CIW: picture to the top or bottom).
    if (p.screen.h() < oh - 0.5f) {
        float h = p.screen.h();
        if (a.vertical_anchor == "top") { p.screen.y0 = 0; p.screen.y1 = h; }
        else if (a.vertical_anchor == "bottom") { p.screen.y1 = oh; p.screen.y0 = oh - h; }
    }

    const std::string mode = a.projector_zoom ? "fit" : a.mode;

    // Active picture in source pixels.
    const float sw = float(in.src_w), sh = float(in.src_h);
    ActiveArea act = a.auto_detect || a.lock != "auto" ? in.active : ActiveArea{};
    if (mode == "nls") { // stretching black bars of the picture's own makes no sense
        act.top = std::max(act.top, 0.0f);
        act.bottom = std::max(act.bottom, 0.0f);
    }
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
        // Fill the screen without black bars. Like a pro processor's two-axis
        // NLS: an optional crop (zoom) first, then the remaining change of shape
        // is shared between widening one axis and squeezing the other, each done
        // non-linearly so the centre stays closest to its true shape.
        //   content narrower than the screen (16:9 on scope): wider sides,
        //     shorter top and bottom; crop cuts the top and bottom.
        //   content wider than the screen (scope on a 16:9 panel): taller top and
        //     bottom, narrower sides; crop cuts the sides.
        float sa = S.w() / S.h();
        float ca = content_raster_aspect;
        bool narrower = ca < sa * (1.0f - 1e-3f);
        bool wider = ca > sa * (1.0f + 1e-3f);
        if (narrower || wider) {
            dst = S;
            // Crop: fraction of the overflowing dimension, never more than
            // what would fill the screen by zoom alone.
            float max_crop = narrower ? 1.0f - ca / sa : 1.0f - sa / ca;
            float crop = std::clamp(a.nls_crop, 0.0f, std::max(max_crop, 0.0f));
            p.nls_crop = crop;
            if (narrower) {
                float cut = content.h() * crop;
                content.y0 += cut / 2;
                content.y1 -= cut / 2;
                ca = ca / (1.0f - crop);
            } else {
                float cut = content.w() * crop;
                content.x0 += cut / 2;
                content.x1 -= cut / 2;
                ca = ca * (1.0f - crop);
            }
            float ratio = narrower ? sa / ca : ca / sa; // >= 1, what's left to stretch
            if (ratio > 1.0f + 1e-4f) {
                float share = std::clamp(a.nls_squeeze, 0.0f, 1.0f);
                float widen = std::pow(ratio, 1.0f - share);
                float squeeze = std::pow(ratio, share);
                NlsParams grow, shrink;
                grow.enabled = shrink.enabled = true;
                grow.center = shrink.center = a.nls_center;
                grow.strength = shrink.strength = a.nls_strength;
                grow.expansion = widen;
                shrink.expansion = 1.0f / squeeze;
                shrink.enabled = share > 0.0f;
                p.nls_h = narrower ? grow : shrink;
                p.nls_v = narrower ? shrink : grow;
            }
        } else {
            dst = fit_rect(ca, S);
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
    // Locked to a shape taller than the frame: nothing to draw above and below it.
    if (csrc.y0 < 0 || csrc.y1 > sh) {
        const float per = vis.h() / csrc.h();
        const float y0 = std::max(csrc.y0, 0.0f), y1 = std::min(csrc.y1, sh);
        vis.y1 -= (csrc.y1 - y1) * per;
        vis.y0 += (y0 - csrc.y0) * per;
        csrc.y0 = y0;
        csrc.y1 = y1;
    }
    p.src = csrc;
    p.dst = vis;
    p.visible = a.projector_zoom ? vis : p.screen;

    // User masks (fractions of the output).
    auto add_mask = [&](RectF r) {
        if (!r.empty())
            p.masks[p.num_masks++] = r;
    };
    add_mask({0, 0, ow, a.mask_top * oh});
    add_mask({0, oh - a.mask_bottom * oh, ow, oh});
    add_mask({0, 0, a.mask_left * ow, oh});
    add_mask({ow - a.mask_right * ow, 0, ow, oh});

    // The alignment pattern is drawn by the warp pass, so it needs one too.
    p.needs_warp = p.nls_h.enabled || p.nls_v.enabled || g.any_correction() || g.pattern != "off";
    return p;
}

CompareLine compare_line(const Placement &p, float split, int out_w)
{
    CompareLine l;
    const float s = std::clamp(split, 0.0f, 1.0f);
    l.x = p.dst.x0 + s * (p.dst.x1 - p.dst.x0);
    // ~2 px on a 1080p-wide output, 4 px at 4K: visible, never in the way.
    l.half_width = std::max(1.0f, float(out_w) / 1920.0f);
    return l;
}

Placement compare_half(const Placement &p, bool right, float gap)
{
    Placement h = p;
    const RectF &S = p.screen;
    if (p.dst.empty() || S.w() / 2 - gap < 1.0f)
        return h;
    const float mid = (S.x0 + S.x1) / 2;
    const RectF half = right ? RectF{mid + gap, S.y0, S.x1, S.y1} : RectF{S.x0, S.y0, mid - gap, S.y1};
    h.dst = fit_rect(p.dst.w() / p.dst.h(), half);
    return h;
}

} // namespace kestrel
