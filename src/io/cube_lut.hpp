// SPDX-License-Identifier: GPL-3.0-or-later
// .cube 3D LUT files (Resolve / Adobe format), validated before the GPU sees them.
#pragma once

#include <string>
#include <vector>

namespace kestrel {

struct CubeLut {
    std::string title;
    int size = 0;                 // N for an N x N x N LUT (0 if 1D only)
    int size_1d = 0;
    float domain_min[3] = {0, 0, 0}, domain_max[3] = {1, 1, 1};
    std::vector<float> data;      // RGB triples, red fastest
    std::string text;             // original file text (handed to libplacebo)
};

bool parse_cube(const std::string &text, CubeLut &out, std::string *err = nullptr);
bool load_cube(const std::string &path, CubeLut &out, std::string *err = nullptr);

} // namespace kestrel
