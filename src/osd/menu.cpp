// SPDX-License-Identifier: GPL-3.0-or-later
#include "osd/menu.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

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
    pages_ = {
        {"main", "Kestrel", {
            {"Picture", K::Link, "picture"},
            {"Picture shape", K::Link, "shape"},
            {"Motion", K::Link, "motion"},
            {"Subtitles and audio", K::Link, "subs"},
            {"Geometry", K::Link, "geometry"},
            {"Input", K::Input, "input.selected"},
            {"Information", K::Link, "info"},
            {"Close", K::Close, ""},
        }},
        {"picture", "Picture", {
            {"Tone mapping", K::Bool, "tonemap.enabled"},
            {"Curve", K::Choice, "tonemap.curve"},
            {"Brightness", K::Number, "tonemap.brightness", 0.1, {}, " stops", 1},
            {"Scene brightness", K::Number, "tonemap.scene_target", 5, {}, "", 0},
            {"Highlight knee", K::Number, "tonemap.knee", 0.05, {}, "", 2},
            {"Highlight steepness", K::Number, "tonemap.steepness", 0.05, {}, "", 2},
            {"Contrast recovery", K::Number, "tonemap.contrast_recovery", 0.05, {}, "", 2},
            {"Shadow detail", K::Number, "look.shadows", 0.05, {}, "", 2},
            {"Contrast", K::Number, "look.contrast", 0.05, {}, "", 2},
            {"Saturation", K::Number, "look.saturation", 0.05, {}, "", 2},
            {"Highlight desat", K::Number, "look.highlight_desat", 0.05, {}, "", 2},
            {"Display peak", K::Number, "display.peak_nits", 5, {}, " nits", 0},
            {"3D LUT", K::Bool, "calibration.enabled"},
            {"AI upscaling", K::Choice, "scaling.ai_upscaler"},
            {"Compare", K::Choice, "compare.mode"},
            {"Compare layout", K::Choice, "compare.layout"},
            {"Compare line", K::Number, "compare.split", 0.05, {}, "", 2},
        }},
        {"shape", "Picture shape", {
            {"Fit", K::Choice, "aspect.mode"},
            {"Screen shape", K::Presets, "aspect.screen_aspect", 0, {1.78, 1.85, 1.90, 2.00, 2.20, 2.35, 2.37, 2.39, 2.40}, "", 2},
            {"Vertical position", K::Choice, "aspect.vertical_anchor"},
            {"Aspect lock", K::Lock, "aspect.lock"},
            {"Keep lock for next film", K::Bool, "aspect.lock_keep"},
            {"Detect black bars", K::Bool, "aspect.auto_detect"},
            {"Keep subtitles in view", K::Bool, "aspect.keep_subtitles"},
            {"NLS strength", K::Number, "aspect.nls_strength", 0.05, {}, "", 2},
            {"NLS squeeze", K::Number, "aspect.nls_squeeze", 0.05, {}, "", 2},
            {"NLS crop", K::Number, "aspect.nls_crop", 0.01, {}, "", 2},
        }},
        {"motion", "Motion", {
            {"Interpolation", K::Bool, "interp.enabled"},
            {"Method", K::Choice, "interp.mode"},
            {"Smoothness", K::Number, "interp.strength", 0.1, {}, "", 1},
            {"Smooth only motion faster than", K::Number, "interp.adapt_seconds", 1, {}, " s", 0},
            {"Fully smooth or film", K::Bool, "interp.adapt_whole"},
            {"Game mode", K::Choice, "input.game_mode"},
        }},
        {"subs", "Subtitles and audio", {
            {"Subtitles", K::SubTrack, "subtitles.track"},
            {"Audio", K::AudioTrack, "audio.track"},
            {"Show subtitles", K::Choice, "subtitles.mode"},
            {"Subtitle size", K::Number, "subtitles.scale", 0.1, {}, "", 1},
            {"Subtitle brightness", K::Number, "subtitles.nits", 10, {}, " nits", 0},
            {"Lip sync", K::Number, "audio.delay_ms", 10, {}, " ms", 0},
        }},
        {"geometry", "Geometry", {
            {"Geometry correction", K::Bool, "geometry.enabled"},
            {"Pattern", K::Choice, "geometry.pattern"},
        }},
        {"info", "Information", {
            {"", K::Info, ""},
        }},
    };
}

const Menu::Page &Menu::page() const { return pages_[size_t(page_)]; }

void Menu::close()
{
    if (open_)
        rev_++;
    open_ = false;
    stack_.clear();
    page_ = sel_ = 0;
}

static std::string fmt_num(double v, int decimals, const std::string &unit)
{
    char b[64];
    snprintf(b, sizeof b, "%.*f%s", decimals, v, unit.c_str());
    std::string s = b;
    return s == "-0" + unit ? "0" + unit : s;
}

