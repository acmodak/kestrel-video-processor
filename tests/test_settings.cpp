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
    CHECK(m.tonemap.curve == "kestrel");          // unknown choice -> default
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

TEST(settings_zone_convergence_round_trip_and_resample)
{
    Settings s;
    s.geometry.conv_cols = 3;
    s.geometry.conv_rows = 3;
    s.geometry.conv.assign(3 * 3 * 4, 0.0f);
    s.geometry.conv[(1 * 3 + 2) * 4 + 3] = 1.5f; // middle row, right column: blue dy
    s.sanitize();
    nlohmann::json j = s;
    CHECK(j["geometry"]["conv"].size() == 3);
    CHECK(j["geometry"]["conv"][1][2].size() == 4);
    Settings r = j.get<Settings>();
    CHECK(r.geometry.conv.size() == 36);
    CHECK_NEAR(r.geometry.conv[(1 * 3 + 2) * 4 + 3], 1.5, 1e-6);
    CHECK(r.geometry.any_correction() == false); // correction is off
    r.geometry.enabled = true;
    CHECK(r.geometry.any_correction());
    // A denser grid keeps the shift at the same place on the screen.
    Settings d = merge_settings(r, {{"geometry", {{"conv_cols", 5}, {"conv_rows", 3}}}});
    CHECK(d.geometry.conv.size() == size_t(5 * 3 * 4));
    CHECK_NEAR(d.geometry.conv[(1 * 5 + 4) * 4 + 3], 1.5, 1e-6);
    CHECK_NEAR(d.geometry.conv[(1 * 5 + 3) * 4 + 3], 0.75, 1e-6);
    // Out of range values are clamped; a bad size turns zones off or into range.
    Settings c = merge_settings(d, {{"geometry", {{"conv_cols", 40}, {"conv_rows", 2}}}});
    CHECK(c.geometry.conv_cols == 9 && c.geometry.conv_rows == 3);
    Settings o = merge_settings(d, {{"geometry", {{"conv_cols", 0}}}});
    CHECK(o.geometry.conv_cols == 0 && o.geometry.conv_rows == 0 && o.geometry.conv.empty());
}

TEST(settings_persistable_drops_live_choices)
{
    Settings s;
    s.geometry.pattern = "convergence";
    s.geometry.pattern_focus = 1004;
    s.calibration.generator = "resolve";
    s.subtitles.track = 3;
    s.input.source = "patterns";
    Settings p = persistable(s);
    CHECK(p.geometry.pattern == "off");
    CHECK(p.geometry.pattern_focus == -1);
    CHECK(p.calibration.generator == "off");
    CHECK(p.subtitles.track == -1);
    CHECK(p.input.source == "patterns"); // a choice of input is kept
}

TEST(settings_pattern_choices)
{
    Settings s = merge_settings(Settings{}, {{"input", {{"source", "patterns"}, {"pattern", "sharpness"},
                                                       {"pattern_signal", "hdr10"}, {"pattern_level", 150}}}});
    CHECK(s.input.source == "patterns");
    CHECK(s.input.pattern == "sharpness");
    CHECK(s.input.pattern_signal == "hdr10");
    CHECK_NEAR(s.input.pattern_level, 100, 1e-6);
    Settings b = merge_settings(s, {{"input", {{"pattern", "nonsense"}}}});
    CHECK(b.input.pattern == "black_clipping");
}

TEST(settings_capture_port_names)
{
    nlohmann::json patch = {{"input", {{"port_names", {{"decklink:0", "Apple TV"},
                                                       {"v4l2:/dev/video0", std::string(60, 'x')},
                                                       {"bogus", "kept?"},
                                                       {"decklink:1", ""}}},
                                       {"signal_grace_s", 50}}}};
    Settings s = merge_settings(Settings{}, patch);
    CHECK(s.input.port_names.size() == 2);
    CHECK(s.input.port_names["decklink:0"] == "Apple TV");
    CHECK(s.input.port_names["v4l2:/dev/video0"].size() == 40);
    CHECK(s.input.signal_grace_s == 10.0f);
    // A null in a patch removes a name (JSON merge patch).
    Settings t = merge_settings(s, {{"input", {{"port_names", {{"decklink:0", nullptr}}}}}});
    CHECK(t.input.port_names.count("decklink:0") == 0);
    CHECK(t.input.port_names.size() == 1);
    // testcapture is accepted (kestreld -i testcapture) but not offered in the UI.
    Settings u = merge_settings(Settings{}, {{"input", {{"source", "testcapture"}}}});
    CHECK(u.input.source == "testcapture");
    CHECK(settings_schema()["input.source"]["options"].dump().find("testcapture") == std::string::npos);
}

TEST(settings_compare_is_live_only)
{
    Settings s;
    CHECK(s.compare.mode == "off");
    Settings m = merge_settings(s, {{"compare", {{"mode", "held"}, {"split", 2.0}, {"line", false}}}});
    CHECK(m.compare.mode == "held");
    CHECK_NEAR(m.compare.split, 0.95, 1e-6); // clamped
    CHECK(!m.compare.line);
    CHECK(merge_settings(s, {{"compare", {{"mode", "sideways"}}}}).compare.mode == "off");
    // Never saved: a restart never comes up split.
    Settings p = persistable(m);
    CHECK(p.compare.mode == "off");
    CHECK(p.compare.line);
    auto sc = settings_schema();
    CHECK(sc["compare.mode"]["type"] == "choice");
    CHECK(sc["compare.split"]["type"] == "float");
    CHECK(sc["compare.line"]["type"] == "bool");
}

TEST(settings_compare_side_b_takes_picture_settings_only)
{
    Settings a, held;
    a.display.peak_nits = 120;
    a.display.output = "hdr10";
    a.tonemap.curve = "kestrel";
    a.tonemap.knee = 0.5f;
    a.tonemap.scene_target = 30;
    a.look.contrast = 0.3f;
    a.aspect.mode = "nls";
    held.display.peak_nits = 60;     // not B's to change: one display
    held.display.output = "sdr_bt709";
    held.tonemap.curve = "bt2390";
    held.tonemap.knee = 0.7f;
    held.tonemap.scene_target = 80;  // the tracker's: shared with A
    held.look.contrast = -0.2f;
    held.scaling.upscaler = "spline36";
    held.calibration.enabled = true;
    held.calibration.lut3d_path = "/tmp/b.cube";
    held.aspect.mode = "fit";
    Settings b = compare_side_b(a, held);
    CHECK_NEAR(b.display.peak_nits, 120, 1e-6);
    CHECK(b.display.output == "hdr10");
    CHECK(b.tonemap.curve == "bt2390");
    CHECK_NEAR(b.tonemap.knee, 0.7, 1e-6);
    CHECK_NEAR(b.tonemap.scene_target, 30, 1e-6);
    CHECK_NEAR(b.look.contrast, -0.2, 1e-6);
    CHECK(b.scaling.upscaler == "spline36");
    CHECK(b.calibration.enabled);
    CHECK(b.calibration.lut3d_path == "/tmp/b.cube");
    CHECK(b.aspect.mode == "nls");
}
