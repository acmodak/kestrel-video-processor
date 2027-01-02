// SPDX-License-Identifier: GPL-3.0-or-later
#include "osd/menu.hpp"

#include "core/color.hpp"
#include "io/setup_patterns.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace kestrel {

using json = nlohmann::json;

const json *json_at(const json &j, const std::string &path)
{
    const json *o = &j;
    size_t start = 0;
    while (start <= path.size()) {
        size_t dot = path.find('.', start);
        std::string k = path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (!o->is_object() || !o->contains(k))
            return nullptr;
        o = &(*o)[k];
        if (dot == std::string::npos)
            break;
        start = dot + 1;
    }
    return o;
}

json patch_for(const std::string &path, const json &value)
{
    json out = value;
    size_t end = path.size();
    while (true) {
        size_t dot = path.rfind('.', end - 1);
        std::string k = path.substr(dot == std::string::npos ? 0 : dot + 1,
                                    end - (dot == std::string::npos ? 0 : dot + 1));
        out = json{{k, out}};
        if (dot == std::string::npos)
            break;
        end = dot;
    }
    return out;
}

Menu::Menu()
{
    using K = Kind;
    // Pages and lines are named and ordered as in the web UI. Only the profiles
    // may be longer than the screen (kMaxRows; tested): split a page instead.
    auto when = [](Item it, const char *path, const char *is) {
        it.when_path = path;
        it.when_is = is;
        return it;
    };
    auto unless = [](Item it, const char *path) {
        it.unless = path;
        return it;
    };
    pages_ = {
        {"watch", "Watch", {
            when({"Input", K::Input, "input.selected"}, "input.virtual_inputs", "!{}"),
            {"Brightness", K::Number, "tonemap.brightness", 0.1, {}, " stops", 1},
            {"If the shape changes", K::Lock, "aspect.lock"},
            {"Smooth motion", K::Bool, "interp.enabled"},
            {"Subtitles", K::SubTrack, "subtitles.track"},
            {"Save changes", K::Save, ""},
            {"Undo all changes", K::Revert, ""},
            {"Close", K::Close, ""},
        }},
        {"tone", "Tone mapping", {
            {"Tone mapping", K::Bool, "tonemap.enabled"},
            {"Brightness", K::Number, "tonemap.brightness", 0.1, {}, " stops", 1},
            {"Shadow detail", K::Number, "look.shadows", 0.05, {}, "", 2},
            {"Contrast", K::Number, "look.contrast", 0.05, {}, "", 2},
            {"Saturation", K::Number, "look.saturation", 0.05, {}, "", 2},
            {"Highlight desaturation", K::Number, "look.highlight_desat", 0.05, {}, "", 2},
            {"Curve", K::Link, "curve"},
        }},
        {"curve", "Curve", {
            {"Curve shape", K::Choice, "tonemap.curve"},
            when({"Scene brightness", K::Number, "tonemap.scene_target", 5, {}, "", 0}, "tonemap.curve", "kestrel"),
            when({"Knee", K::Number, "tonemap.knee", 0.05, {}, "", 2}, "tonemap.curve", "kestrel"),
            when({"Steepness", K::Number, "tonemap.steepness", 0.05, {}, "", 2}, "tonemap.curve", "kestrel"),
            {"Contrast recovery", K::Number, "tonemap.contrast_recovery", 0.05, {}, "", 2},
        }, false},
        {"shape", "Shape", {
            {"Projector zooms to fit", K::Bool, "aspect.projector_zoom"},
            unless({"Your screen", K::Presets, "aspect.screen_aspect", 0, {1.78, 1.85, 1.90, 2.00, 2.20, 2.35, 2.37, 2.39, 2.40}, "", 2}, "aspect.projector_zoom"),
            unless({"Other film shapes", K::Choice, "aspect.mode"}, "aspect.projector_zoom"),
            {"If the shape changes", K::Lock, "aspect.lock"},
            when({"Keep for the next film", K::Bool, "aspect.lock_keep"}, "aspect.lock", "!auto"),
            {"Vertical position", K::Choice, "aspect.vertical_anchor"},
            {"Detect black bars", K::Bool, "aspect.auto_detect"},
            {"Keep subtitles in view", K::Bool, "aspect.keep_subtitles"},
            unless(when({"Leave the middle alone", K::Number, "aspect.nls_strength", 0.05, {}, "", 2}, "aspect.mode", "nls"), "aspect.projector_zoom"),
            unless(when({"Share with the other direction", K::Number, "aspect.nls_squeeze", 0.05, {}, "", 2}, "aspect.mode", "nls"), "aspect.projector_zoom"),
            unless(when({"Cut a little first", K::Number, "aspect.nls_crop", 0.01, {}, "", 2}, "aspect.mode", "nls"), "aspect.projector_zoom"),
        }},
        {"motion", "Motion", {
            {"Smooth motion", K::Bool, "interp.enabled"},
            {"Smoothness", K::Number, "interp.strength", 0.1, {}, "", 1},
            {"Smooth only motion faster than", K::Number, "interp.adapt_seconds", 1, {}, " s", 0},
            when({"All or nothing", K::Bool, "interp.adapt_whole"}, "interp.adapt_seconds", "!0"),
            {"Even rhythm", K::Bool, "interp.even_motion"},
            {"Even film", K::Bool, "interp.even_film"},
            {"Game mode", K::Choice, "input.game_mode"},
            {"Method", K::Choice, "interp.mode"},
        }},
        {"geometry", "Geometry", {
            {"Geometry correction", K::Bool, "geometry.enabled"},
            {"Pattern", K::Choice, "geometry.pattern"},
        }},
        {"display", "Display", {
            {"Display peak", K::Number, "display.peak_nits", 5, {}, " nits", 0},
            {"3D LUT", K::Bool, "calibration.enabled"},
            {"Enlarge in Kestrel", K::Bool, "scaling.upscale"},
            when({"AI upscaling", K::Choice, "scaling.ai_upscaler"}, "scaling.upscale", "true"),
        }},
        {"subs", "Subtitles and audio", {
            {"Subtitles", K::SubTrack, "subtitles.track"},
            {"Audio", K::AudioTrack, "audio.track"},
            {"Show subtitles", K::Choice, "subtitles.mode"},
            {"Subtitle size", K::Number, "subtitles.scale", 0.1, {}, "", 1},
            {"Subtitle brightness", K::Number, "subtitles.nits", 10, {}, " nits", 0},
            {"Lip sync", K::Number, "audio.delay_ms", 10, {}, " ms", 0},
        }},
        {"compare", "Compare", {
            {"Right half", K::Choice, "compare.mode"},
            {"Layout", K::Choice, "compare.layout"},
            when({"Line position", K::Number, "compare.split", 0.05, {}, "", 2}, "compare.layout", "split"),
        }},
        {"profiles", "Profiles", {}},
        {"patterns", "Test patterns", {}},
        {"info", "Information", {{"", K::Info, ""}}},
    };
    Page &pat = pages_[size_t(find("patterns"))];
    pat.items = {when({"Back to the picture", K::PatternsOff, ""}, "input.source", "patterns"),
                 {"Signal", K::Choice, "input.pattern_signal"},
                 {"Level", K::Number, "input.pattern_level", 5, {}, " %", 0}};
    for (const std::string &n : setup_pattern_names())
        pat.items.push_back({n, K::Pattern, n});
}

