// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/color.hpp"
#include "test.hpp"

using namespace kestrel;

TEST(pq_known_values)
{
    // Reference points of ST 2084.
    CHECK_NEAR(pq_from_nits(0), 0.0, 1e-6);
    CHECK_NEAR(pq_from_nits(10000), 1.0, 1e-6);
    CHECK_NEAR(pq_from_nits(100), 0.5081, 2e-4);
    CHECK_NEAR(pq_from_nits(1000), 0.7518, 2e-4);
}

TEST(pq_round_trip)
{
    for (float n : {0.01f, 0.5f, 5.0f, 48.0f, 203.0f, 1000.0f, 4000.0f})
        CHECK_NEAR(nits_from_pq(pq_from_nits(n)), n, n * 1e-3);
}
