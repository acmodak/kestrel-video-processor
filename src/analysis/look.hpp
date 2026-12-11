// SPDX-License-Identifier: GPL-3.0-or-later
// Look controls: taste adjustments applied to the display-referred picture,
// after tone mapping, before the calibration LUT.
//
// Brightness is shaped in PQ between the display's black and white, so the
// same setting looks alike on a 50-nit projector and a 1000-nit panel. Black,
// mid grey and white never move. Colour is scaled around each pixel's own
// luminance, so hue is kept. Every control at 0 is an exact no-op: the GPU
// step is then not added at all (bit-identical output).
#pragma once

#include <string>

namespace kestrel {

struct LookSettings;

struct LookDomain {
    float black_pq = 0;  // display black, PQ 0..1
    float white_pq = 0;  // display white (peak), PQ 0..1
    float mid = 0.5f;    // mid grey as a share of black..white in PQ (0..1)
};

// Mid grey = 18 % of diffuse white, diffuse white = min(display peak, 203 nits).
LookDomain look_domain(float black_nits, float peak_nits);

// The brightness shaping on t = share of black..white in PQ (0..1).
// f(0) = 0, f(mid) = mid (with shadows at 0), f(1) = 1, monotonic.
float look_tone_t(float t, float shadows, float contrast, float mid);

// Same on absolute nits for a given display (used for the curve graph).
float look_tone_nits(float nits, const LookSettings &l, const LookDomain &d);

// Colour factor for a pixel at t (after shaping): saturation scale with the
// highlight desaturation fade-out. 1 = unchanged.
float look_chroma_factor(float t, float saturation, float highlight_desat);

// GLSL for a libplacebo colour hook: helper functions (header) and the body.
// The body expects `color` in linear light (1.0 = 203 nits) and the variables
// look_luma (vec3 luminance weights), look_dom (vec3: black_pq, white_pq, mid)
// and look_k (vec4: shadows, contrast, saturation, highlight_desat). Mirrors
// the functions above (same constants).
const std::string &look_glsl_header();
const std::string &look_glsl_body();

} // namespace kestrel
