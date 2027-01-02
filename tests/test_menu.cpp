// SPDX-License-Identifier: GPL-3.0-or-later
// On-screen menu: navigation, value changes as settings patches, tracks, info.
#include "core/settings.hpp"
#include "osd/menu.hpp"
#include "osd/osd_render.hpp"
#include "test.hpp"

#include <algorithm>
#include <cstdio>

using namespace kestrel;
using json = nlohmann::json;

struct Rig {
    Menu m;
    json settings = Settings{};
    json schema = settings_schema();
    // Open a page from the main one by its name.
    void open(const std::string &label)
    {
        key("menu");
        page(label);
        key("ok");
    }
    // Choose a page in the list on the left.
    void page(const std::string &label)
    {
        auto at = [&] {
            for (const auto &l : view().pages)
                if (l.selected)
                    return l.label;
            return std::string();
        };
        for (size_t i = 0; i < 20 && at() != label; i++)
            key("down");
        CHECK(at() == label);
    }
    void go(const std::string &label)
    {
        for (size_t i = 0; i < 40 && selected().label != label; i++)
            key("down");
        CHECK(selected().label == label);
    }
    MenuLine selected() const
    {
        for (const auto &l : view().lines)
            if (l.selected)
                return l;
        return {};
    }
    json status = {{"tracks", {{"audio", json::array({{{"id", 1}, {"lang", "eng"}, {"codec", "truehd"}, {"channels", 8}},
                                                     {{"id", 2}, {"lang", "jpn"}, {"codec", "ac3"}, {"channels", 6}}})},
                               {"subtitles", json::array({{{"id", 3}, {"lang", "eng"}, {"codec", "subrip"}},
                                                         {{"id", 4}, {"lang", "eng"}, {"codec", "subrip"}, {"forced", true}}})},
                               {"audio_current", 1}, {"subtitle_current", -1}}}};
    json key(const std::string &k)
    {
        json patch;
        m.key(k, settings, schema, status, &patch);
        if (!patch.is_null())
            settings = json(merge_settings(settings.get<Settings>(), patch));
        return patch;
    }
    MenuView view() const { return m.view(settings, schema, status); }
};

TEST(menu_keys_pass_through_when_closed)
{
    Rig r;
    json patch;
    CHECK(!r.m.key("left", r.settings, r.schema, r.status, &patch)); // seeking, not the menu
    CHECK(!r.m.open());
    CHECK(r.m.key("menu", r.settings, r.schema, r.status, &patch));
    CHECK(r.m.open());
    CHECK(r.view().title == "Watch");
    CHECK(r.view().pages[0].selected && r.view().lines[0].label == "Brightness");
    CHECK(!r.view().lines[0].selected); // the list has the keys
    r.key("menu");
    CHECK(!r.m.open());
    for (const char *k : {"save", "undo", "ok"}) // only in the menu
        CHECK(!r.m.key(k, r.settings, r.schema, r.status, &patch));
}

TEST(menu_changes_numbers_with_steps_and_limits)
{
    Rig r;
    r.open("Tone mapping");
    r.go("Brightness");
    r.key("right");
    r.key("right");
    CHECK_NEAR(r.settings["tonemap"]["brightness"].get<double>(), 0.2, 1e-6);
    CHECK(r.selected().value == "0.2 stops");
    for (int i = 0; i < 40; i++)
        r.key("left");
    CHECK_NEAR(r.settings["tonemap"]["brightness"].get<double>(), -2.0, 1e-6); // schema minimum
    r.key("up");            // Tone mapping
    r.key("ok");
    CHECK(r.settings["tonemap"]["enabled"] == false);
    CHECK(r.view().lines[0].value == "Off");
    r.key("back");          // to the list, Tone mapping still selected
    CHECK(r.view().title == "Tone mapping" && r.view().pages.size() > 5);
    CHECK(r.selected().label.empty());
    r.key("back");
    CHECK(!r.m.open());
}

