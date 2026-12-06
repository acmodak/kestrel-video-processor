// SPDX-License-Identifier: GPL-3.0-or-later
#include "subs/tracks.hpp"

#include <algorithm>
#include <cctype>
#include <dirent.h>
#include <map>

namespace kestrel {

static std::string lower(std::string s)
{
    for (char &c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string normalize_lang(const std::string &code)
{
    // ISO 639-1, 639-2/B and English names -> 639-2/T, for the common languages.
    static const std::map<std::string, std::string> m = {
        {"en", "eng"}, {"english", "eng"},
        {"fr", "fra"}, {"fre", "fra"}, {"french", "fra"},
        {"de", "deu"}, {"ger", "deu"}, {"german", "deu"},
        {"es", "spa"}, {"spanish", "spa"},
        {"it", "ita"}, {"italian", "ita"},
        {"pt", "por"}, {"portuguese", "por"},
        {"nl", "nld"}, {"dut", "nld"}, {"dutch", "nld"},
        {"sv", "swe"}, {"swedish", "swe"},
        {"no", "nor"}, {"nb", "nor"}, {"nob", "nor"}, {"norwegian", "nor"},
        {"da", "dan"}, {"danish", "dan"},
        {"fi", "fin"}, {"finnish", "fin"},
        {"pl", "pol"}, {"polish", "pol"},
        {"cs", "ces"}, {"cze", "ces"}, {"czech", "ces"},
        {"hu", "hun"}, {"hungarian", "hun"},
        {"el", "ell"}, {"gre", "ell"}, {"greek", "ell"},
        {"ru", "rus"}, {"russian", "rus"},
        {"uk", "ukr"}, {"ukrainian", "ukr"},
        {"tr", "tur"}, {"turkish", "tur"},
        {"ar", "ara"}, {"arabic", "ara"},
        {"he", "heb"}, {"hebrew", "heb"},
        {"hi", "hin"}, {"hindi", "hin"},
        {"ja", "jpn"}, {"japanese", "jpn"},
        {"zh", "zho"}, {"chi", "zho"}, {"chinese", "zho"},
        {"ko", "kor"}, {"korean", "kor"},
        {"th", "tha"}, {"thai", "tha"},
        {"ro", "ron"}, {"rum", "ron"}, {"romanian", "ron"},
        {"is", "isl"}, {"ice", "isl"}, {"icelandic", "isl"},
    };
    std::string s = lower(code);
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); }),
            s.end());
    // "en-US", "pt_BR" -> the language part
    auto cut = s.find_first_of("-_");
    if (cut != std::string::npos && cut > 0)
        s = s.substr(0, cut);
    auto it = m.find(s);
    return it != m.end() ? it->second : s;
}

std::vector<std::string> parse_lang_list(const std::string &list)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : list + ",") {
        if (c == ',' || c == ';' || c == ' ') {
            if (!cur.empty()) {
                std::string n = normalize_lang(cur);
                if (!n.empty() && std::find(out.begin(), out.end(), n) == out.end())
                    out.push_back(n);
            }
            cur.clear();
        } else {
            cur += c;
        }
    }
    return out;
}

int choose_audio(const std::vector<TrackInfo> &audio, const std::string &prefs)
{
    if (audio.empty())
        return -1;
    for (const std::string &l : parse_lang_list(prefs)) {
        const TrackInfo *best = nullptr;
        for (const auto &t : audio)
            if (t.lang == l && (!best || (t.is_default && !best->is_default) ||
                                (t.is_default == best->is_default && t.channels > best->channels)))
                best = &t;
        if (best)
            return best->id;
    }
    for (const auto &t : audio)
        if (t.is_default)
            return t.id;
    const TrackInfo *best = &audio[0];
    for (const auto &t : audio)
        if (t.channels > best->channels)
            best = &t;
    return best->id;
}

