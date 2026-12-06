// SPDX-License-Identifier: GPL-3.0-or-later
// Track choice, sidecar names, image-subtitle placement and compositing.
#include "core/settings.hpp"
#include "subs/subtitles.hpp"
#include "subs/tracks.hpp"
#include "test.hpp"

#include <cstdio>
#include <fstream>
#include <sys/stat.h>

using namespace kestrel;

static TrackInfo sub(int id, const char *lang, bool forced = false, bool def = false, bool sdh = false)
{
    TrackInfo t;
    t.id = id;
    t.lang = lang;
    t.forced = forced;
    t.is_default = def;
    t.sdh = sdh;
    return t;
}

TEST(lang_codes_normalise)
{
    CHECK(normalize_lang("en") == "eng");
    CHECK(normalize_lang("ENG") == "eng");
    CHECK(normalize_lang("fre") == "fra");
    CHECK(normalize_lang("pt-BR") == "por");
    CHECK(normalize_lang("German") == "deu");
    auto l = parse_lang_list("en, fr;de en");
    CHECK(l.size() == 3 && l[0] == "eng" && l[1] == "fra" && l[2] == "deu");
}

TEST(audio_follows_language_then_default_then_channels)
{
    TrackInfo a{}, b{}, c{};
    a.id = 1; a.lang = "eng"; a.channels = 2;
    b.id = 2; b.lang = "eng"; b.channels = 8;
    c.id = 3; c.lang = "jpn"; c.channels = 6; c.is_default = true;
    std::vector<TrackInfo> v{a, b, c};
    CHECK(choose_audio(v, "en") == 2);  // more channels in the preferred language
    CHECK(choose_audio(v, "ja,en") == 3);
    CHECK(choose_audio(v, "") == 3);    // the file's default
    CHECK(choose_audio(v, "de") == 3);
    CHECK(choose_audio({}, "en") == -1);
}

TEST(subtitle_modes)
{
    std::vector<TrackInfo> s{sub(3, "eng", false, false, true), sub(4, "eng"), sub(5, "eng", true),
                             sub(6, "fra")};
    CHECK(choose_subtitle(s, "off", "en", "eng") == -1);
    // English film, English reader: only the forced track.
    CHECK(choose_subtitle(s, "auto", "en", "eng") == 5);
    // Japanese film: full English subtitles, not SDH.
    CHECK(choose_subtitle(s, "auto", "en", "jpn") == 4);
    CHECK(choose_subtitle(s, "on", "fr,en", "eng") == 6);
    CHECK(choose_subtitle(s, "forced", "en", "jpn") == 5); // falls back to the reader's language
    CHECK(choose_subtitle(s, "forced", "fr", "fra") == -1); // no French forced track
    // "on" with no preferred match: the first full track.
    CHECK(choose_subtitle(s, "on", "de", "eng") == 4);
}

TEST(sidecar_names)
{
    std::string dir = "/tmp/kestrel_sidecar_test";
    mkdir(dir.c_str(), 0755);
    for (const char *n : {"Film.mkv", "Film.srt", "Film.en.forced.srt", "Film.fr.sdh.ass", "Other.en.srt",
                          "Film.nfo"})
        std::ofstream(dir + "/" + n) << "x";
    auto v = find_sidecar_subtitles(dir + "/Film.mkv");
    CHECK(v.size() == 3);
    bool forced_en = false, sdh_fr = false, plain = false;
    for (auto &t : v) {
        CHECK(t.external && t.id >= kExternalBase);
        if (t.lang == "eng" && t.forced) forced_en = true;
        if (t.lang == "fra" && t.sdh) sdh_fr = true;
        if (t.lang.empty() && t.codec == "srt") plain = true;
    }
    CHECK(forced_en && sdh_fr && plain);
    for (const char *n : {"Film.mkv", "Film.srt", "Film.en.forced.srt", "Film.fr.sdh.ass", "Other.en.srt", "Film.nfo"})
        std::remove((dir + "/" + n).c_str());
    rmdir(dir.c_str());
}

static SubBitmapRect box(int x, int y, int w, int h)
{
    SubBitmapRect r;
    r.x = x; r.y = y; r.w = w; r.h = h;
    r.rgba.assign(size_t(w) * h * 4, 255);
    return r;
}