TEST(menu_choices_and_presets_wrap)
{
    Rig r;
    r.open("Shape");
    r.go("Other film shapes");
    r.key("left");          // fit -> crop_fill (wraps)
    CHECK(r.settings["aspect"]["mode"] == "crop_fill");
    CHECK(r.selected().value == "Fill, cut the edges"); // as in the web UI
    r.go("Your screen");
    r.key("right");
    CHECK_NEAR(r.settings["aspect"]["screen_aspect"].get<double>(), 1.85, 1e-6);
    r.settings["aspect"]["screen_aspect"] = 2.38; // typed in the web UI: off the presets
    r.key("right");
    CHECK_NEAR(r.settings["aspect"]["screen_aspect"].get<double>(), 2.37, 1e-6); // nearest first
}

TEST(menu_cycles_tracks_through_off)
{
    Rig r;
    r.open("Subtitles and audio");
    CHECK(r.view().lines[0].value == "Off");
    CHECK(r.view().lines[1].value == "ENG truehd 7.1");
    json p = r.key("right");
    CHECK(p["subtitles"]["track"] == 3);
    r.status["tracks"]["subtitle_current"] = 3;
    p = r.key("right");
    CHECK(p["subtitles"]["track"] == 4);
    r.status["tracks"]["subtitle_current"] = 4;
    CHECK(r.view().lines[0].value == "ENG subrip forced");
    p = r.key("right");
    CHECK(p["subtitles"]["track"] == -2); // round to Off
    r.key("down");
    p = r.key("left");
    CHECK(p["audio"]["track"] == 2);
}

TEST(menu_leaves_out_what_does_nothing)
{
    Rig r;
    auto has = [&](const std::string &label) {
        for (const auto &l : r.view().lines)
            if (l.label == label)
                return true;
        return false;
    };
    r.open("Shape");
    CHECK(!has("Leave the middle alone") && !has("Keep for the next film"));
    r.settings["aspect"]["mode"] = "nls";
    r.settings["aspect"]["lock"] = "widen";
    CHECK(has("Leave the middle alone") && has("Keep for the next film"));
    r.settings["aspect"]["projector_zoom"] = true; // the lens does it: nothing to choose
    CHECK(!has("Your screen") && !has("Other film shapes") && !has("Leave the middle alone"));
    r.settings["aspect"]["projector_zoom"] = false;
    CHECK(has("Your screen") && has("Other film shapes"));
    r.go("Cut a little first");
    r.settings["aspect"]["mode"] = "fit"; // changed from the web page while selected
    r.key("down");
    CHECK(!r.selected().label.empty());
    r.key("back");
    r.key("back");
    r.open("Motion");
    CHECK(!has("All or nothing"));
    r.settings["interp"]["adapt_seconds"] = 5.0;
    CHECK(has("All or nothing"));
}

TEST(menu_saves)
{
    Rig r;
    r.status["unsaved"] = true;
    r.open("Watch");
    r.go("Save changes");
    CHECK(r.selected().value == "Not saved" && r.view().unsaved);
    CHECK(r.m.take_action().empty());
    CHECK(r.key("ok").is_null() && r.m.open());
    CHECK(r.m.take_action() == "save" && r.m.take_action().empty()); // once
    r.go("Undo all changes");
    r.key("ok");
    CHECK(r.m.take_action() == "revert");
    r.key("save"); // the green button, on any line
    CHECK(r.m.take_action() == "save");
    r.status["unsaved"] = false;
    r.go("Save changes");
    CHECK(r.selected().value == "All saved");
}

