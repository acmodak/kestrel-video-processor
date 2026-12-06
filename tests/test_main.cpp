// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.hpp"

#include <cstring>

int main(int argc, char **argv)
{
    int run = 0;
    for (auto &c : ktest::registry()) {
        if (argc > 1 && !std::strstr(c.name, argv[1]))
            continue;
        int before = ktest::failures();
        c.fn();
        run++;
        std::fprintf(stderr, "%s %s\n", ktest::failures() == before ? "ok  " : "FAIL", c.name);
    }
    std::fprintf(stderr, "%d tests, %d failed checks\n", run, ktest::failures());
    return ktest::failures() ? 1 : 0;
}
