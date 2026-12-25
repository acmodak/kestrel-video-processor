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
    CHECK(m.compare.layout == "whole");
    m = merge_settings(m, {{"compare", {{"layout", "split"}}}});
    CHECK(m.compare.layout == "split");
    CHECK(merge_settings(s, {{"compare", {{"mode", "sideways"}}}}).compare.mode == "off");
    // Never saved: a restart never comes up split.
    Settings p = persistable(m);
    CHECK(p.compare.mode == "off");
    CHECK(p.compare.line);
    CHECK(p.compare.layout == "whole");
    auto sc = settings_schema();
    CHECK(sc["compare.mode"]["type"] == "choice");
    CHECK(sc["compare.layout"]["type"] == "choice");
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

TEST(settings_compare_original_has_all_processing_off)
{
    Settings a;
    a.display.peak_nits = 120;
    a.look.contrast = 0.3f;
    a.look.saturation = 0.2f;
    a.calibration.enabled = true;
    Settings b = compare_original(a);
    CHECK(!b.tonemap.enabled);
    CHECK_NEAR(b.tonemap.contrast_recovery, 0, 1e-6);
    CHECK(!b.look.any_adjust());
    CHECK(!b.scaling.deband);
    CHECK_NEAR(b.scaling.antiringing, 0, 1e-6);
    CHECK(!b.calibration.enabled);
    CHECK_NEAR(b.display.peak_nits, 120, 1e-6); // the same display
    CHECK(merge_settings(a, {{"compare", {{"mode", "original"}}}}).compare.mode == "original");
}

// ---- virtual inputs ----

static Settings with_inputs()
{
    return edit_settings(Settings{}, {{"input", {{"source", "decklink"}, {"virtual_inputs", {
        {"in01", {{"name", "Apple TV"}, {"port", "decklink:0"}}},
        {"in02", {{"name", "Console"}, {"port", "decklink:0"}, {"settings", {{"input", {{"game_mode", "on"}}}}}}},
        {"in03", {{"name", "Kodi"}, {"port", "kodi"}}}}}}}});
}
static nlohmann::json own(const Settings &s, const char *id) { return s.input.virtual_inputs.at(id).settings; }
static Settings pick(const Settings &s, const char *id) { return edit_settings(s, {{"input", {{"selected", id}}}}); }

TEST(virtual_inputs_keep_their_own_differences)
{
    Settings s = pick(with_inputs(), "in01");
    // One patch with both kinds of setting: Motion is this input's, geometry everyone's.
    s = edit_settings(s, {{"interp", {{"enabled", true}, {"flow_width", 640}}}, {"geometry", {{"barrel", 0.1}}}});
    CHECK(own(s, "in01") == nlohmann::json({{"interp", {{"enabled", true}}}}));
    CHECK(!s.interp.enabled && s.interp.flow_width == 640);
    CHECK_NEAR(s.geometry.barrel, 0.1, 1e-6);
    CHECK(effective_settings(s).interp.enabled);

    Settings c = pick(s, "in02");
    Settings e = effective_settings(c);
    CHECK(!e.interp.enabled && e.input.game_mode == "on");
    CHECK_NEAR(e.geometry.barrel, 0.1, 1e-6);
    CHECK(c.input.source == "decklink");

    // Back to the shared value: no longer a difference.
    s = edit_settings(pick(c, "in01"), {{"interp", {{"enabled", false}}}});
    CHECK(own(s, "in01").empty());
    // Repeating the value in use changes nothing.
    CHECK(nlohmann::json(edit_settings(c, {{"input", {{"game_mode", "on"}}}})) == nlohmann::json(c));
    // A null in a patch drops one difference.
    c = edit_settings(c, {{"input", {{"virtual_inputs", {{"in02", {{"settings", {{"input", {{"game_mode", nullptr}}}}}}}}}}}});
    CHECK(own(c, "in02").empty() && effective_settings(c).input.game_mode == "auto");
}

TEST(virtual_inputs_shared_changes_reach_the_others)
{
    Settings s = with_inputs();
    CHECK(s.input.selected.empty());
    s = edit_settings(s, {{"look", {{"contrast", 0.25}}}}); // nothing selected: shared
    CHECK_NEAR(effective_settings(pick(s, "in01")).look.contrast, 0.25, 1e-6);
    s = edit_settings(pick(s, "in01"), {{"look", {{"contrast", 0.5}}}});
    CHECK_NEAR(effective_settings(pick(s, "in02")).look.contrast, 0.25, 1e-6);
    // Restoring a backup goes to the shared settings, whatever is selected.
    s = edit_settings(s, {{"look", {{"contrast", -0.25}}}}, true);
    CHECK_NEAR(s.look.contrast, -0.25, 1e-6);
    CHECK_NEAR(effective_settings(s).look.contrast, 0.5, 1e-6);
    // ... and puts inputs back as they were, not mixed with what they have now.
    s = edit_settings(s, {{"input", {{"virtual_inputs", {{"in01", {{"name", "Apple TV"}, {"port", "decklink:0"},
        {"settings", {{"interp", {{"enabled", true}}}}}}}}}}}}, true);
    CHECK(own(s, "in01") == nlohmann::json({{"interp", {{"enabled", true}}}}));
}

TEST(virtual_inputs_saved_for_all)
{
    Settings saved = edit_settings(pick(with_inputs(), "in01"), {{"interp", {{"enabled", true}}}});
    Settings s = edit_settings(saved, {{"look", {{"contrast", 0.5}}}});
    s = share_input_changes(s, saved);
    CHECK_NEAR(s.look.contrast, 0.5, 1e-6);
    CHECK(own(s, "in01") == nlohmann::json({{"interp", {{"enabled", true}}}})); // saved before: stays its own
    CHECK(!s.interp.enabled);
}

