// SPDX-License-Identifier: GPL-3.0-or-later
// Fine warp grid, curved screen, off-centre lens, convergence and patterns.
#include "core/settings.hpp"
#include "geometry/placement.hpp"
#include "geometry/warp_map.hpp"
#include "test.hpp"

#include <cstdio>

using namespace kestrel;
using json = nlohmann::json;

static GeometrySettings grid5()
{
    GeometrySettings g;
    g.enabled = true;
    g.grid_cols = g.grid_rows = 5;
    g.grid.assign(5 * 5 * 2, 0.0f);
    return g;
}

static PlacementInput full_in()
{
    PlacementInput in;
    return in; // 3840x2160 into 3840x2160
}

// Sample the warp map at output position (x, y) in [0,1] (bilinear, like the shader).
static void map_at(const WarpMap &m, float x, float y, float *u, float *v)
{
    float gx = x * (m.grid_w - 1), gy = y * (m.grid_h - 1);
    int i = std::min(int(gx), m.grid_w - 2), j = std::min(int(gy), m.grid_h - 2);
    float fx = gx - i, fy = gy - j;
    auto at = [&](int a, int b, int c) { return m.uv[(size_t(b) * m.grid_w + a) * 2 + c]; };
    float r[2];
    for (int c = 0; c < 2; c++)
        r[c] = (at(i, j, c) * (1 - fx) + at(i + 1, j, c) * fx) * (1 - fy) +
               (at(i, j + 1, c) * (1 - fx) + at(i + 1, j + 1, c) * fx) * fy;
    *u = r[0];
    *v = r[1];
}

TEST(grid_surface_passes_through_every_point)
{
    GeometrySettings g = grid5();
    g.grid[(2 * 5 + 1) * 2 + 1] = 0.02f; // row 2, column 1 moved down 2 %
    float dx, dy;
    grid_offset(g, 0.25f, 0.5f, &dx, &dy);
    CHECK_NEAR(dy, 0.02, 1e-6);
    CHECK_NEAR(dx, 0, 1e-6);
    for (int j = 0; j < 5; j++)
        for (int i = 0; i < 5; i++) {
            if (i == 1 && j == 2)
                continue;
            grid_offset(g, i / 4.0f, j / 4.0f, &dx, &dy);
            CHECK_NEAR(dy, 0, 1e-6); // other points stay put
        }
    // Between points the surface is smooth and local: half way to the next
    // column it is a little more than half (Catmull-Rom), two columns away ~0.
    grid_offset(g, 0.375f, 0.5f, &dx, &dy);
    CHECK(dy > 0.009f && dy < 0.013f);
    grid_offset(g, 0.75f, 0.5f, &dx, &dy);
    CHECK_NEAR(dy, 0, 1e-6);
}

TEST(grid_point_moves_that_part_of_the_picture_on_screen)
{
    GeometrySettings g = grid5();
    g.grid[(2 * 5 + 2) * 2 + 0] = 0.03f; // centre point 3 % to the right
    AspectSettings a;
    Placement p = compute_placement(full_in(), a, g);
    CHECK(p.needs_warp);
    WarpMap m = build_warp_map(p, g, 3840, 2160);
    float u, v;
    map_at(m, 0.53f, 0.5f, &u, &v); // where the picture centre now appears
    CHECK_NEAR(u, 0.5, 2e-3);
    CHECK_NEAR(v, 0.5, 2e-3);
}

TEST(curved_screen_keeps_centre_column_and_is_symmetric)
{
    GeometrySettings g;
    g.enabled = true;
    g.curve_edge_height = 0.04f;
    g.curve_smile = 0.01f;
    float dx, dy;
    curve_offset(g, 0.5f, 0.0f, &dx, &dy);
    CHECK_NEAR(dy, 0, 1e-7); // centre column untouched
    curve_offset(g, 0.0f, 0.0f, &dx, &dy);
    float left = dy;
    curve_offset(g, 1.0f, 0.0f, &dx, &dy);
    CHECK_NEAR(dy, left, 1e-7);
    // Top-left corner: up by half the edge height, then down by the smile.
    CHECK_NEAR(left, -0.02 + 0.01, 1e-6);
    curve_offset(g, 0.0f, 1.0f, &dx, &dy);
    CHECK_NEAR(dy, 0.02 + 0.01, 1e-6);
}

