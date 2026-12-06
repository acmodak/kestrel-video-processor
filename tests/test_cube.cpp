// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/cube_lut.hpp"
#include "test.hpp"

#include <sstream>

using namespace kestrel;

static std::string identity_cube(int n)
{
    std::ostringstream s;
    s << "# test\nTITLE \"identity\"\nLUT_3D_SIZE " << n << "\n";
    for (int b = 0; b < n; b++)
        for (int g = 0; g < n; g++)
            for (int r = 0; r < n; r++)
                s << r / float(n - 1) << " " << g / float(n - 1) << " " << b / float(n - 1) << "\n";
    return s.str();
}

TEST(cube_parses_identity)
{
    CubeLut l;
    std::string err;
    CHECK(parse_cube(identity_cube(17), l, &err));
    CHECK(l.size == 17);
    CHECK(l.title == "identity");
    CHECK(l.data.size() == size_t(17 * 17 * 17 * 3));
    CHECK_NEAR(l.data[3], 1.0 / 16, 1e-5); // second entry: red steps first
}

TEST(cube_rejects_truncated)
{
    std::string t = identity_cube(5);
    t = t.substr(0, t.size() - 20);
    CubeLut l;
    std::string err;
    CHECK(!parse_cube(t, l, &err));
    CHECK(!err.empty());
}