// A changed line is marked, says what was saved and goes back to it.
TEST(menu_marks_and_undoes_changes)
{
    Rig r;
    auto sync = [&] { r.status["kept"] = r.settings; };
    r.status["saved"] = r.settings;
    sync();
    r.open("Tone mapping");
    r.go("Curve");
    r.key("ok");
    r.go("Knee");
    CHECK(!r.selected().changed && r.view().help2.empty() && !r.view().help.empty());
    CHECK(r.key("undo").is_null());
    r.key("right");
    sync();
    CHECK(r.selected().changed);
    CHECK(r.view().help2.find("0.50") != std::string::npos);
    CHECK(r.selected().level > 0 && r.selected().level < 1);
    r.key("back");
    CHECK(r.selected().label == "Curve" && r.selected().changed); // the page inside it
    r.key("back");
    for (const auto &l : r.view().pages)
        CHECK(l.changed == (l.label == "Tone mapping"));
    r.key("ok");
    r.key("ok");
    CHECK(r.selected().label == "Knee"); // where it was
    CHECK_NEAR(r.key("undo")["tonemap"]["knee"].get<double>(), 0.5, 1e-6);
    sync();
    CHECK(!r.selected().changed);
    // A shape lock goes back with its ratio.
    Rig l;
    l.settings["aspect"]["lock"] = "ratio";
    l.settings["aspect"]["lock_ratio"] = 2.2;
    l.status["saved"] = l.status["kept"] = l.settings;
    l.open("Shape");
    l.go("If the shape changes");
    l.key("right");
    l.status["kept"] = l.settings;
    CHECK(l.selected().changed);
    const json p = l.key("undo");
    CHECK(p["aspect"]["lock"] == "ratio");
    CHECK_NEAR(p["aspect"]["lock_ratio"].get<double>(), 2.2, 1e-6);
}

TEST(menu_profiles)
{
    Rig r;
    r.key("profiles"); // straight there
    CHECK(r.view().title == "Profiles" && r.view().lines.size() == 1);
    CHECK(r.key("ok").is_null() && r.m.take_action().empty());
    r.key("profiles"); // the same key closes it
    CHECK(!r.m.open());
    json list = json::array();
    for (int i = 0; i < 30; i++)
        list.push_back({{"name", "Profile " + std::to_string(i)}, {"active", i == 2}});
    r.status["profiles"] = list;
    r.key("profiles");
    CHECK(int(r.view().lines.size()) == Menu::kMaxRows);
    CHECK(!r.view().above && r.view().below);
    r.go("Profile 2");
    CHECK(r.selected().value == "In use");
    r.key("up"); r.key("up"); r.key("up"); // round to the last
    CHECK(r.selected().label == "Profile 29" && r.view().above && !r.view().below);
    r.key("ok");
    CHECK(r.m.take_action() == "profile:Profile 29" && r.m.open());
    // One deleted meanwhile: still on a line.
    r.status["profiles"] = json::array({{{"name", "Day"}, {"active", false}}});
    r.key("down");
    CHECK(r.selected().label == "Day");
}

TEST(menu_test_patterns)
{
    Rig r;
    r.key("patterns");
    CHECK(r.view().lines[0].label == "Signal");
    r.go("Black clipping");
    CHECK(!r.view().help.empty());
    r.key("ok");
    CHECK(r.m.take_action() == "pattern:black_clipping");
    CHECK(!r.m.open()); // out of the way
    r.settings["input"]["source"] = "patterns";
    r.settings["input"]["pattern"] = "black_clipping";
    r.key("patterns");
    CHECK(r.selected().label == "Black clipping" && r.selected().value == "Showing");
    r.go("Back to the picture");
    r.key("ok");
    CHECK(r.m.take_action() == "patterns:off");
}

// Every page with every line showing fits the screen, and every setting says
// what it does, in one line.
TEST(menu_pages_fit_the_screen)
{
    Rig r;
    r.settings["aspect"]["mode"] = "nls";
    r.settings["aspect"]["lock"] = "widen";
    r.settings["interp"]["adapt_seconds"] = 5.0;
    r.settings["scaling"]["upscale"] = true;
    r.settings["compare"]["layout"] = "split";
    r.settings["input"]["source"] = "patterns";
    r.settings["input"]["virtual_inputs"] = {{"in01", {{"name", "Apple TV"}, {"port", "decklink:0"}}}};
    r.key("menu");
    const MenuView first = r.view();
    CHECK(int(first.pages.size()) <= Menu::kMaxRows && first.pages.size() == 11);
    auto check_lines = [&] {
        CHECK(!r.view().above && !r.view().below);
        const size_t n = r.view().lines.size();
        for (size_t i = 0; i < n; i++) {
            const MenuLine l = r.selected();
            if (!l.link && l.label != "Close" && r.view().help.empty())
                std::printf("no help: %s\n", l.label.c_str());
            CHECK(l.link || l.label == "Close" || !r.view().help.empty());
            CHECK(r.view().help.size() <= 72);
            r.key("down");
        }
    };
    for (const auto &pg : first.pages) {
        if (pg.label == "Information" || pg.label == "Profiles")
            continue;
        r.page(pg.label);
        r.key("ok");
        CHECK(r.view().title == pg.label && r.view().pages.empty());
        check_lines();
        if (pg.label == "Tone mapping") {
            r.go("Curve");
            r.key("ok");
            check_lines();
            r.key("back");
        }
        r.key("back");
    }
}