TEST(lens_centre_offset_keeps_the_centre_fixed)
{
    GeometrySettings g;
    g.enabled = true;
    g.barrel = 0.1f;
    g.barrel_k2 = 0.05f;
    g.lens_center_y = 0.3f;
    AspectSettings a;
    Placement p = compute_placement(full_in(), a, g);
    CHECK(p.needs_warp);
    WarpMap m = build_warp_map(p, g, 3840, 2160, 257, 145);
    // A grid row through y = 0.8 exists (0.8 * 144 = 115.2 -> use the map).
    float u, v;
    map_at(m, 0.5f, 0.8f, &u, &v);
    CHECK_NEAR(u, 0.5, 1e-3);
    CHECK_NEAR(v, 0.8, 1e-3);
    // Far from the centre the correction pushes outwards (barrel > 0).
    map_at(m, 0.5f, 0.0f, &u, &v);
    CHECK(v < -0.01f);
}

TEST(convergence_alone_and_pattern_alone_need_the_warp)
{
    AspectSettings a;
    GeometrySettings g;
    g.enabled = true;
    g.red_x = 0.5f;
    CHECK(compute_placement(full_in(), a, g).needs_warp);
    GeometrySettings off;
    off.pattern = "grid"; // works even with correction switched off
    CHECK(compute_placement(full_in(), a, off).needs_warp);
    off.pattern = "off";
    off.red_x = 1.0f; // not enabled: nothing to do
    CHECK(!compute_placement(full_in(), a, off).needs_warp);
}

TEST(grid_density_change_keeps_the_shape)
{
    Settings s;
    s.geometry.enabled = true;
    s.geometry.grid_cols = s.geometry.grid_rows = 3;
    s.geometry.grid.assign(3 * 3 * 2, 0.0f);
    // A linear tilt: dy = 0.02 * x.
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++)
            s.geometry.grid[(j * 3 + i) * 2 + 1] = 0.02f * i / 2.0f;
    Settings t = merge_settings(s, json{{"geometry", {{"grid_cols", 5}, {"grid_rows", 4}}}});
    CHECK(t.geometry.grid_cols == 5 && t.geometry.grid_rows == 4);
    CHECK(t.geometry.grid.size() == 5 * 4 * 2);
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 5; i++)
            CHECK_NEAR(t.geometry.grid[(j * 5 + i) * 2 + 1], 0.02 * i / 4.0, 1e-6);
    // Round trip through JSON keeps every point.
    Settings r = json(t).get<Settings>();
    r.sanitize();
    CHECK(r.geometry.grid == t.geometry.grid);
    // Switching the grid off clears it.
    Settings o = merge_settings(t, json{{"geometry", {{"grid_cols", 0}, {"grid_rows", 0}}}});
    CHECK(o.geometry.grid.empty());
}

TEST(geometry_settings_are_clamped)
{
    Settings s = merge_settings(Settings{}, json{{"geometry",
        {{"grid_cols", 2}, {"grid_rows", 40}, {"red_x", 9.0}, {"pattern", "nonsense"},
         {"curve_smile", -1.0}}}});
    CHECK(s.geometry.grid_cols == 3);
    CHECK(s.geometry.grid_rows == 17);
    CHECK(s.geometry.grid.size() == 3 * 17 * 2);
    CHECK_NEAR(s.geometry.red_x, 4, 1e-6);
    CHECK(s.geometry.pattern == "off");
    CHECK_NEAR(s.geometry.curve_smile, -0.15, 1e-6);
    Settings t = merge_settings(s, json{{"geometry", {{"grid", json::array({json::array({{0.5, -0.5}})})}}}});
    // A malformed 1x1 grid is resampled to the stated size (zeros), never crashes.
    CHECK(t.geometry.grid.size() == 3 * 17 * 2);
}

TEST(saved_settings_never_keep_the_pattern)
{
    Settings s;
    s.geometry.enabled = true;
    s.geometry.barrel = 0.1f;
    s.geometry.pattern = "grid";
    s.geometry.pattern_focus = 3;
    std::string path = "/tmp/kestrel_test_pattern.json";
    CHECK(save_settings(path, s));
    Settings r;
    CHECK(load_settings(path, r));
    CHECK(r.geometry.pattern == "off");
    CHECK(r.geometry.pattern_focus == -1);
    CHECK_NEAR(r.geometry.barrel, 0.1, 1e-6);
    std::remove(path.c_str());
}
