// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/aspect_lock.hpp"
#include "geometry/placement.hpp"
#include "test.hpp"

using namespace kestrel;

static constexpr float kHd = 16.0f / 9.0f;

TEST(area_for_ratio_gives_that_ratio)
{
    for (float r : {1.33f, 1.66f, 1.7778f, 1.85f, 2.0f, 2.39f, 2.76f}) {
        const ActiveArea a = area_for_ratio(r, kHd);
        CHECK_NEAR(a.aspect(kHd), r, 1e-3);
        CHECK_NEAR(a.top, a.bottom, 1e-6);
        CHECK_NEAR(a.left, a.right, 1e-6);
        CHECK(a.top >= -1e-4f && a.left >= 0);
    }
    // A cropped file (stored 2.40) locked to 1.78: black above and below, sides whole.
    const ActiveArea a = area_for_ratio(1.78f, 2.4f);
    CHECK_NEAR(a.aspect(2.4f), 1.78, 1e-3);
    CHECK(a.top < 0 && a.left == 0);
}

TEST(lock_auto_and_ratio)
{
    AspectLock l;
    ActiveArea scope = area_for_ratio(2.39f, kHd);
    scope.has_subtitles = true;
    CHECK(l.update("auto", 2.0f, scope, kHd, 0) == scope);
    // Locked: an IMAX scene opening up changes nothing; subtitles still reported.
    CHECK_NEAR(l.update("ratio", 2.39f, ActiveArea{}, kHd, 1).aspect(kHd), 2.39, 1e-3);
    ActiveArea a = l.update("ratio", 1.85f, scope, kHd, 2);
    CHECK_NEAR(a.aspect(kHd), 1.85, 1e-3);
    CHECK(a.has_subtitles);
}

// Feeds a shape for `seconds` at 24 fps; returns the shape shown last.
static float feed(AspectLock &l, double &t, const ActiveArea &a, double seconds)
{
    float r = 0;
    for (int i = 0; i < int(seconds * 24); i++, t += 1.0 / 24)
        r = l.update("widen", 0, a, kHd, t).aspect(kHd);
    return r;
}

TEST(lock_widen_only_goes_wider)
{
    AspectLock l;
    double t = 0;
    const ActiveArea full, imax = area_for_ratio(1.90f, kHd), scope = area_for_ratio(2.39f, kHd);
    CHECK_NEAR(feed(l, t, full, 5), kHd, 1e-3);   // a 16:9 logo
    CHECK_NEAR(feed(l, t, scope, 1), kHd, 1e-3);  // not yet
    CHECK_NEAR(feed(l, t, scope, 2), 2.39, 1e-3); // the film
    CHECK_NEAR(feed(l, t, imax, 60), 2.39, 1e-3); // stays
    CHECK_NEAR(feed(l, t, full, 60), 2.39, 1e-3);
    l.reset(); // the next film
    CHECK_NEAR(feed(l, t, full, 5), kHd, 1e-3);
}

TEST(lock_widen_ignores_logos_titles_and_dark_scenes)
{
    AspectLock l;
    double t = 0;
    const ActiveArea scope = area_for_ratio(2.39f, kHd);
    feed(l, t, scope, 5);
    ActiveArea logo; // bars all round: a logo or credits on black
    logo.top = logo.bottom = 0.35f;
    logo.left = logo.right = 0.1f;
    feed(l, t, logo, 10);
    CHECK_NEAR(feed(l, t, scope, 1), 2.39, 1e-3);
    ActiveArea dark; // a lit strip across a dark scene: 3.5:1
    dark.top = dark.bottom = 0.25f;
    feed(l, t, dark, 10);
    CHECK_NEAR(feed(l, t, scope, 1), 2.39, 1e-3);
    // Two short glimpses across a seek are not two seconds.
    AspectLock m;
    m.update("widen", 0, scope, kHd, 10);
    CHECK_NEAR(m.update("widen", 0, scope, kHd, 500).aspect(kHd), 2.39, 1e-3);
    CHECK_NEAR(m.update("widen", 0, ActiveArea{}, kHd, 500.04).aspect(kHd), kHd, 1e-3);
}

TEST(lock_placement_on_a_scope_screen)
{
    AspectSettings a;
    a.screen_aspect = 2.4f;
    a.lock = "ratio";
    a.auto_detect = false; // works without detection too
    GeometrySettings g;
    PlacementInput in;
    in.active = area_for_ratio(2.4f, kHd);
    Placement p = compute_placement(in, a, g);
    CHECK_NEAR(p.src.h(), 1600, 1.0); // top and bottom cut
    CHECK_NEAR(p.dst.w(), 3840, 1.0); // the screen filled
    in.active = area_for_ratio(1.85f, kHd);
    p = compute_placement(in, a, g);
    CHECK_NEAR(p.dst.h(), 1600, 1.0);
    CHECK_NEAR(p.dst.w(), 1600 * 1.85, 2.0); // full height between side masks
}

TEST(lock_placement_taller_than_a_cropped_file)
{
    // A 2.40 file locked to 1.78 on a scope screen: smaller, true shape, nothing cut.
    AspectSettings a;
    a.screen_aspect = 2.4f;
    a.lock = "ratio";
    GeometrySettings g;
    PlacementInput in;
    in.src_h = 1600;
    in.active = area_for_ratio(kHd, 2.4f);
    for (const char *mode : {"fit", "nls", "crop_fill"}) {
        a.mode = mode;
        const Placement p = compute_placement(in, a, g);
        CHECK(p.src.y0 >= -0.01f && p.src.y1 <= 1600.01f);
        CHECK(p.src.w() > 0 && p.src.h() > 0);
    }
    a.mode = "fit";
    const Placement p = compute_placement(in, a, g);
    CHECK_NEAR(p.src.w(), 3840, 0.5);
    CHECK_NEAR(p.src.h(), 1600, 0.5);
    CHECK_NEAR(p.dst.w() / p.dst.h(), 2.4, 1e-2);
    CHECK_NEAR(p.dst.w(), 1600 * kHd, 2.0);
}
