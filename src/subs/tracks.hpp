// SPDX-License-Identifier: GPL-3.0-or-later
// Audio and subtitle tracks of a file, and which ones to play.
#pragma once

#include <string>
#include <vector>

namespace kestrel {

struct TrackInfo {
    int id = -1;              // stream index, or kExternalBase + n for a sidecar file
    std::string lang;         // ISO 639-2/T ("eng"), "" when unknown
    std::string title, codec;
    bool forced = false;      // only foreign-language parts / signs
    bool is_default = false;
    bool sdh = false;         // for the deaf and hard of hearing
    bool text = true;         // subtitles: text (rendered) or image (decoded bitmaps)
    bool external = false;    // a sidecar file next to the film
    std::string path;         // sidecar file
    int channels = 0;         // audio
};

constexpr int kExternalBase = 10000;

// "en", "eng", "English" -> "eng". Unknown codes are returned lower-cased.
std::string normalize_lang(const std::string &code);
// "en, fre ,de" -> {"eng", "fra", "deu"}
std::vector<std::string> parse_lang_list(const std::string &list);

// Audio track to play: the first preferred language, then the file's default,
// then the one with most channels. -1 when there are none.
int choose_audio(const std::vector<TrackInfo> &audio, const std::string &prefs);

// Subtitle track to show (-1: none).
//   off:    never
//   forced: only forced subtitles, in the audio's language
//   auto:   if the audio is in a preferred language, as "forced"; otherwise
//           full subtitles in the first preferred language that has them
//   on:     full subtitles in the first preferred language (else the default track)
int choose_subtitle(const std::vector<TrackInfo> &subs, const std::string &mode, const std::string &prefs,
                    const std::string &audio_lang);

// Sidecar subtitle files for a film: "Film.srt", "Film.en.srt",
// "Film.en.forced.ass", "Film.eng.sdh.srt"... found in the film's folder.
std::vector<TrackInfo> find_sidecar_subtitles(const std::string &film_path);

} // namespace kestrel