int Menu::find(const std::string &id) const
{
    for (size_t i = 0; i < pages_.size(); i++)
        if (pages_[i].id == id)
            return int(i);
    return 0;
}

void Menu::fill_profiles(const json &status)
{
    Page &p = pages_[size_t(find("profiles"))];
    p.items.clear();
    if (const json *list = json_at(status, "profiles"); list && list->is_array())
        for (const auto &e : *list)
            p.items.push_back({e.value("name", ""), Kind::Profile, e.value("name", "")});
    p.sel = std::clamp(p.sel, 0, std::max(0, int(p.items.size()) - 1));
}

bool Menu::shown(const Item &it, const json &settings)
{
    if (!it.unless.empty())
        if (const json *u = json_at(settings, it.unless); u && u->is_boolean() && u->get<bool>())
            return false;
    if (it.when_path.empty())
        return true;
    const json *v = json_at(settings, it.when_path);
    if (!v)
        return false;
    const bool other = it.when_is[0] == '!';
    const std::string want = other ? it.when_is.substr(1) : it.when_is;
    // Numbers as numbers: a float setting reads 0.0.
    const std::string is = v->is_string() ? v->get<std::string>()
                           : v->is_number() ? (v->get<double>() == 0 ? "0" : "1") : v->dump();
    return (is == want) != other;
}

void Menu::step(int dir, const json &settings)
{
    Page &p = page();
    const int n = int(p.items.size());
    for (int i = 0; i < n; i++) {
        p.sel = (p.sel + dir + n) % n;
        if (shown(p.items[size_t(p.sel)], settings))
            return;
    }
}

void Menu::step_page(int dir)
{
    const int n = int(pages_.size());
    do
        page_ = (page_ + dir + n) % n;
    while (!page().listed);
}

// Into a page, on the line used last there.
void Menu::enter(int to, const json &settings)
{
    page_ = to;
    list_ = false;
    Page &p = page();
    if (!p.items.empty() && !shown(p.items[size_t(p.sel)], settings))
        step(1, settings);
}

// Opens again on the same page.
void Menu::close()
{
    if (open_)
        rev_++;
    open_ = false;
    if (!stack_.empty())
        page_ = stack_.front();
    stack_.clear();
    list_ = true;
}

static std::string fmt_num(double v, int decimals, const std::string &unit)
{
    char b[64];
    snprintf(b, sizeof b, "%.*f%s", decimals, v, unit.c_str());
    std::string s = b;
    return s == "-0" + unit ? "0" + unit : s;
}

