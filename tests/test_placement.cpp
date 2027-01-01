// SPDX-License-Identifier: GPL-3.0-or-later
#include "geometry/placement.hpp"
#include "geometry/warp_map.hpp"
#include "test.hpp"

#include <cmath>

using namespace kestrel;

static PlacementInput scope_in_16x9()
{
    PlacementInput in;
    in.src_w = 3840;
    in.src_h = 2160;
    in.out_w = 3840;
    in.out_h = 2160;
    float bar = (2160 - 3840 / 2.4f) / 2 / 2160;
    in.active.top = in.active.bottom = bar;
    return in;
}

TEST(placement_fit_on_16x9_screen_is_identity)
{
    AspectSettings a;
    GeometrySettings g;
    PlacementInput in = scope_in_16x9();
    Placement p = compute_placement(in, a, g);
    CHECK_NEAR(p.dst.w(), 3840, 0.5);
    CHECK_NEAR(p.dst.h(), 1600, 0.5);
    CHECK_NEAR(p.content_aspect, 2.4, 1e-3);
    CHECK(!p.needs_warp);
}

TEST(placement_scope_screen_zoom_fills_band)
{
    // 2.40 screen, no lens (zoom method): the screen is a 3840x1600 band.
    AspectSettings a;
    a.screen_aspect = 2.4f;
    a.mode = "fill_height";
    GeometrySettings g;
    Placement p = compute_placement(scope_in_16x9(), a, g);
    CHECK_NEAR(p.screen.h(), 1600, 0.5);
    CHECK_NEAR(p.dst.w(), 3840, 0.5);
    CHECK_NEAR(p.dst.h(), 1600, 0.5);
}

TEST(placement_anamorphic_lens_uses_full_raster)
{
    AspectSettings a;
    a.screen_aspect = 2.37f;
    a.anamorphic_factor = 1.33f;
    a.mode = "fill_height";
    GeometrySettings g;
    Placement p = compute_placement(scope_in_16x9(), a, g);
    // 2.37 / 1.33 = 1.78: the screen covers the whole 16:9 raster...
    CHECK(p.screen.h() > 2150);
    // ...and a 2.40 film is stretched vertically to (nearly) fill it.
    CHECK(p.dst.h() > 2100);
}

// A 17:9 panel (4096x2160). web/test/placement.test.ts has the same numbers.
TEST(placement_17x9_panel_lens_and_fixed)
{
    GeometrySettings g;
    PlacementInput in = scope_in_16x9();
    in.out_w = 4096;
    AspectSettings a; // a 16:9 screen uses the middle of the panel
    Placement p = compute_placement(in, a, g);
    CHECK_NEAR(p.screen.x0, 128, 0.5);
    CHECK_NEAR(p.screen.w(), 3840, 0.5);
    a.screen_aspect = 2.4f; // a 1.25 lens: 4096 wide, 13 rows unused above and below
    a.anamorphic_factor = 1.25f;
    p = compute_placement(in, a, g);
    CHECK_NEAR(p.dst.w(), 4096, 0.5);
    CHECK_NEAR(p.dst.h(), 2133.3, 0.5);
    a.anamorphic_factor = 1.33f;
    p = compute_placement(in, a, g);
    CHECK_NEAR(p.dst.w(), 3897.7, 0.5);
    CHECK_NEAR(p.dst.h(), 2160, 0.5);
}

TEST(placement_projector_zoom_uses_the_whole_panel)
{
    GeometrySettings g;
    PlacementInput in = scope_in_16x9();
    in.out_w = 4096;
    AspectSettings a;
    a.projector_zoom = true;
    a.screen_aspect = 2.4f; // not used, nor is a stretch left on from before
    a.mode = "nls";
    Placement p = compute_placement(in, a, g);
    CHECK_NEAR(p.screen.w(), 4096, 0.01);
    CHECK_NEAR(p.screen.h(), 2160, 0.01);
    CHECK_NEAR(p.dst.w(), 4096, 0.5);
    CHECK_NEAR(p.dst.h(), 1706.7, 0.5);
    CHECK(!p.needs_warp);
    // Zoomed up, the bars fall off a scope screen: subtitles stay on the picture.
    CHECK_NEAR(p.visible.h(), p.dst.h(), 0.01);
    in.active = {}; // 16:9: the full height
    p = compute_placement(in, a, g);
    CHECK_NEAR(p.dst.w(), 3840, 0.5);
    CHECK_NEAR(p.dst.h(), 2160, 0.5);
    in.out_w = 3840; // it follows the output's size
    p = compute_placement(scope_in_16x9(), a, g);
    CHECK_NEAR(p.screen.w(), 3840, 0.01);
    a.projector_zoom = false;
    p = compute_placement(in, a, g);
    CHECK_NEAR(p.visible.h(), p.screen.h(), 0.01);
    CHECK_NEAR(p.screen.h(), 1600, 0.5);
}