TEST(image_subtitles_follow_the_picture_and_stay_in_the_area)
{
    // 1080p video shown 1:1 on a 1080p output.
    SubLayout L;
    L.out_w = 1920; L.out_h = 1080;
    L.video_w = 1920; L.video_h = 1080;
    L.src = {0, 0, 1920, 1080};
    L.dst = {0, 0, 1920, 1080};
    L.area = {0, 0, 1920, 1080};
    L.margin = 0.0f;
    auto out = place_bitmaps({box(660, 900, 600, 90)}, 1920, 1080, L);
    CHECK(out.size() == 1);
    CHECK(out[0].x == 660 && out[0].y == 900 && out[0].w == 600 && out[0].h == 90);
    // Scope crop (only rows 140..940 visible, scaled to the full height): the
    // subtitle would land below the screen, so the group moves up, above the margin.
    L.src = {0, 140, 1920, 940};
    L.dst = {0, 0, 1920, 1080};
    L.margin = 0.05f;
    out = place_bitmaps({box(660, 900, 600, 45), box(660, 950, 600, 45)}, 1920, 1080, L);
    CHECK(out.size() == 2);
    CHECK(out[1].y + out[1].h <= 1080 - 54 + 1);
    CHECK(out[1].y - out[0].y > 60); // lines keep their spacing (scaled with the picture)
    // A DVD canvas (720x480) on 1080p video scales to the video.
    L.src = {0, 0, 1920, 1080};
    L.margin = 0;
    out = place_bitmaps({box(0, 0, 720, 480)}, 720, 480, L);
    CHECK(out[0].w == 1920 && out[0].h == 1080);
}

TEST(compose_covers_parts_and_keeps_alpha)
{
    SubImage a, b;
    a.x = 10; a.y = 10; a.w = 2; a.h = 1; a.rgba = {255, 0, 0, 255, 255, 0, 0, 128};
    b.x = 11; b.y = 10; b.w = 1; b.h = 2; b.rgba = {0, 0, 255, 255, 0, 0, 255, 0};
    SubImage c = compose({a, b});
    CHECK(c.x == 10 && c.y == 10 && c.w == 2 && c.h == 2);
    CHECK(c.rgba[0] == 255 && c.rgba[3] == 255);          // red
    CHECK(c.rgba[4 + 2] == 255 && c.rgba[4 + 3] == 255);  // blue on top
    CHECK(c.rgba[(2 + 0) * 4 + 3] == 0);                  // empty corner
}

TEST(bitmap_events_end_at_the_next_and_change_only_when_needed)
{
    SubtitleRenderer r;
    r.begin_bitmap(1920, 1080);
    SubBitmapEvent e1, e2;
    e1.start = 1.0; e1.rects = {box(100, 900, 50, 20)};
    e2.start = 3.0; // empty event: clears the screen
    r.add_bitmap(e1);
    r.add_bitmap(e2);
    SubLayout L;
    L.out_w = 1920; L.out_h = 1080; L.video_w = 1920; L.video_h = 1080;
    L.src = L.dst = L.area = {0, 0, 1920, 1080};
    SubImage img;
    CHECK(r.render(0.5, L, &img) && img.empty());
    CHECK(r.render(1.5, L, &img) && !img.empty());
    CHECK(!r.render(2.0, L, &img));                // same event: nothing to re-upload
    CHECK(r.render(3.5, L, &img) && img.empty());
}

#ifdef KESTREL_WITH_LIBASS
TEST(text_subtitles_render_with_libass)
{
    SubtitleRenderer r;
    CHECK(r.begin_text("", 1920, 1080));
    r.add_text(0.0, 2.0, "0,0,Default,,0,0,0,,Hello Kestrel");
    SubLayout L;
    L.out_w = 1920; L.out_h = 1080; L.video_w = 1920; L.video_h = 1080;
    L.src = L.dst = L.area = {0, 0, 1920, 1080};
    SubImage img;
    CHECK(r.render(1.0, L, &img));
    CHECK(!img.empty());
    CHECK(img.y > 540);                 // near the bottom
    CHECK(img.y + img.h <= 1080);
    CHECK(r.render(3.0, L, &img) && img.empty()); // after its end
}
#endif

TEST(track_choices_are_never_saved)
{
    Settings s;
    s.audio.track = 3;
    s.subtitles.track = 5;
    std::string path = "/tmp/kestrel_test_tracks.json";
    CHECK(save_settings(path, s));
    Settings r;
    CHECK(load_settings(path, r));
    CHECK(r.audio.track == -1 && r.subtitles.track == -1);
    std::remove(path.c_str());
}