// The names the web UI uses (web/src/labels.ts), for the choices whose names in
// the settings file say too little.
static std::string nice(const std::string &path, const std::string &s)
{
    static const std::map<std::string, std::map<std::string, std::string>> names = {
        {"aspect.mode", {{"fit", "Show everything"}, {"crop_fill", "Fill, cut the edges"}, {"nls", "Fill, stretch"},
                         {"fill_height", "Fill the height"}, {"fill_width", "Fill the width"}}},
        {"aspect.vertical_anchor", {{"center", "Centre"}}},
        {"compare.layout", {{"whole", "Whole pictures"}, {"split", "Cut by a line"}}},
        {"compare.mode", {{"held", "Before"}, {"motion", "Film frames"}, {"upscaler", "Without AI"}}},
        {"input.game_mode", {{"auto", "Automatic"}}},
        {"input.pattern_signal", {{"sdr", "SDR"}, {"hdr10", "HDR10"}}},
        {"pattern", {{"hdr_highlights", "HDR highlights"}}},
        {"interp.mode", {{"flow", "Follow the motion"}, {"blend", "Fade"}, {"repeat", "Repeat frames"}}},
        {"scaling.ai_upscaler", {{"artcnn_c4f16", "ArtCNN, faster"}, {"artcnn_c4f32", "ArtCNN, better"}, {"file", "Own shader"}}},
        {"subtitles.mode", {{"auto", "Automatic"}, {"off", "Never"}, {"forced", "Forced only"}, {"on", "Always"}}},
        {"tonemap.curve", {{"bt2390", "BT.2390"}, {"bt2446a", "BT.2446 A"}, {"st2094_40", "ST 2094-40"}}},
    };
    if (auto p = names.find(path); p != names.end())
        if (auto n = p->second.find(s); n != p->second.end())
            return n->second;
    std::string o = s;
    std::replace(o.begin(), o.end(), '_', ' ');
    if (!o.empty())
        o[0] = char(toupper(static_cast<unsigned char>(o[0])));
    return o;
}

static std::string track_name(const json &t, bool audio)
{
    std::string lang = t.value("lang", "");
    for (char &c : lang)
        c = char(toupper(static_cast<unsigned char>(c)));
    std::string s = lang.empty() ? "Unknown" : lang;
    s += " " + t.value("codec", "");
    int ch = t.value("channels", 0);
    if (audio && ch)
        s += ch == 8 ? " 7.1" : ch == 6 ? " 5.1" : " " + std::to_string(ch) + "ch";
    if (t.value("forced", false)) s += " forced";
    if (t.value("sdh", false)) s += " SDH";
    if (t.value("external", false)) s += " (file)";
    return s;
}

// Track lists from status: ids in cycling order, and the current one.
static void tracks(const json &status, bool audio, std::vector<int> *ids, int *cur, const json **list)
{
    static const json empty = json::array();
    const json *tr = json_at(status, "tracks");
    *list = tr && tr->contains(audio ? "audio" : "subtitles") ? &(*tr)[audio ? "audio" : "subtitles"] : &empty;
    ids->clear();
    if (!audio)
        ids->push_back(-2); // off
    for (const auto &t : **list)
        ids->push_back(t.value("id", -1));
    int c = tr ? tr->value(audio ? "audio_current" : "subtitle_current", -1) : -1;
    *cur = !audio && c < 0 ? -2 : c;
}

