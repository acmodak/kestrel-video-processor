// SPDX-License-Identifier: GPL-3.0-or-later
// SMPTE ST 2084 (PQ) helpers. Luminance is in cd/m² (nits).
#pragma once

namespace kestrel {

constexpr float kPqMaxNits = 10000.0f;

// nits -> PQ signal [0,1]
float pq_from_nits(float nits);
// PQ signal [0,1] -> nits
float nits_from_pq(float pq);

// Gamma-style SDR encode/decode helpers for an SDR display of given peak.
float bt1886_eotf(float v, float white_nits, float black_nits);

} // namespace kestrel