TEST(placement_16x9_on_scope_screen_nls_fills_width)
{
    AspectSettings a;
    a.screen_aspect = 2.4f;
    a.mode = "nls";
    a.nls_squeeze = 0.0f; // widen only
    GeometrySettings g;
    PlacementInput in;
    in.active = {};
    Placement p = compute_placement(in, a, g);
    CHECK(p.nls_h.enabled);
    CHECK(!p.nls_v.enabled);
    CHECK_NEAR(p.nls_h.expansion, 2.4 / (16.0 / 9.0), 1e-3);
    CHECK_NEAR(p.dst.w(), p.screen.w(), 0.5);
    CHECK(p.needs_warp);
}

TEST(nls_16x9_on_scope_widens_and_squeezes)
{
    AspectSettings a;
    a.screen_aspect = 2.4f;
    a.mode = "nls";
    a.nls_squeeze = 0.3f;
    GeometrySettings g;
    PlacementInput in;
    in.active = {};
    Placement p = compute_placement(in, a, g);
    const double ratio = 2.4 / (16.0 / 9.0);
    CHECK(p.nls_h.enabled && p.nls_v.enabled);
    CHECK(p.nls_h.expansion > 1.0f);
    CHECK(p.nls_v.expansion < 1.0f);
    // Together the two axes make up the whole change of shape...
    CHECK_NEAR(p.nls_h.expansion / p.nls_v.expansion, ratio, 1e-3);
    // ...shared 70 / 30 (in stops).
    CHECK_NEAR(std::log(p.nls_h.expansion) / std::log(ratio), 0.7, 1e-3);
    // Fills the screen, nothing cropped.
    CHECK_NEAR(p.dst.w(), p.screen.w(), 0.5);
    CHECK_NEAR(p.dst.h(), p.screen.h(), 0.5);
    CHECK_NEAR(p.src.h(), 2160, 0.5);
}

TEST(nls_scope_on_16x9_panel_stretches_vertically)
{
    // A 2.40 film on a 16:9 TV (screen shape 1.78): fill the panel by making
    // the picture taller, the sides squeezed a little.
    AspectSettings a;
    a.mode = "nls";
    a.nls_squeeze = 0.3f;
    GeometrySettings g;
    Placement p = compute_placement(scope_in_16x9(), a, g);
    const double ratio = 2.4 / (16.0 / 9.0);
    CHECK(p.nls_v.enabled);
    CHECK(p.nls_v.expansion > 1.0f);
    CHECK(p.nls_h.enabled);
    CHECK(p.nls_h.expansion < 1.0f);
    CHECK_NEAR(p.nls_v.expansion / p.nls_h.expansion, ratio, 1e-3);
    CHECK_NEAR(p.dst.w(), 3840, 0.5);
    CHECK_NEAR(p.dst.h(), 2160, 0.5);
    // The source is still just the picture inside the bars.
    CHECK_NEAR(p.src.h(), 1600, 1.0);
    CHECK(p.needs_warp);

    // Vertical only.
    a.nls_squeeze = 0.0f;
    p = compute_placement(scope_in_16x9(), a, g);
    CHECK(p.nls_v.enabled);
    CHECK(!p.nls_h.enabled);
    CHECK_NEAR(p.nls_v.expansion, ratio, 1e-3);
}