// One line for each setting, shown while it is selected.
static std::string help_for(const Menu::Item &it)
{
    using K = Menu::Kind;
    static const std::map<std::string, std::string> settings = {
        {"input.selected", "The device to watch, with the settings kept for it"},
        {"tonemap.enabled", "Fits HDR to the display's real brightness"},
        {"tonemap.brightness", "In stops; higher is brighter"},
        {"tonemap.curve", "Kestrel: untouched below the knee, highlights rolled off evenly"},
        {"tonemap.scene_target", "Shows bright scenes darker to leave room for highlights (0 off)"},
        {"tonemap.knee", "Share of the display peak below which the picture is untouched"},
        {"tonemap.steepness", "0: detail up to the brightest highlights. 1: brighter mid-highlights"},
        {"tonemap.contrast_recovery", "Sharpens detail in compressed highlights (0 off)"},
        {"look.shadows", "Spreads the darkest steps apart, or deepens them; black stays black"},
        {"look.contrast", "Around mid grey; black and white stay put"},
        {"look.saturation", "Colour strength; hue is kept"},
        {"look.highlight_desat", "The brightest highlights fade toward white (0 off)"},
        {"aspect.projector_zoom", "Uses the whole panel; the projector's zoom fills the screen"},
        {"aspect.screen_aspect", "1.78 for a 16:9 screen, 2.35 or 2.40 for scope"},
        {"aspect.mode", "What to do when the film is not the shape of the screen"},
        {"aspect.lock", "For IMAX scenes and the like. OK: stay at the shape shown now"},
        {"aspect.lock_keep", "Off: this choice ends with the film or the input"},
        {"aspect.vertical_anchor", "Where a picture shorter than the screen sits"},
        {"aspect.auto_detect", "Follows the film's shape, including IMAX changes"},
        {"aspect.keep_subtitles", "Shrinks the picture slightly so subtitles in a bar stay visible"},
        {"aspect.nls_strength", "0: everything stretches evenly. 1: only the edges stretch"},
        {"aspect.nls_squeeze", "Squeezes the other way a little too, so neither looks as stretched"},
        {"aspect.nls_crop", "Cuts off this share first, so less is left to stretch"},
        {"interp.enabled", "Makes in-between frames, so movement looks smooth"},
        {"interp.strength", "Lower keeps some of the film's own look"},
        {"interp.adapt_seconds", "Smooths what crosses the screen in this time or less (0: everything)"},
        {"interp.adapt_whole", "Each stretch is fully smooth or plain film, never in between"},
        {"interp.even_motion", "Keeps the film's beat without the 3:2 stutter, such as 24 at 60 Hz"},
        {"interp.even_film", "Every film frame lasts equally long where it plays unsmoothed"},
        {"input.game_mode", "Lowest delay: no look-ahead and no smooth motion"},
        {"interp.mode", "How the in-between frames are made"},
        {"geometry.enabled", "Keystone and lens distortion, set up on the web page"},
        {"geometry.pattern", "Lines over the picture for lining it up with the screen"},
        {"display.peak_nits", "White as measured on your screen"},
        {"calibration.enabled", "Corrects the colours with the calibration file"},
        {"scaling.upscale", "Off: the display switches to the film's size and enlarges it itself"},
        {"scaling.ai_upscaler", "For films smaller than the display. Made for animation"},
        {"subtitles.track", "For this film only"},
        {"audio.track", "For this film only; it starts again from the same point"},
        {"subtitles.mode", "Automatic: in full only when you don't understand the sound"},
        {"subtitles.scale", "1.0 is the size they were made with"},
        {"subtitles.nits", "White text; lower is easier on the eyes in a dark room"},
        {"audio.delay_ms", "Higher delays the sound"},
        {"compare.mode", "What the right half shows; the left is always your settings"},
        {"compare.layout", "The full picture in each half, or one picture cut by a line"},
        {"compare.split", "Where the line sits across the picture"},
        {"input.pattern_signal", "The kind of signal the patterns are sent as"},
        {"input.pattern_level", "For Window and Full field"},
    };
    static const std::map<std::string, std::string> patterns = {
        {"black_clipping", "Display brightness: 68 should just show, 64 should not"},
        {"white_clipping", "Display contrast: bars above 940 should stay visible"},
        {"grey_steps", "Every step distinct, and neutral grey"},
        {"grey_ramp", "Smooth, without bands or steps"},
        {"colour_bars", "75 % bars over 100 % bars"},
        {"colour_saturation", "Each colour from 0 to 100 % saturation"},
        {"sharpness", "Crisp lines, no halos, none missing"},
        {"framing", "All four edges visible, and the circle round"},
        {"window", "A 10 % window on black, for measuring light"},
        {"full_field", "The whole screen at one level, for evenness"},
        {"hdr_highlights", "Where a box loses its centre, highlights are clipped"},
    };
    switch (it.kind) {
    case K::Save: return "Keeps the settings as they are now after a restart";
    case K::Revert: return "Back to the settings last saved";
    case K::Profile: return "OK uses this profile now. Save changes to keep it after a restart";
    case K::PatternsOff: return "A film has to be started again";
    case K::Pattern: {
        auto f = patterns.find(it.path);
        return f == patterns.end() ? "" : f->second;
    }
    default: {
        auto f = settings.find(it.path);
        return f == settings.end() ? "" : f->second;
    }
    }
}

// Whether saving now would change this setting.
static bool differs(const Menu::Item &it, const json &status)
{
    const json *saved = json_at(status, "saved"), *kept = json_at(status, "kept");
    if (!saved || !kept || it.path.find('.') == std::string::npos)
        return false;
    auto d = [&](const std::string &path) {
        const json *a = json_at(*saved, path), *b = json_at(*kept, path);
        return a && b && *a != *b;
    };
    return d(it.path) || (it.kind == Menu::Kind::Lock && d("aspect.lock_ratio"));
}

bool Menu::page_changed(const Page &p, const json &settings, const json &status) const
{
    for (const Item &it : p.items)
        if (shown(it, settings) &&
            (it.kind == Kind::Link ? page_changed(pages_[size_t(find(it.path))], settings, status) : differs(it, status)))
            return true;
    return false;
}

// What a line shows on the right, for the settings given.
static std::string value_text(const Menu::Item &it, const json &settings, const json &status)
{
    using K = Menu::Kind;
    const json *cur = it.path.empty() || it.path.find('.') == std::string::npos ? nullptr : json_at(settings, it.path);
    switch (it.kind) {
    case K::Save: return status.value("unsaved", false) ? "Not saved" : "All saved";
    case K::Revert: return status.value("unsaved", false) ? "" : "Nothing to undo";
    case K::Bool: return cur && cur->is_boolean() && cur->get<bool>() ? "On" : "Off";
    case K::Choice: return cur && cur->is_string() ? nice(it.path, cur->get<std::string>()) : "–";
    case K::Number:
    case K::Presets: return cur && cur->is_number() ? fmt_num(cur->get<double>(), it.decimals, it.unit) : "–";
    case K::SubTrack:
    case K::AudioTrack: {
        std::vector<int> ids;
        int c;
        const json *list;
        const bool audio = it.kind == K::AudioTrack;
        tracks(status, audio, &ids, &c, &list);
        if (list->empty())
            return "none";
        if ((!audio && c == -2) || (audio && c < 0))
            return "Off";
        for (const auto &t : *list)
            if (t.value("id", -9) == c)
                return track_name(t, audio);
        return "–";
    }
    case K::Input: {
        const json *vi = json_at(settings, "input.virtual_inputs");
        const std::string id = cur && cur->is_string() ? cur->get<std::string>() : "";
        return !vi || vi->empty() ? "none set up" : vi->contains(id) ? (*vi)[id].value("name", id) : "–";
    }
    case K::Lock: {
        const std::string m = cur && cur->is_string() ? cur->get<std::string>() : "auto";
        const json *r = json_at(settings, "aspect.lock_ratio");
        return m == "ratio" && r && r->is_number() ? "Stay at " + fmt_num(r->get<double>(), 2, "")
               : m == "widen"                      ? "Only get wider"
                                                   : "Follow the film";
    }
    case K::Profile:
        if (const json *list = json_at(status, "profiles"))
            for (const auto &e : *list)
                if (e.value("name", "") == it.path)
                    return e.value("active", false) ? "In use" : "";
        return "";
    case K::Pattern: {
        const json *src = json_at(settings, "input.source"), *p = json_at(settings, "input.pattern");
        return src && p && *src == "patterns" && *p == it.path ? "Showing" : "";
    }
    default: return "";
    }
}

