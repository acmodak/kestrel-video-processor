// SPDX-License-Identifier: GPL-3.0-or-later
// Blu-ray paths: which disc, and which of its playlists, a path means.
#pragma once
#include <optional>
#include <string>

namespace kestrel {

struct DiscPath {
    std::string root;  // the folder that holds BDMV, or a disc image
    int playlist = -1; // PLAYLIST/NNNNN.mpls; -1 = the main film
};

// A Blu-ray folder, its BDMV folder, index.bdmv, MovieObject.bdmv, a playlist
// (also "film.iso/BDMV/PLAYLIST/00800.mpls") or a disc image (.iso, .img, .udf).
// Anything else, a single .m2ts included, is an ordinary file: nullopt. An
// image may still hold something other than a Blu-ray.
std::optional<DiscPath> parse_disc_path(const std::string &path);

} // namespace kestrel