TEST(nls_crop_zooms_first_and_is_capped)
{
    AspectSettings a;
    a.screen_aspect = 2.4f;
    a.mode = "nls";
    a.nls_squeeze = 0.0f;
    a.nls_crop = 0.1f;
    GeometrySettings g;
    PlacementInput in;
    in.active = {};
    Placement p = compute_placement(in, a, g);
    // Top and bottom cut evenly; less left to stretch.
    CHECK_NEAR(p.src.h(), 2160 * 0.9, 0.5);
    CHECK_NEAR(p.src.y0, 2160 * 0.05, 0.5);
    CHECK_NEAR(p.nls_h.expansion, 2.4 / (16.0 / 9.0 / 0.9), 1e-3);

    // Scope on a 16:9 panel: the crop cuts the sides.
    AspectSettings b;
    b.mode = "nls";
    b.nls_squeeze = 0.0f;
    b.nls_crop = 0.1f;
    p = compute_placement(scope_in_16x9(), b, g);
    CHECK_NEAR(p.src.w(), 3840 * 0.9, 0.5);
    CHECK_NEAR(p.nls_v.expansion, 2.4 * 0.9 / (16.0 / 9.0), 1e-3);

    // A crop larger than needed is a plain zoom: nothing left to stretch.
    a.nls_crop = 0.25f;
    a.screen_aspect = 1.85f;
    p = compute_placement(in, a, g);
    CHECK(!p.nls_h.enabled && !p.nls_v.enabled);
    CHECK_NEAR(p.nls_crop, 1.0 - (16.0 / 9.0) / 1.85, 1e-3);
    CHECK_NEAR(p.src.w() / p.src.h(), 1.85, 1e-2);
}

TEST(nls_curve_is_monotonic_and_protects_centre)
{
    NlsParams n;
    n.enabled = true;
    n.expansion = 1.35f;
    n.center = 0.5f;
    n.strength = 1.0f;
    NlsCurve c(n);
    CHECK_NEAR(c.forward(0), 0, 1e-6);
    CHECK_NEAR(c.forward(1), 1, 1e-6);
    CHECK_NEAR(c.forward(0.5f), 0.5, 1e-4); // symmetric
    float prev = 0;
    for (int i = 1; i <= 100; i++) {
        float v = c.forward(i / 100.0f);
        CHECK(v >= prev);
        prev = v;
    }
    // At full strength the centre shows the original shape.
    CHECK_NEAR(c.slope_center(), 1.0 / 1.35, 1e-4);
    CHECK(c.slope_edge() > 1.0f);
    for (float o : {0.1f, 0.3f, 0.5f, 0.8f})
        CHECK_NEAR(c.forward(c.inverse(o)), o, 1e-3);
}

TEST(nls_curve_squeezed_axis_is_monotonic_and_floored)
{
    NlsParams n;
    n.enabled = true;
    n.expansion = 1.0f / 1.12f; // squeezed axis
    n.center = 0.6f;
    n.strength = 1.0f;
    NlsCurve c(n);
    CHECK_NEAR(c.forward(0), 0, 1e-6);
    CHECK_NEAR(c.forward(1), 1, 1e-6);
    CHECK_NEAR(c.forward(0.5f), 0.5, 1e-4);
    CHECK_NEAR(c.slope_center(), 1.12, 1e-4); // centre at its true shape
    CHECK(c.slope_edge() < 1.0f);
    CHECK(c.slope_edge() >= 0.3f - 1e-5f);
    // Too much to squeeze into the edges: the floor holds, still monotonic.
    n.expansion = 0.5f;
    NlsCurve d(n);
    CHECK_NEAR(d.slope_edge(), 0.3, 1e-5);
    CHECK(d.slope_center() > 1.0f && d.slope_center() < 2.0f);
    float prev = 0;
    for (int i = 1; i <= 200; i++) {
        float v = d.forward(i / 200.0f);
        CHECK(v > prev);
        prev = v;
    }
    CHECK_NEAR(d.forward(1), 1, 1e-6);
}

TEST(warp_vertical_nls_keeps_centre_and_moves_rows)
{
    AspectSettings a;
    a.mode = "nls";
    a.nls_squeeze = 0.0f;
    a.nls_strength = 1.0f;
    GeometrySettings g;
    Placement p = compute_placement(scope_in_16x9(), a, g);
    WarpMap m = build_warp_map(p, g, 3840, 2160, 9, 9);
    CHECK(!m.identity);
    auto uv = [&](int i, int j, int k) { return m.uv[(size_t(j) * 9 + i) * 2 + k]; };
    CHECK_NEAR(uv(4, 4, 1), 0.5, 1e-4); // centre row stays
    CHECK_NEAR(uv(4, 0, 1), 0.0, 1e-4); // top and bottom edges stay
    CHECK_NEAR(uv(4, 8, 1), 1.0, 1e-4);
    // A row between centre and edge samples further from the centre (the
    // centre is magnified less than a uniform stretch), and columns are
    // untouched.
    CHECK(uv(4, 2, 1) < 0.25f - 1e-3f);
    CHECK(uv(4, 6, 1) > 0.75f + 1e-3f);
    CHECK_NEAR(uv(2, 2, 0), 0.25, 1e-5);
}