MenuView Menu::view(const json &settings, const json &schema, const json &status) const
{
    MenuView v;
    const Page &p = page();
    v.title = p.title;
    v.unsaved = status.value("unsaved", false);
    if (list_) {
        for (size_t i = 0; i < pages_.size(); i++) {
            if (!pages_[i].listed)
                continue;
            MenuLine l;
            l.label = pages_[i].title;
            l.selected = int(i) == page_;
            l.changed = page_changed(pages_[i], settings, status);
            v.pages.push_back(l);
        }
        v.hint = "↑ ↓ page · OK open · Back close";
    }
    if (p.id == "info") {
        info_view(settings, status, &v);
        return v;
    }
    if (!list_)
        v.hint = "← → change · Back pages";
    if (p.id == "profiles" || p.id == "patterns")
        v.hint = list_ ? v.hint : "OK use · Back pages";
    int sel = 0;
    for (size_t i = 0; i < p.items.size(); i++) {
        const Item &it = p.items[i];
        if (!shown(it, settings))
            continue;
        MenuLine l;
        l.label = it.kind == Kind::Pattern ? nice("pattern", it.label) : it.label;
        l.selected = !list_ && int(i) == p.sel;
        l.link = it.kind == Kind::Link;
        l.value = value_text(it, settings, status);
        l.changed = l.link ? page_changed(pages_[size_t(find(it.path))], settings, status) : differs(it, status);
        if (l.selected) {
            sel = int(v.lines.size());
            v.help = help_for(it);
            if (l.changed && !l.link)
                v.help2 = "Saved: " + value_text(it, status["saved"], status) + ". Red or F1 puts it back";
            const json *cur = json_at(settings, it.path);
            if (it.kind == Kind::Number && cur && cur->is_number() && schema.contains(it.path)) {
                const json &sc = schema[it.path];
                const double lo = sc.value("min", 0.0), hi = sc.value("max", 0.0);
                if (hi > lo)
                    l.level = float(std::clamp((cur->get<double>() - lo) / (hi - lo), 0.0, 1.0));
            }
        }
        v.lines.push_back(l);
    }
    if (v.lines.empty()) {
        MenuLine l;
        l.label = "No profiles yet";
        l.info = true;
        v.lines.push_back(l);
        v.help = "Make them on the web page, under Profiles & backups";
    }
    // Longer than the screen: the part around the selected line.
    const int n = int(v.lines.size());
    if (n > kMaxRows) {
        const int first = std::clamp(sel - kMaxRows / 2, 0, n - kMaxRows);
        v.above = first > 0;
        v.below = first + kMaxRows < n;
        v.lines = std::vector<MenuLine>(v.lines.begin() + first, v.lines.begin() + first + kMaxRows);
    }
    return v;
}

static constexpr int kInfoPages = 4;

