// SPDX-License-Identifier: GPL-3.0-or-later
// On-screen menu: navigation, value changes as settings patches, tracks, info.
#include "core/settings.hpp"
#include "osd/menu.hpp"
#include "osd/osd_render.hpp"
#include "test.hpp"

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
        go(label);
        key("ok");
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
    CHECK(r.view().title == "Kestrel");
    CHECK(r.view().lines[0].selected && r.view().lines[0].label == "Brightness");
    r.key("menu");
    CHECK(!r.m.open());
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
    r.key("back");          // to the main page, Tone mapping still selected
    CHECK(r.view().title == "Kestrel" && r.selected().label == "Tone mapping");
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
    r.key("menu");
    r.go("Save");
    CHECK(r.selected().value == "Changes not saved");
    CHECK(!r.m.take_save());
    CHECK(r.key("ok").is_null() && r.m.open());
    CHECK(r.m.take_save() && !r.m.take_save()); // once
    r.status["unsaved"] = false;
    CHECK(r.selected().value == "All saved");
}

// Every page with every line showing fits the screen, hint included.
TEST(menu_pages_fit_the_screen)
{
    Rig r;
    r.settings["aspect"]["mode"] = "nls";
    r.settings["aspect"]["lock"] = "widen";
    r.settings["interp"]["adapt_seconds"] = 5.0;
    r.settings["scaling"]["upscale"] = true;
    r.settings["compare"]["layout"] = "split";
    r.settings["input"]["virtual_inputs"] = {{"in01", {{"name", "Apple TV"}, {"port", "decklink:0"}}}};
    r.key("menu");
    CHECK(int(r.view().lines.size()) <= OsdRenderer::kMaxRows);
    for (const char *page : {"Tone mapping", "Shape", "Motion", "Geometry", "Display", "Subtitles and audio", "Compare"}) {
        r.go(page);
        r.key("ok");
        CHECK(r.view().title == page);
        CHECK(int(r.view().lines.size()) <= OsdRenderer::kMaxRows);
        r.key("back");
    }
}

TEST(menu_info_page_and_info_key)
{
    Rig r;
    r.status["source"] = {{"width", 3840}, {"height", 2160}, {"fps", 23.976}, {"hdr", true}};
    r.status["tone"] = {{"frame_peak_nits", 950.0}, {"target_peak_nits", 800.0}};
    json patch;
    CHECK(r.m.key("info", r.settings, r.schema, r.status, &patch));
    MenuView v = r.view();
    CHECK(v.title == "Information");
    CHECK(v.lines[0].value.find("3840x2160") != std::string::npos);
    CHECK(v.lines[0].info);
    r.key("right");          // read-only: nothing changes
    r.key("back");           // back to the main page
    CHECK(r.m.open() && r.view().title == "Kestrel");
}

TEST(menu_closes_from_the_close_item)
{
    Rig r;
    r.key("menu");
    r.key("up");             // wraps to Close
    CHECK(r.view().lines.back().selected);
    r.key("ok");
    CHECK(!r.m.open());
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
    CHECK(img.x >= 0 && img.x + img.w < 3840 / 2); // a panel on the left
    SubImage sq = o.render(r.view(), area, 1.33f);   // anamorphic: squeezed
    CHECK(sq.w < img.w);
}
#endif

TEST(menu_steps_through_virtual_inputs)
{
    Rig r;
    r.key("menu");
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
    v.toast.text = "Aspect: locked to 2.39";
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

TEST(osd_message_from_a_control_system)
{
    MenuView v;
    v.toast = {.text = "Front door\nSomebody {\\b1} is there", .color = "FF8000", .top = true, .opacity = 0.5f, .level = 0.45f};
    const std::string s = OsdRenderer::script(v, 1920, 1080);
    CHECK(s.find("Front door") != std::string::npos);
    CHECK(s.find("Somebody (/b1) is there") != std::string::npos); // text, never commands
    CHECK(s.find("&H0080FF&") != std::string::npos);               // ASS wants blue first
    CHECK(s.find("&H80&") != std::string::npos);
#ifdef KESTREL_WITH_LIBASS
    OsdRenderer o;
    const RectF screen{0, 280, 3840, 1880};
    SubImage img = o.render(v, screen, 1.0f);
    CHECK(!img.empty());
    CHECK(img.y >= 280 && img.y + img.h < 900); // at the top of the screen, inside it
    // However long the text, it stays on the screen.
    v.toast.text = std::string(200, 'W');
    img = o.render(v, screen, 1.0f);
    CHECK(img.x >= 0 && img.x + img.w <= 3840);
#endif
}
