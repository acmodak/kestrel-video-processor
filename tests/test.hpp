// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal test harness (no external dependency).
#pragma once

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace ktest {

struct Case {
    const char *name;
    std::function<void()> fn;
};

inline std::vector<Case> &registry()
{
    static std::vector<Case> r;
    return r;
}
inline int &failures()
{
    static int f = 0;
    return f;
}

struct Reg {
    Reg(const char *n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};

} // namespace ktest

#define KT_CAT2(a, b) a##b
#define KT_CAT(a, b) KT_CAT2(a, b)
#define TEST(name)                                                                     \
    static void KT_CAT(test_fn_, name)();                                              \
    static ktest::Reg KT_CAT(test_reg_, name)(#name, KT_CAT(test_fn_, name));          \
    static void KT_CAT(test_fn_, name)()

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            ktest::failures()++;                                                       \
        }                                                                              \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                          \
    do {                                                                               \
        double _a = (a), _b = (b);                                                     \
        if (!(std::fabs(_a - _b) <= (eps))) {                                          \
            std::fprintf(stderr, "  FAIL %s:%d: %s = %g, expected %g (+-%g)\n",        \
                         __FILE__, __LINE__, #a, _a, _b, double(eps));                 \
            ktest::failures()++;                                                       \
        }                                                                              \
    } while (0)
