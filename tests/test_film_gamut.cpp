// SPDX-License-Identifier: GPL-3.0-or-later
// Which colours a film can hold (film_gamut): what the display can show of
// them must reach it unchanged.
#include "gpu/gpu_context.hpp"
#include "test.hpp"

using namespace kestrel;

static pl_color_space space(pl_color_primaries p, pl_color_transfer t)
{
    pl_color_space c{};
    c.primaries = p;
    c.transfer = t;
    return c;
}

TEST(film_gamut_sdr)
{
    CHECK(film_gamut(space(PL_COLOR_PRIM_BT_709, PL_COLOR_TRC_BT_1886)) == PL_COLOR_PRIM_BT_709);
    CHECK(film_gamut(space(PL_COLOR_PRIM_BT_601_625, PL_COLOR_TRC_BT_1886)) == PL_COLOR_PRIM_BT_601_625);
    CHECK(film_gamut(space(PL_COLOR_PRIM_BT_2020, PL_COLOR_TRC_BT_1886)) == PL_COLOR_PRIM_BT_2020);
    // Not labelled at all: taken for BT.709, as libplacebo does.
    CHECK(film_gamut({}) == PL_COLOR_PRIM_BT_709);
}

TEST(film_gamut_hdr)
{
    pl_color_space c = space(PL_COLOR_PRIM_BT_2020, PL_COLOR_TRC_PQ);
    CHECK(film_gamut(c) == PL_COLOR_PRIM_BT_2020); // no mastering display given
    c.hdr.prim = *pl_raw_primaries_get(PL_COLOR_PRIM_DISPLAY_P3);
    c.hdr.prim.red.x += 0.0004f; // rounded in the metadata
    CHECK(film_gamut(c) == PL_COLOR_PRIM_DISPLAY_P3);
    // Metadata that looks wrong is not believed.
    c.hdr.prim = *pl_raw_primaries_get(PL_COLOR_PRIM_BT_709);
    CHECK(film_gamut(c) == PL_COLOR_PRIM_BT_2020);
    c.hdr.prim = {};
    c.hdr.prim.red = {0.1f, 0.9f};
    CHECK(film_gamut(c) == PL_COLOR_PRIM_BT_2020);
}

TEST(mastering_primaries_in_any_order)
{
    const pl_raw_primaries &p3 = *pl_raw_primaries_get(PL_COLOR_PRIM_DISPLAY_P3);
    const pl_cie_xy orders[3][3] = {{p3.red, p3.green, p3.blue}, {p3.green, p3.blue, p3.red}, {p3.blue, p3.red, p3.green}};
    for (const auto &points : orders) {
        pl_color_space c = space(PL_COLOR_PRIM_BT_2020, PL_COLOR_TRC_PQ);
        c.hdr.prim = mastering_primaries(points, p3.white);
        CHECK(film_gamut(c) == PL_COLOR_PRIM_DISPLAY_P3);
    }
    // Sent as 0, or nonsense: nothing known, so BT.2020.
    const pl_cie_xy none[3] = {}, same[3] = {p3.red, p3.red, p3.red};
    CHECK(mastering_primaries(none, {}).red.x == 0);
    CHECK(mastering_primaries(same, p3.white).red.x == 0);
    CHECK(mastering_primaries(orders[0], {}).red.x == 0);
}