// Information: the main things together, then what comes in and goes out, how
// bright the picture is, and how well the box keeps up, each in full.
void Menu::info_view(const json &settings, const json &st, MenuView *v) const
{
    static const char *const names[kInfoPages] = {"Overview", "Signal", "Brightness", "Performance"};
    v->title = std::string("Information: ") + names[info_];
    if (!list_)
        v->hint = "← → next page (" + std::to_string(info_ + 1) + " of " + std::to_string(kInfoPages) + ") · Back pages";
    auto add = [&](const std::string &k, const std::string &val) {
        MenuLine l;
        l.label = k;
        l.value = val;
        l.info = true;
        v->lines.push_back(l);
    };
    char b[160];
    auto num = [](const json *j, const char *k) {
        return j && j->is_object() && j->contains(k) && (*j)[k].is_number() ? (*j)[k].get<double>() : 0.0;
    };
    auto text = [](const json *j, const char *k) {
        return j && j->is_object() && j->contains(k) && (*j)[k].is_string() ? (*j)[k].get<std::string>() : std::string();
    };
    const json *src = json_at(st, "source"), *tone = json_at(st, "tone");
    const bool have = num(src, "height") > 0;
    const bool hdr = have && src->value("hdr", false);
    auto set = [&](const char *path) { // a setting's value, by its name in the menu
        const json *x = json_at(settings, path);
        return x && x->is_string() ? nice(path, x->get<std::string>()) : std::string("–");
    };
    auto on = [&](const char *path) {
        const json *x = json_at(settings, path);
        return x && x->is_boolean() && x->get<bool>();
    };
    auto source = [&] {
        snprintf(b, sizeof b, "%.0fx%.0f  %.3f fps  %s", num(src, "width"), num(src, "height"), num(src, "fps"),
                 hdr ? "HDR" : "SDR");
        add("Source", have ? b : "none");
        if (text(src, "signal") == "none")
            add("Input signal", "No signal");
    };
    auto output = [&] {
        if (const json *o = json_at(st, "output")) {
            snprintf(b, sizeof b, "%.0fx%.0f  %.3f Hz", num(o, "width"), num(o, "height"), num(o, "refresh"));
            add("Output", b);
        }
    };
    auto shape = [&] {
        if (const json *a = json_at(st, "aspect")) {
            snprintf(b, sizeof b, "%.2f:1%s", num(a, "ratio"), a->value("subtitles", false) ? ", subtitles in bar" : "");
            add("Shape", b);
        }
    };
    auto tracks_shown = [&] {
        for (const bool audio : {true, false}) {
            const Item it{"", audio ? Kind::AudioTrack : Kind::SubTrack, ""};
            add(audio ? "Sound" : "Subtitles", value_text(it, settings, st));
        }
    };
    auto delay = [&] {
        if (const json *d = json_at(st, "delay"); d && d->is_object()) {
            snprintf(b, sizeof b, "%.0f ms, longest %.0f", num(d, "total_ms"), num(d, "worst_ms"));
            add("Delay in Kestrel", b);
        }
    };
    auto gpu = [&] {
        if (const json *g = json_at(st, "timings_ms.gpu"); g && num(g, "budget") > 0) {
            snprintf(b, sizeof b, "%.1f of %.1f ms", num(g, "per_refresh"), num(g, "budget"));
            add("Graphics card, each refresh", b);
        }
    };
    auto ai = [&] {
        if (const json *a = json_at(st, "ai_upscaling"); a && a->value("setting", std::string("off")) != "off") {
            const std::string state = text(a, "state"), why = text(a, "reason");
            snprintf(b, sizeof b, ", %.1f ms", num(a, "gpu_ms"));
            add("AI upscaling", state == "active" ? text(a, "model") + b
                                                  : (state == "idle" ? "not used" : "off") + (why.empty() ? "" : ": " + why));
        }
    };
    auto clock = [&](bool full) {
        if (const json *c = json_at(st, "clock")) {
            snprintf(b, sizeof b, ", %+.0f ppm", num(c, "drift_ppm"));
            add("Clock", (text(c, "mode").empty() ? "?" : text(c, "mode")) + (full ? b : "") +
                             (st.value("game_mode", false) ? ", game mode" : ""));
        }
    };
    auto count = [&](const char *label, std::initializer_list<const char *> names) {
        const json *c = json_at(st, "counters");
        double n = 0;
        for (const char *k : names)
            n += num(c, k);
        snprintf(b, sizeof b, "%.0f", n);
        if (c)
            add(label, b);
    };
    const json *counters = json_at(st, "counters");
    const double peak = num(tone, "frame_peak_nits"), fit = num(tone, "target_peak_nits"),
                 avg = num(tone, "frame_average_nits"), disp = num(json_at(settings, "display"), "peak_nits");
    const bool mapped = on("tonemap.enabled");

    if (info_ == 0) { // all that fits on one page
        source();
        output();
        if (tone) {
            snprintf(b, sizeof b, "%.0f nits, fitted to %.0f", peak, fit);
            add("Frame peak", have ? b : "–");
        }
        snprintf(b, sizeof b, ", display %.0f nits", disp);
        add("Tone mapping", (mapped ? set("tonemap.curve") : "Off") + b);
        shape();
        add("Smooth motion", on("interp.enabled") ? set("interp.mode") : "Off");
        if (counters) {
            snprintf(b, sizeof b, "%.0f made, %.0f late, %.0f dropped", num(counters, "synthesized"),
                     num(counters, "flow_late"), num(counters, "dropped"));
            add("Frames", b);
        }
        ai();
        delay();
        gpu();
        clock(false);
        tracks_shown();
    } else if (info_ == 1) {
        source();
        if (const json *c = json_at(st, "capture"); c && c->is_object())
            for (const auto &[label, key] : {std::pair<const char *, const char *>{"Capture card", "card"},
                                             {"Sent to the card as", "format"}})
                if (!text(c, key).empty())
                    add(label, text(c, key));
        if (hdr) {
            const double cll = num(src, "max_cll"), fall = num(src, "max_fall"), mast = num(src, "mastering_nits");
            snprintf(b, sizeof b, "%.0f nits", mast);
            add("Made on a display of", mast > 0 ? b : "not given");
            snprintf(b, sizeof b, "%.0f / %.0f nits", cll, fall);
            add("MaxCLL / MaxFALL", cll > 0 ? b : "not given");
        }
        shape();
        if (const json *a = json_at(st, "aspect"); a && have) {
            snprintf(b, sizeof b, "%.0f / %.0f / %.0f / %.0f", num(a, "top"), num(a, "bottom"), num(a, "left"),
                     num(a, "right"));
            add("Bars top/bottom/left/right", b);
        }
        output();
        if (const json *o = json_at(st, "output"); o && !text(o, "display").empty())
            add("Display", text(o, "display"));
        if (const json *d = json_at(settings, "display")) {
            static const std::map<std::string, std::string> sig = {
                {"sdr_bt709", "SDR, BT.709"}, {"sdr_bt2020", "SDR, BT.2020"}, {"hdr10", "HDR10"}};
            auto f = sig.find(text(d, "output"));
            if (f != sig.end())
                add("Sent as", f->second);
        }
        tracks_shown();
    } else if (info_ == 2) {
        snprintf(b, sizeof b, "%.0f nits", peak);
        add("Brightest in this frame", have ? b : "–");
        snprintf(b, sizeof b, avg < 10 ? "%.1f nits" : "%.0f nits", avg);
        add("Average of this frame", have ? b : "–");
        snprintf(b, sizeof b, "%.0f nits into %.0f", fit, disp);
        add("Tone mapping", !have ? "–" : !mapped ? "Off" : !hdr ? "SDR: not needed" : b);
        add("Curve", mapped ? set("tonemap.curve") : "–");
        if (const json *x = json_at(settings, "tonemap.brightness"); x && x->is_number())
            add("Brightness", fmt_num(x->get<double>(), 1, " stops"));
        if (const json *h = json_at(st, "histogram"); have && h && h->is_array() && h->size() > 1) {
            // Bright parts are small: a square root keeps them visible.
            double top = 0;
            for (size_t i = 1; i < h->size(); i++) // without black (bars)
                top = std::max(top, (*h)[i].get<double>());
            for (const auto &x : *h)
                v->graph.bins.push_back(top > 0 ? float(std::sqrt(std::min(1.0, x.get<double>() / top))) : 0.0f);
            for (float n : {1.0f, 10.0f, 100.0f, 1000.0f, 10000.0f})
                v->graph.ticks.push_back({pq_from_nits(n), std::to_string(int(n))});
            if (peak > 0) v->graph.frame_peak = pq_from_nits(float(peak));
            if (disp > 0) v->graph.display_peak = pq_from_nits(float(disp));
        }
    } else {
        delay();
        if (counters) {
            snprintf(b, sizeof b, "%.0f made, %.0f too late", num(counters, "synthesized"), num(counters, "flow_late"));
            add("In-between frames", b);
        }
        count("Frames shown", {"presented"});
        count("Dropped frames", {"dropped"});
        count("Late screen refreshes", {"late_refreshes"});
        count("Scene cuts", {"scene_cuts"});
        count("Errors", {"flow_failed", "render_errors"});
        gpu();
        ai();
        if (const json *o = json_at(st, "output"); o && !text(o, "gpu").empty())
            add("Graphics card", text(o, "gpu"));
        if (const json *c = json_at(st, "capture"); c && num(c, "temp_c") > 0) {
            snprintf(b, sizeof b, "%.0f °C", num(c, "temp_c"));
            add("Capture card temperature", b);
        }
        if (const json *c = json_at(st, "capture"); c && c->is_object()) {
            snprintf(b, sizeof b, "%.0f", num(c, "missed"));
            add("Capture frames missed", b);
        }
        clock(true);
    }
}

