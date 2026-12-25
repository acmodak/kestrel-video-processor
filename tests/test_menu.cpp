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
    CHECK(r.view().lines[0].selected && r.view().lines[0].link);
    r.key("menu");
    CHECK(!r.m.open());
}

TEST(menu_changes_numbers_with_steps_and_limits)
{
    Rig r;
    r.key("menu");
    r.key("ok");            // Picture
    r.key("down");
    r.key("down");          // Brightness
    CHECK(r.view().lines[2].selected && r.view().lines[2].label == "Brightness");
    r.key("right");
    r.key("right");
    CHECK_NEAR(r.settings["tonemap"]["brightness"].get<double>(), 0.2, 1e-6);
    CHECK(r.view().lines[2].value == "0.2 stops");
    for (int i = 0; i < 40; i++)
        r.key("left");
    CHECK_NEAR(r.settings["tonemap"]["brightness"].get<double>(), -2.0, 1e-6); // schema minimum
    r.key("up");
    r.key("up");            // Tone mapping
    r.key("ok");
    CHECK(r.settings["tonemap"]["enabled"] == false);
    CHECK(r.view().lines[0].value == "Off");
    r.key("back");          // to the main page, Picture still selected
    CHECK(r.view().title == "Kestrel" && r.view().lines[0].selected);
    r.key("back");
    CHECK(!r.m.open());
}

TEST(menu_choices_and_presets_wrap)
{
    Rig r;
    r.key("menu");
    r.key("down");
    r.key("ok");            // Picture shape
    r.key("left");          // Fit: fit -> crop_fill (wraps)
    CHECK(r.settings["aspect"]["mode"] == "crop_fill");
    r.key("down");          // Screen shape presets
    r.key("right");
    CHECK_NEAR(r.settings["aspect"]["screen_aspect"].get<double>(), 1.85, 1e-6);
    r.settings["aspect"]["screen_aspect"] = 2.38; // typed in the web UI: off the presets
    r.key("right");
    CHECK_NEAR(r.settings["aspect"]["screen_aspect"].get<double>(), 2.37, 1e-6); // nearest first
}

TEST(menu_cycles_tracks_through_off)
{
    Rig r;
    r.key("menu");
    for (int i = 0; i < 3; i++)
        r.key("down");
    r.key("ok");            // Subtitles and audio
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
    for (int i = 0; i < 5; i++)
        r.key("down");
    CHECK(r.view().lines[5].selected && r.view().lines[5].label == "Input");
    CHECK(r.view().lines[5].value == "none set up");
    CHECK(r.key("right").is_null());
    r.settings["input"]["virtual_inputs"] = {{"in01", {{"name", "Apple TV"}, {"port", "decklink:0"}}},
                                             {"in02", {{"name", "Console"}, {"port", "decklink:0"}}}};
    r.key("right");
    CHECK(r.view().lines[5].value == "Apple TV");
    r.key("right");
    CHECK(r.view().lines[5].value == "Console");
    r.key("right");
    CHECK(r.view().lines[5].value == "Apple TV");
}

TEST(menu_aspect_lock)
{
    Rig r;
    r.key("menu");
    r.key("down");
    r.key("ok"); // Picture shape
    while (!(r.view().lines[3].selected))
        r.key("down");
    auto line = [&] { return r.view().lines[3]; };
    CHECK(line().label == "Aspect lock" && line().value == "Auto");
    CHECK(r.key("ok")["aspect"]["lock"] == "hold"); // the engine turns this into a ratio
    r.settings["aspect"]["lock"] = "auto";
    r.key("right");
    CHECK(line().value == "Widen only");
    r.key("right");
    CHECK(line().value == "1.78 locked");
    r.key("left");
    CHECK(line().value == "Widen only");
    r.key("left");
    r.key("left");
    CHECK(line().value == "2.40 locked"); // round the end
    r.key("right");
    CHECK(line().value == "Auto");
    // From a shape in between, to its neighbours.
    r.settings["aspect"]["lock"] = "ratio";
    r.settings["aspect"]["lock_ratio"] = 2.1;
    r.key("right");
    CHECK(line().value == "2.20 locked");
    r.settings["aspect"]["lock_ratio"] = 2.1;
    r.key("left");
    CHECK(line().value == "2.00 locked");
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
