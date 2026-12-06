// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/cube_lut.hpp"

#include <fstream>
#include <sstream>

namespace kestrel {

bool parse_cube(const std::string &text, CubeLut &out, std::string *err)
{
    out = {};
    out.text = text;
    std::istringstream in(text);
    std::string line;
    int lineno = 0;
    auto fail = [&](const std::string &m) {
        if (err) *err = "line " + std::to_string(lineno) + ": " + m;
        return false;
    };
    while (std::getline(in, line)) {
        lineno++;
        size_t s = line.find_first_not_of(" \t\r");
        if (s == std::string::npos || line[s] == '#')
            continue;
        std::istringstream ls(line.substr(s));
        std::string key;
        ls >> key;
        if (key == "TITLE") {
            size_t q0 = line.find('"'), q1 = line.rfind('"');
            if (q0 != std::string::npos && q1 > q0)
                out.title = line.substr(q0 + 1, q1 - q0 - 1);
        } else if (key == "LUT_3D_SIZE") {
            if (!(ls >> out.size) || out.size < 2 || out.size > 256)
                return fail("bad LUT_3D_SIZE");
        } else if (key == "LUT_1D_SIZE") {
            if (!(ls >> out.size_1d) || out.size_1d < 2 || out.size_1d > 65536)
                return fail("bad LUT_1D_SIZE");
        } else if (key == "DOMAIN_MIN") {
            ls >> out.domain_min[0] >> out.domain_min[1] >> out.domain_min[2];
        } else if (key == "DOMAIN_MAX") {
            ls >> out.domain_max[0] >> out.domain_max[1] >> out.domain_max[2];
        } else if (key == "LUT_3D_INPUT_RANGE" || key == "LUT_1D_INPUT_RANGE") {
            float a, b;
            ls >> a >> b;
            for (int c = 0; c < 3; c++) { out.domain_min[c] = a; out.domain_max[c] = b; }
        } else {
            std::istringstream ds(line.substr(s));
            float r, g, b;
            if (!(ds >> r >> g >> b))
                return fail("unexpected '" + key + "'");
            out.data.insert(out.data.end(), {r, g, b});
        }
    }
    size_t want = out.size ? size_t(out.size) * out.size * out.size : size_t(out.size_1d);
    if (want == 0)
        return fail("no LUT size given");
    if (out.size && out.size_1d)
        want += size_t(out.size_1d);
    if (out.data.size() != want * 3) {
        if (err)
            *err = "expected " + std::to_string(want) + " entries, found " +
                   std::to_string(out.data.size() / 3);
        return false;
    }
    return true;
}

bool load_cube(const std::string &path, CubeLut &out, std::string *err)
{
    std::ifstream f(path);
    if (!f) {
        if (err) *err = "cannot open " + path;
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return parse_cube(ss.str(), out, err);
}

} // namespace kestrel
