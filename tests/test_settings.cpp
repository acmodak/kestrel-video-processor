// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/settings.hpp"
#include "test.hpp"

using namespace kestrel;

TEST(settings_round_trip_json)
{
    Settings s;
    s.display.peak_nits = 84;
    s.aspect.mode = "nls";
    s.geometry.points[3][1] = 0.01f;
    nlohmann::json j = s;
    Settings r = j.get<Settings>();
    CHECK_NEAR(r.display.peak_nits, 84, 1e-6);
    CHECK(r.aspect.mode == "nls");
    CHECK_NEAR(r.geometry.points[3][1], 0.01, 1e-6);
}

TEST(settings_merge_and_sanitize)
{
    Settings s;
    nlohmann::json patch = {{"display", {{"peak_nits", 999999}}},
                            {"tonemap", {{"curve", "nonsense"}}},
                            {"interp", {{"enabled", true}}}};
    Settings m = merge_settings(s, patch);
    CHECK_NEAR(m.display.peak_nits, 10000, 1e-3); // clamped
    CHECK(m.tonemap.curve == "spline");           // unknown choice -> default
    CHECK(m.interp.enabled);
    CHECK(m.aspect.mode == s.aspect.mode);        // untouched fields kept
}

TEST(settings_schema_lists_fields)
{
    auto sc = settings_schema();
    CHECK(sc.contains("display.peak_nits"));
    CHECK(sc["interp.mode"]["type"] == "choice");
}

TEST(settings_audio_section)
{
    Settings s;
    Settings m = merge_settings(s, {{"audio", {{"device", "hdmi:CARD=NVidia,DEV=0"}, {"delay_ms", 9000}}}});
    CHECK(m.audio.device == "hdmi:CARD=NVidia,DEV=0");
    CHECK(m.audio.passthrough);
    CHECK_NEAR(m.audio.delay_ms, 500, 1e-6); // clamped
}
