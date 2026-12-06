// SPDX-License-Identifier: GPL-3.0-or-later
#include "geometry/placement.hpp"
#include "geometry/warp_map.hpp"
#include "test.hpp"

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

TEST(placement_16x9_on_scope_screen_nls_fills_width)
{
    AspectSettings a;
    a.screen_aspect = 2.4f;
    a.mode = "nls";
    GeometrySettings g;
    PlacementInput in;
    in.active = {};
    Placement p = compute_placement(in, a, g);
    CHECK(p.nls.enabled);
    CHECK_NEAR(p.nls.expansion, 2.4 / (16.0 / 9.0), 1e-3);
    CHECK_NEAR(p.dst.w(), p.screen.w(), 0.5);
    CHECK(p.needs_warp);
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