TEST(placement_subtitles_shrink_picture_to_fit)
{
    AspectSettings a;
    a.screen_aspect = 2.4f;
    a.mode = "fill_height";
    a.keep_subtitles = true;
    GeometrySettings g;
    PlacementInput in = scope_in_16x9();
    Placement without = compute_placement(in, a, g);
    in.active.has_subtitles = true;
    in.active.sub_top = 0.90f;
    in.active.sub_bottom = 0.93f;
    Placement with = compute_placement(in, a, g);
    // The source crop now reaches into the bar to include the subtitles.
    CHECK(with.src.y1 > without.src.y1 + 100);
}

TEST(warp_identity_when_nothing_to_do)
{
    AspectSettings a;
    GeometrySettings g;
    Placement p = compute_placement(scope_in_16x9(), a, g);
    WarpMap m = build_warp_map(p, g, 3840, 2160, 9, 5);
    CHECK(m.identity);
    CHECK_NEAR(m.uv[(2 * 9 + 4) * 2 + 0], 0.5, 1e-6);
}

TEST(keystone_corner_moves_exactly)
{
    GeometrySettings g;
    g.enabled = true;
    g.points[2][0] = -0.05f; // TR corner 5 % to the left
    float dx, dy;
    keystone_offset(g, 1, 0, &dx, &dy);
    CHECK_NEAR(dx, -0.05, 1e-6);
    keystone_offset(g, 0, 1, &dx, &dy); // BL untouched
    CHECK_NEAR(dx, 0, 1e-6);
    AspectSettings a;
    Placement p = compute_placement(scope_in_16x9(), a, g);
    CHECK(p.needs_warp);
    WarpMap m = build_warp_map(p, g, 3840, 2160, 9, 5);
    // Output point where the TR corner now sits reads the original corner.
    // (Inverse map at x = 0.95 on the top row is close to 1.0.)
    float u = 0;
    {
        // sample the grid column nearest 0.95 -> index 7.6, use 8 (x=1.0): reads > 1
        u = m.uv[(0 * 9 + 8) * 2];
    }
    CHECK(u > 1.0f); // beyond the corner: outside the picture (black)
}

TEST(compare_line_sits_across_the_picture)
{
    Placement p;
    p.dst = {480, 0, 3360, 2160}; // a 4:3 picture pillarboxed on a 4K output
    CompareLine l = compare_line(p, 0.5f, 3840);
    CHECK_NEAR(l.x, 1920, 1e-3);
    CHECK_NEAR(l.half_width, 2, 1e-6);
    CHECK_NEAR(compare_line(p, 0.25f, 3840).x, 480 + 720, 1e-3);
    CHECK_NEAR(compare_line(p, 7.0f, 3840).x, 3360, 1e-3); // held inside the picture
    CHECK_NEAR(compare_line(p, 0.5f, 1280).half_width, 1, 1e-6);
}

TEST(compare_half_shows_the_whole_picture_on_each_side)
{
    // 16:9 on a 16:9 4K output: exactly half size, centred in height.
    Placement p;
    p.src = {0, 0, 1920, 1080};
    p.screen = p.dst = {0, 0, 3840, 2160};
    Placement a = compare_half(p, false, 0), b = compare_half(p, true, 0);
    CHECK_NEAR(a.dst.x0, 0, 1e-2);
    CHECK_NEAR(a.dst.x1, 1920, 1e-2);
    CHECK_NEAR(a.dst.y0, 540, 1e-2);
    CHECK_NEAR(a.dst.y1, 1620, 1e-2);
    CHECK_NEAR(b.dst.x0, 1920, 1e-2);
    CHECK_NEAR(b.dst.x1, 3840, 1e-2);
    CHECK_NEAR(b.src.w(), 1920, 1e-3); // nothing cut off
    // The line's width stays free of picture, and the shape is kept.
    a = compare_half(p, false, 2);
    b = compare_half(p, true, 2);
    CHECK(a.dst.x1 <= 1918.01f);
    CHECK(b.dst.x0 >= 1921.99f);
    CHECK_NEAR(a.dst.w() / a.dst.h(), 16.0f / 9.0f, 1e-3);
    // 16:9 on a 2.40 screen: stays inside the screen.
    p.screen = {0, 280, 3840, 1880};
    p.dst = {498, 280, 3342, 1880};
    a = compare_half(p, false, 0);
    CHECK_NEAR(a.dst.w(), 1920, 1e-1);
    CHECK(a.dst.y0 >= 280 && a.dst.y1 <= 1880);
}