TEST(menu_info_pages_and_info_key)
{
    Rig r;
    r.status["source"] = {{"width", 3840}, {"height", 2160}, {"fps", 23.976}, {"hdr", true},
                          {"max_cll", 1000.0}, {"max_fall", 400.0}, {"mastering_nits", 4000.0}};
    r.status["tone"] = {{"frame_peak_nits", 950.0}, {"target_peak_nits", 800.0}, {"frame_average_nits", 20.0}};
    json hist = json::array();
    for (int i = 0; i < 128; i++)
        hist.push_back(i == 0 ? 90000 : i);
    r.status["histogram"] = hist;
    r.key("info");
    MenuView v = r.view();
    CHECK(v.title == "Information: Overview");
    CHECK(v.lines[0].value.find("3840x2160") != std::string::npos);
    CHECK(v.lines[0].info && v.graph.bins.empty());
    CHECK(r.key("right").is_null()); // the next page; nothing changes
    CHECK(r.view().title == "Information: Signal");
    r.key("right");
    v = r.view();
    CHECK(v.title == "Information: Brightness");
    CHECK(v.graph.bins.size() == 128 && v.graph.bins[127] == 1.0f);
    CHECK(v.graph.frame_peak > 0.7f && v.graph.frame_peak < 0.76f); // 950 nits in PQ
    r.key("right");
    CHECK(r.view().title == "Information: Performance");
    r.key("back");           // to the list of pages
    CHECK(r.m.open() && !r.view().pages.empty());
    r.key("info");
    CHECK(r.m.open() && r.view().pages.empty());
    CHECK(r.view().title == "Information: Overview");
    r.key("info");           // the same key closes it
    CHECK(!r.m.open());
    r.status = json::object(); // nothing known yet
    for (int i = 0; i < 4; i++) {
        r.key("info");
        r.key("right");
        CHECK(!r.view().title.empty());
        r.key("info");
    }
}

// With everything there is to tell, the information pages still fit, and the
// overview has the main lines.
TEST(menu_info_pages_fit_when_full)
{
    Rig r;
    r.status = {{"source", {{"width", 3840}, {"height", 2160}, {"fps", 59.94}, {"hdr", true}, {"signal", "none"}}},
                {"capture", {{"card", "DeckLink 8K Pro"}, {"format", "10-bit RGB"}, {"temp_c", 55}, {"missed", 2}}},
                {"output", {{"width", 3840}, {"height", 2160}, {"refresh", 119.88}, {"gpu", "RTX"}, {"display", "JVC"}}},
                {"tone", {{"frame_peak_nits", 950.0}, {"target_peak_nits", 800.0}}},
                {"aspect", {{"ratio", 2.39}, {"top", 277}, {"bottom", 277}}},
                {"counters", {{"synthesized", 10}, {"dropped", 1}}},
                {"delay", {{"total_ms", 40.0}, {"worst_ms", 44.0}}},
                {"timings_ms", {{"gpu", {{"per_refresh", 3.0}, {"budget", 8.3}}}}},
                {"ai_upscaling", {{"setting", "auto"}, {"state", "idle"}}},
                {"clock", {{"mode", "capture"}, {"drift_ppm", -12.0}}}, {"histogram", json(std::vector<int>(128, 1))}};
    r.key("info");
    for (int i = 0; i < 4; i++) {
        const MenuView v = r.view();
        CHECK(int(v.lines.size()) + (v.graph.bins.empty() ? 0 : 6) <= Menu::kMaxRows);
        if (i == 0)
            for (const char *want : {"Source", "Output", "AI upscaling", "Frame peak", "Shape", "Frames", "Clock"})
                CHECK(std::any_of(v.lines.begin(), v.lines.end(), [&](auto &l) { return l.label == want; }));
        r.key("right");
    }
}