TEST(virtual_inputs_follow_the_source)
{
    Settings s = pick(with_inputs(), "in03");
    CHECK(s.input.source == "kodi");
    s = edit_settings(s, {{"input", {{"source", "file"}, {"path", "/films/a.mkv"}}}});
    CHECK(s.input.selected == "in03" && s.input.path == "/films/a.mkv"); // a film started from Kodi
    CHECK(pick(s, "in03").input.source == "file");                       // choosing it again doesn't stop the film
    s = pick(s, "in01");
    CHECK(s.input.source == "decklink");
    CHECK(edit_settings(s, {{"input", {{"source", "file"}}}}).input.selected == "in03");
    for (const char *src : {"patterns", "idle"})
        CHECK(edit_settings(s, {{"input", {{"source", src}}}}).input.selected == "in01");
    // Two inputs on the port: no guess. Another device: neither fits.
    Settings k = pick(s, "in03");
    CHECK(edit_settings(k, {{"input", {{"source", "decklink"}}}}).input.selected.empty());
    CHECK(edit_settings(s, {{"input", {{"decklink_device", 1}}}}).input.selected.empty());
    // The input in use is moved to another port, then deleted.
    s = edit_settings(s, {{"input", {{"virtual_inputs", {{"in01", {{"port", "v4l2:/dev/video2"}}}}}}}});
    CHECK(s.input.source == "v4l2" && s.input.v4l2_device == "/dev/video2" && s.input.selected == "in01");
    s = edit_settings(s, {{"input", {{"virtual_inputs", {{"in01", nullptr}}}}}});
    CHECK(s.input.selected.empty() && s.input.virtual_inputs.size() == 2 && s.input.source == "v4l2");
    bool refused = false;
    try { pick(s, "in99"); } catch (const std::exception &) { refused = true; }
    CHECK(refused);
}

TEST(virtual_inputs_switching_is_not_a_change_to_save)
{
    Settings saved = pick(with_inputs(), "in01"), s = pick(saved, "in03");
    CHECK(nlohmann::json(keep_watching(saved, s)) == nlohmann::json(s));
    s = edit_settings(s, {{"look", {{"contrast", 0.5}}}});
    Settings back = keep_watching(saved, s);
    CHECK(back.input.source == "kodi" && back.input.selected == "in03" && own(back, "in03").empty());
    // Without virtual inputs the source counts as before.
    Settings a, b;
    b.input.source = "file";
    CHECK(keep_watching(a, b).input.source == a.input.source);
}

TEST(virtual_inputs_are_checked)
{
    std::string name(39, 'x');
    name += "\xC3\xA9"; // e acute across the 40-byte limit
    Settings s = merge_settings(Settings{}, {{"input", {{"virtual_inputs", {
        {"a", {{"name", name}, {"port", "decklink:0"}, {"settings", {{"look", {{"contrast", "high"}, {"nope", 1}, {"shadows", 0.5}}},
                                                                    {"geometry", {{"barrel", 0.2}}}}}}},
        {"b", {{"name", " "}, {"port", "v4l2:/dev/video0"}, {"settings", 5}}},
        {"BAD id", {{"name", "x"}, {"port", "kodi"}}},
        {"c", {{"name", "x"}, {"port", "decklink:x"}}}}}}}});
    CHECK(s.input.virtual_inputs.size() == 2);
    CHECK(s.input.virtual_inputs.at("a").name == std::string(39, 'x'));
    CHECK(own(s, "a") == nlohmann::json({{"look", {{"shadows", 0.5}}}}));
    CHECK(s.input.virtual_inputs.at("b").name == "b" && own(s, "b").empty());
    CHECK(!nlohmann::json(s).dump().empty());
    // Out of range values are clamped when used; the document survives a save.
    s = edit_settings(s, {{"input", {{"virtual_inputs", {{"a", {{"settings", {{"look", {{"shadows", 9}}}}}}}}}, {"selected", "a"}}}});
    CHECK_NEAR(effective_settings(s).look.shadows, 1.0, 1e-6);
    std::string path = "/tmp/kestrel_test_virtual_inputs.json";
    CHECK(save_settings(path, s));
    Settings r;
    CHECK(load_settings(path, r));
    CHECK(nlohmann::json(r) == nlohmann::json(persistable(s)));
    std::remove(path.c_str());
    // Every per-input path is a real setting.
    const nlohmann::json all = Settings{};
    for (auto &p : per_input_paths()) {
        const size_t dot = p.find('.');
        CHECK(all.at(p.substr(0, dot)).contains(p.substr(dot + 1)));
    }
}

TEST(settings_aspect_lock)
{
    Settings s = merge_settings(Settings{}, {{"aspect", {{"lock", "ratio"}, {"lock_ratio", 9}}}});
    CHECK(s.aspect.lock == "ratio");
    CHECK_NEAR(s.aspect.lock_ratio, 3.0, 1e-6);
    CHECK(merge_settings(s, {{"aspect", {{"lock", "sideways"}}}}).aspect.lock == "auto");
    // One film's lock is not saved; one that is to stay is.
    CHECK(persistable(s).aspect.lock == "auto");
    CHECK(nlohmann::json(persistable(s)) == nlohmann::json(persistable(Settings{})));
    s.aspect.lock_keep = true;
    CHECK(persistable(s).aspect.lock == "ratio");
    CHECK_NEAR(persistable(s).aspect.lock_ratio, 3.0, 1e-6);
}