static std::string nice(const std::string &s)
{
    std::string o = s;
    std::replace(o.begin(), o.end(), '_', ' ');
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

MenuView Menu::view(const json &settings, const json &schema, const json &status) const
{
    MenuView v;
    const Page &p = page();
    v.title = p.title;
    if (p.id == "info") {
        v.lines = info_lines(status);
        v.hint = "Back: return";
        return v;
    }
    v.hint = page_ == 0 ? "OK: open · Back: close" : "← → change · Back: return";
    for (size_t i = 0; i < p.items.size(); i++) {
        const Item &it = p.items[i];
        MenuLine l;
        l.label = it.label;
        l.selected = int(i) == sel_;
        const json *cur = it.path.empty() ? nullptr : json_at(settings, it.path);
        switch (it.kind) {
        case Kind::Link: l.link = true; break;
        case Kind::Close: break;
        case Kind::Bool: l.value = cur && cur->is_boolean() && cur->get<bool>() ? "On" : "Off"; break;
        case Kind::Choice: l.value = cur && cur->is_string() ? nice(cur->get<std::string>()) : "–"; break;
        case Kind::Number:
        case Kind::Presets:
            l.value = cur && cur->is_number() ? fmt_num(cur->get<double>(), it.decimals, it.unit) : "–";
            break;
        case Kind::SubTrack:
        case Kind::AudioTrack: {
            std::vector<int> ids;
            int c;
            const json *list;
            const bool audio = it.kind == Kind::AudioTrack;
            tracks(status, audio, &ids, &c, &list);
            if (list->empty()) {
                l.value = "none";
            } else if ((!audio && c == -2) || (audio && c < 0)) {
                l.value = "Off";
            } else {
                l.value = "–";
                for (const auto &t : *list)
                    if (t.value("id", -9) == c)
                        l.value = track_name(t, audio);
            }
            break;
        }
        case Kind::Input: {
            const json *vi = json_at(settings, "input.virtual_inputs");
            const std::string id = cur && cur->is_string() ? cur->get<std::string>() : "";
            l.value = !vi || vi->empty() ? "none set up" : vi->contains(id) ? (*vi)[id].value("name", id) : "–";
            break;
        }
        case Kind::Lock: {
            const std::string m = cur && cur->is_string() ? cur->get<std::string>() : "auto";
            const json *r = json_at(settings, "aspect.lock_ratio");
            l.value = m == "ratio" && r && r->is_number() ? fmt_num(r->get<double>(), 2, "") + " locked"
                      : m == "widen"                      ? "Widen only"
                                                          : "Auto";
            break;
        }
        case Kind::Info: break;
        }
        (void)schema;
        v.lines.push_back(l);
    }
    return v;
}

std::vector<MenuLine> Menu::info_lines(const json &st) const
{
    std::vector<MenuLine> out;
    auto add = [&](const std::string &k, const std::string &v) {
        MenuLine l;
        l.label = k;
        l.value = v;
        l.info = true;
        out.push_back(l);
    };
    char b[128];
    const json *s = json_at(st, "source");
    if (s && s->value("height", 0) > 0) {
        snprintf(b, sizeof b, "%dx%d  %.3f fps  %s", s->value("width", 0), s->value("height", 0),
                 s->value("fps", 0.0), s->value("hdr", false) ? "HDR" : "SDR");
        add("Source", b);
    } else {
        add("Source", "none");
    }
    if (const json *o = json_at(st, "output")) {
        snprintf(b, sizeof b, "%dx%d  %.3f Hz", o->value("width", 0), o->value("height", 0), o->value("refresh", 0.0));
        add("Output", b);
    }
    if (const json *a = json_at(st, "ai_upscaling"); a && a->value("setting", std::string("off")) != "off") {
        const std::string state = a->value("state", std::string()), why = a->value("reason", std::string());
        snprintf(b, sizeof b, ", %.1f ms", a->value("gpu_ms", 0.0));
        add("AI upscaling", state == "active" ? a->value("model", std::string()) + b
                                              : (state == "idle" ? "not used" : "off") + (why.empty() ? "" : ": " + why));
    }
    if (const json *t = json_at(st, "tone")) {
        snprintf(b, sizeof b, "%.0f nits, fitted to %.0f", t->value("frame_peak_nits", 0.0),
                 t->value("target_peak_nits", 0.0));
        add("Frame peak", b);
    }
    if (const json *a = json_at(st, "aspect")) {
        snprintf(b, sizeof b, "%.2f:1%s", a->value("ratio", 0.0), a->value("subtitles", false) ? ", subtitles in bar" : "");
        add("Shape", b);
    }
    if (const json *c = json_at(st, "counters")) {
        snprintf(b, sizeof b, "%lld made, %lld late, %lld dropped", (long long)c->value("synthesized", 0LL),
                 (long long)c->value("flow_late", 0LL), (long long)c->value("dropped", 0LL));
        add("Frames", b);
    }
    if (const json *c = json_at(st, "clock"))
        add("Clock", c->value("mode", std::string("?")) + (st.value("game_mode", false) ? ", game mode" : ""));
    return out;
}

bool Menu::key(const std::string &k, const json &settings, const json &schema, const json &status, json *patch)
{
    *patch = nullptr;
    if (!open_) {
        if (k != "menu" && k != "info")
            return false; // playback keys work as usual
        open_ = true;
        page_ = sel_ = 0;
        stack_.clear();
        if (k == "info")
            for (size_t i = 0; i < pages_.size(); i++)
                if (pages_[i].id == "info") {
                    stack_.push_back({0, 0});
                    page_ = int(i);
                }
        rev_++;
        return true;
    }
    rev_++;
    const Page &p = page();
    const int n = int(p.items.size());
    if (k == "menu" || k == "info") {
        close();
        return true;
    }
    if (k == "back") {
        if (stack_.empty()) {
            close();
        } else {
            page_ = stack_.back().first;
            sel_ = stack_.back().second;
            stack_.pop_back();
        }
        return true;
    }
    if (p.id == "info")
        return true; // read-only; swallow other keys
    if (k == "up") { sel_ = (sel_ + n - 1) % n; return true; }
    if (k == "down") { sel_ = (sel_ + 1) % n; return true; }
    const Item &it = p.items[size_t(sel_)];
    if (k == "ok" && it.kind == Kind::Link) {
        for (size_t i = 0; i < pages_.size(); i++)
            if (pages_[i].id == it.path) {
                stack_.push_back({page_, sel_});
                page_ = int(i);
                sel_ = 0;
            }
        return true;
    }
    if (k == "ok" && it.kind == Kind::Close) {
        close();
        return true;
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