bool Menu::key(const std::string &k, const json &settings, const json &schema, const json &status, json *patch)
{
    *patch = nullptr;
    const bool direct = k == "info" || k == "profiles" || k == "patterns";
    if (!open_ && k != "menu" && !direct)
        return false; // playback keys work as usual
    rev_++;
    fill_profiles(status);
    if (direct && !(open_ && !list_ && page().id == k)) { // straight to a page, also from another
        open_ = true;
        stack_.clear();
        if (k == "info")
            info_ = 0; // the overview
        enter(find(k), settings);
        return true;
    }
    if (!open_) {
        open_ = true;
        return true;
    }
    if (k == "menu" || direct) {
        close();
        return true;
    }
    if (k == "save") {
        action_ = "save";
        return true;
    }
    if (list_) {
        if (k == "up") step_page(-1);
        else if (k == "down") step_page(1);
        else if (k == "ok" || k == "right") enter(page_, settings);
        else if (k == "back") close();
        return true;
    }
    Page &p = page();
    if (k == "back") {
        if (stack_.empty()) {
            list_ = true;
        } else {
            page_ = stack_.back();
            stack_.pop_back();
        }
        return true;
    }
    if (p.id == "info") {
        if (k == "left" || k == "right" || k == "ok")
            info_ = (info_ + (k == "left" ? kInfoPages - 1 : 1)) % kInfoPages;
        return true;
    }
    if (p.items.empty())
        return true;
    if (k == "up") { step(-1, settings); return true; }
    if (k == "down") { step(1, settings); return true; }
    if (!shown(p.items[size_t(p.sel)], settings)) // gone since, from the web page
        step(1, settings);
    const Item &it = p.items[size_t(p.sel)];
    if (k == "undo") {
        if (differs(it, status)) {
            const json &saved = status["saved"];
            *patch = patch_for(it.path, *json_at(saved, it.path));
            if (const json *r = json_at(saved, "aspect.lock_ratio"); r && it.kind == Kind::Lock)
                (*patch)["aspect"]["lock_ratio"] = *r;
        }
        return true;
    }
    if (it.kind == Kind::Link && (k == "ok" || k == "right")) {
        const int from = page_;
        enter(find(it.path), settings);
        stack_.push_back(from);
        return true;
    }
    if (k == "ok") {
        switch (it.kind) {
        case Kind::Save: action_ = "save"; return true;
        case Kind::Revert: action_ = "revert"; return true;
        case Kind::Profile: action_ = "profile:" + it.path; return true;
        case Kind::PatternsOff: action_ = "patterns:off"; return true;
        case Kind::Pattern:
            action_ = "pattern:" + it.path;
            close(); // out of the way
            return true;
        case Kind::Close: close(); return true;
        default: break;
        }
    }
    if (k != "left" && k != "right" && k != "ok")
        return true;
    const int dir = k == "left" ? -1 : 1;
    const json *cur = it.path.empty() ? nullptr : json_at(settings, it.path);
    const json *sc = schema.contains(it.path) ? &schema[it.path] : nullptr;
    switch (it.kind) {
    case Kind::Bool:
        if (cur && cur->is_boolean())
            *patch = patch_for(it.path, !cur->get<bool>());
        break;
    case Kind::Choice:
        if (cur && sc && sc->contains("options")) {
            const auto &opts = (*sc)["options"];
            int i = 0, m = int(opts.size());
            for (int j = 0; j < m; j++)
                if (opts[j] == *cur) i = j;
            *patch = patch_for(it.path, opts[(i + dir + m) % m]);
        }
        break;
    case Kind::Number:
        if (cur && cur->is_number() && k != "ok") {
            double v = cur->get<double>() + dir * it.step;
            v = std::round(v / it.step) * it.step;
            if (sc && sc->contains("min")) v = std::max(v, (*sc)["min"].get<double>());
            if (sc && sc->contains("max")) v = std::min(v, (*sc)["max"].get<double>());
            *patch = patch_for(it.path, v);
        }
        break;
    case Kind::Presets:
        if (cur && cur->is_number()) {
            double v = cur->get<double>();
            int i = 0;
            double best = 1e9;
            for (int j = 0; j < int(it.presets.size()); j++)
                if (std::fabs(it.presets[j] - v) < best) { best = std::fabs(it.presets[j] - v); i = j; }
            int m = int(it.presets.size());
            // Off a preset (a value typed in the web UI): the first step lands on the nearest.
            int ni = best > 0.005 ? i : (i + dir + m) % m;
            *patch = patch_for(it.path, it.presets[size_t(ni)]);
        }
        break;
    case Kind::SubTrack:
    case Kind::AudioTrack: {
        std::vector<int> ids;
        int c;
        const json *list;
        tracks(status, it.kind == Kind::AudioTrack, &ids, &c, &list);
        if (ids.size() > 1 || (ids.size() == 1 && it.kind == Kind::AudioTrack)) {
            auto f = std::find(ids.begin(), ids.end(), c);
            int i = f == ids.end() ? 0 : int(f - ids.begin()), m = int(ids.size());
            int ni = f == ids.end() ? 0 : (i + dir + m) % m;
            *patch = patch_for(it.path, ids[size_t(ni)]);
        }
        break;
    }
    case Kind::Input: {
        std::vector<std::string> ids;
        if (const json *vi = json_at(settings, "input.virtual_inputs"))
            for (auto &[id, v] : vi->items())
                ids.push_back(id);
        if (!ids.empty()) {
            const int m = int(ids.size());
            auto f = std::find(ids.begin(), ids.end(), cur && cur->is_string() ? cur->get<std::string>() : "");
            const int ni = f == ids.end() ? 0 : (int(f - ids.begin()) + dir + m) % m;
            *patch = patch_for(it.path, ids[size_t(ni)]);
        }
        break;
    }
    case Kind::Lock: {
        // Left / right: auto, widen only, then the usual shapes. OK: lock the
        // shape on the screen now, or let go.
        static const std::vector<double> shapes = {1.78, 1.85, 2.00, 2.20, 2.35, 2.39, 2.40};
        const std::string m = cur && cur->is_string() ? cur->get<std::string>() : "auto";
        if (k == "ok") {
            *patch = patch_for(it.path, m == "ratio" ? "auto" : "hold");
            break;
        }
        const int n_all = 2 + int(shapes.size());
        int i = ((m == "widen" ? 1 : 0) + dir + n_all) % n_all;
        if (m == "ratio") {
            // The next shape that way, also from one in between.
            const json *r = json_at(settings, "aspect.lock_ratio");
            const double v = r && r->is_number() ? r->get<double>() : 0;
            i = dir > 0 ? 0 : 1;
            for (int j = 0; j < int(shapes.size()); j++) {
                if (dir > 0 && i == 0 && shapes[size_t(j)] > v + 0.004)
                    i = j + 2;
                if (dir < 0 && shapes[size_t(j)] < v - 0.004)
                    i = j + 2;
            }
        }
        if (i < 2)
            *patch = patch_for(it.path, i == 0 ? "auto" : "widen");
        else
            *patch = json{{"aspect", {{"lock", "ratio"}, {"lock_ratio", shapes[size_t(i - 2)]}}}};
        break;
    }
    default:
        break;
    }
    return true;
}

} // namespace kestrel