// Best full (or forced) track in language l: default first, SDH last,
// embedded before sidecar files.
static const TrackInfo *best_in(const std::vector<TrackInfo> &subs, const std::string &l, bool forced)
{
    const TrackInfo *best = nullptr;
    auto score = [](const TrackInfo &t) { return (t.is_default ? 4 : 0) + (t.sdh ? 0 : 2) + (t.external ? 0 : 1); };
    for (const auto &t : subs)
        if (t.forced == forced && (l.empty() || t.lang == l) && (!best || score(t) > score(*best)))
            best = &t;
    return best;
}

int choose_subtitle(const std::vector<TrackInfo> &subs, const std::string &mode, const std::string &prefs,
                    const std::string &audio_lang)
{
    if (subs.empty() || mode == "off")
        return -1;
    const auto langs = parse_lang_list(prefs);
    const std::string alang = normalize_lang(audio_lang);
    auto forced_for_audio = [&]() -> int {
        // Forced subtitles translate the parts not in the audio's language, so
        // they must match the language the viewer reads: the audio's, or the
        // first preferred one.
        for (const std::string &l : {alang, langs.empty() ? std::string() : langs[0]})
            if (!l.empty())
                if (const TrackInfo *t = best_in(subs, l, true))
                    return t->id;
        return -1;
    };
    auto full = [&]() -> int {
        for (const std::string &l : langs)
            if (const TrackInfo *t = best_in(subs, l, false))
                return t->id;
        return -1;
    };
    if (mode == "forced")
        return forced_for_audio();
    if (mode == "auto") {
        bool understood = langs.empty() || alang.empty() ||
                          std::find(langs.begin(), langs.end(), alang) != langs.end();
        return understood ? forced_for_audio() : full();
    }
    // on
    int id = full();
    if (id >= 0)
        return id;
    if (const TrackInfo *t = best_in(subs, "", false))
        return t->id;
    return subs[0].id;
}

std::vector<TrackInfo> find_sidecar_subtitles(const std::string &film_path)
{
    std::vector<TrackInfo> out;
    auto slash = film_path.find_last_of('/');
    std::string dir = slash == std::string::npos ? "." : film_path.substr(0, slash);
    std::string file = slash == std::string::npos ? film_path : film_path.substr(slash + 1);
    auto dot = file.find_last_of('.');
    std::string base = dot == std::string::npos ? file : file.substr(0, dot);
    DIR *d = opendir(dir.c_str());
    if (!d)
        return out;
    std::vector<std::string> names;
    while (dirent *e = readdir(d))
        names.push_back(e->d_name);
    closedir(d);
    std::sort(names.begin(), names.end());
    int n = 0;
    for (const std::string &name : names) {
        if (name.size() <= base.size() || name.compare(0, base.size(), base) != 0 || name[base.size()] != '.')
            continue;
        auto edot = name.find_last_of('.');
        std::string ext = lower(name.substr(edot + 1));
        if (ext != "srt" && ext != "ass" && ext != "ssa" && ext != "vtt")
            continue;
        TrackInfo t;
        t.id = kExternalBase + n++;
        t.external = true;
        t.text = true;
        t.codec = ext;
        t.path = dir + "/" + name;
        t.title = name;
        // Tokens between the film's name and the extension: language, flags.
        std::string mid = edot > base.size() ? name.substr(base.size() + 1, edot - base.size() - 1) : std::string();
        std::string tok;
        for (char c : mid + ".") {
            if (c == '.' || c == '_' || c == '-') {
                std::string l = lower(tok);
                if (l == "forced" || l == "foreign")
                    t.forced = true;
                else if (l == "sdh" || l == "cc" || l == "hi")
                    t.sdh = true;
                else if (l == "default")
                    t.is_default = true;
                else if (!l.empty() && t.lang.empty() && normalize_lang(l).size() == 3)
                    t.lang = normalize_lang(l);
                tok.clear();
            } else {
                tok += c;
            }
        }
        out.push_back(t);
    }
    return out;
}

} // namespace kestrel
