// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/disc_path.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace kestrel {

std::optional<DiscPath> parse_disc_path(const std::string &path)
{
    std::string p = path;
    while (p.size() > 1 && p.back() == '/')
        p.pop_back();
    std::string low = p;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    auto ends = [&](const std::string &s) {
        return low.size() > s.size() && low.compare(low.size() - s.size(), s.size(), s) == 0;
    };
    auto without = [&](size_t n) { return p.substr(0, p.size() - n); };

    if (ends(".mpls")) {
        // .../BDMV/PLAYLIST/NNNNN.mpls
        const std::string dir = "/bdmv/playlist/";
        const size_t at = low.rfind(dir);
        if (at == std::string::npos || at == 0)
            return std::nullopt;
        const std::string number = low.substr(at + dir.size(), low.size() - at - dir.size() - 5);
        if (number.empty() || number.size() > 5 ||
            !std::all_of(number.begin(), number.end(), [](unsigned char c) { return std::isdigit(c); }))
            return std::nullopt;
        return DiscPath{p.substr(0, at), std::stoi(number)};
    }
    for (const std::string s : {"/bdmv/index.bdmv", "/bdmv/movieobject.bdmv", "/bdmv"})
        if (ends(s))
            return DiscPath{without(s.size()), -1};
    if (ends(".iso") || ends(".img") || ends(".udf"))
        return DiscPath{p, -1};
    std::error_code ec;
    if (std::filesystem::is_directory(p + "/BDMV", ec))
        return DiscPath{p, -1};
    return std::nullopt;
}

} // namespace kestrel