TEST(menu_closes_from_the_close_item)
{
    Rig r;
    r.open("Watch");
    r.key("up");             // wraps to Close
    CHECK(r.view().lines.back().selected);
    r.key("ok");
    CHECK(!r.m.open());
    r.key("menu");           // on the page it was on, in the list
    CHECK(r.view().title == "Watch" && !r.view().pages.empty());
}

TEST(osd_script_escapes_text)
{
    MenuView v;
    v.title = "T";
    MenuLine l;
    l.label = "Track {bad} \\N";
    l.value = "x";
    v.lines.push_back(l);
    std::string s = OsdRenderer::script(v, 1920, 1080);
    CHECK(s.find("{bad}") == std::string::npos);
    CHECK(s.find("(bad)") != std::string::npos);
    CHECK(s.find("PlayResX: 1920") != std::string::npos);
}

#ifdef KESTREL_WITH_LIBASS
TEST(osd_renders_inside_the_area)
{
    Rig r;
    r.key("menu");
    OsdRenderer o;
    RectF area{0, 280, 3840, 1880}; // a scope screen band on a 4K raster
    SubImage img = o.render(r.view(), area, 1.0f);
    CHECK(!img.empty());
    CHECK(img.y >= 280 && img.y + img.h <= 1880);
    CHECK(img.x >= 0 && img.x + img.w < 3840 / 2); // on the left, also with the list
    SubImage sq = o.render(r.view(), area, 1.33f);   // anamorphic: squeezed
    CHECK(sq.w < img.w);
}
#endif

TEST(menu_steps_through_virtual_inputs)
{
    Rig r;
    r.open("Watch");
    CHECK(r.view().lines[0].label != "Input"); // none set up: no line for it
    r.settings["input"]["virtual_inputs"] = {{"in01", {{"name", "Apple TV"}, {"port", "decklink:0"}}},
                                             {"in02", {{"name", "Console"}, {"port", "decklink:0"}}}};
    r.go("Input");
    r.key("right");
    CHECK(r.selected().value == "Apple TV");
    r.key("right");
    CHECK(r.selected().value == "Console");
    r.key("right");
    CHECK(r.selected().value == "Apple TV");
}

TEST(menu_aspect_lock)
{
    Rig r;
    r.open("Shape");
    r.go("If the shape changes");
    auto line = [&] { return r.selected(); };
    CHECK(line().value == "Follow the film");
    CHECK(r.key("ok")["aspect"]["lock"] == "hold"); // the engine turns this into a ratio
    r.settings["aspect"]["lock"] = "auto";
    r.key("right");
    CHECK(line().value == "Only get wider");
    r.key("right");
    CHECK(line().value == "Stay at 1.78");
    r.key("left");
    CHECK(line().value == "Only get wider");
    r.key("left");
    r.key("left");
    CHECK(line().value == "Stay at 2.40"); // round the end
    r.key("right");
    CHECK(line().value == "Follow the film");
    // From a shape in between, to its neighbours.
    r.settings["aspect"]["lock"] = "ratio";
    r.settings["aspect"]["lock_ratio"] = 2.1;
    r.key("right");
    CHECK(line().value == "Stay at 2.20");
    r.settings["aspect"]["lock_ratio"] = 2.1;
    r.key("left");
    CHECK(line().value == "Stay at 2.00");
    CHECK(r.key("ok")["aspect"]["lock"] == "auto"); // let go
}

TEST(osd_short_message)
{
    MenuView v;
    v.toast = "Aspect: locked to 2.39";
    const std::string s = OsdRenderer::script(v, 2592, 1080);
    CHECK(s.find("locked to 2.39") != std::string::npos);
#ifdef KESTREL_WITH_LIBASS
    OsdRenderer o;
    SubImage img = o.render(v, RectF{0, 280, 3840, 1880}, 1.0f);
    CHECK(!img.empty());
    CHECK(img.y > 1500 && img.y + img.h <= 1880); // at the bottom of the screen, inside it
    CHECK(img.x > 1000 && img.x + img.w < 2840);
#endif
}
