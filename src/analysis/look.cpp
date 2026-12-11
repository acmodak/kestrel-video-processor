// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/look.hpp"

#include "core/color.hpp"
#include "core/settings.hpp"

#include <algorithm>
#include <cmath>

namespace kestrel {

namespace {

// Shadow detail lifts (or deepens) the range from black up to mid grey:
// t' = t + s * a * t * (1 - t/mid)^2. Slope at black = 1 + s*a, so +1 spreads
// the darkest steps three times apart; a is smaller when deepening so the
// curve stays rising (slope at black 0.1 at -1). Black and mid stay put.
constexpr float kShadowLift = 2.0f;
constexpr float kShadowDeepen = 0.9f;
// Contrast: power curves meeting at mid grey with slope 2^contrast there.
// Highlight desaturation fades in from this share of black..white.
constexpr float kDesatStart = 0.8f;
// Saturation -1..+1 scales colour by 0.5..1.5.
constexpr float kSatRange = 0.5f;
constexpr float kSdrWhite = 203.0f; // libplacebo's linear 1.0

float smoothstep(float e0, float e1, float x)
{
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

LookDomain look_domain(float black_nits, float peak_nits)
{
    LookDomain d;
    const float peak = std::max(peak_nits, 1.0f);
    d.black_pq = pq_from_nits(std::clamp(black_nits, 0.0f, peak * 0.5f));
    d.white_pq = pq_from_nits(peak);
    const float mid_nits = 0.18f * std::min(peak, kSdrWhite);
    d.mid = std::clamp((pq_from_nits(mid_nits) - d.black_pq) / std::max(d.white_pq - d.black_pq, 1e-6f), 0.05f, 0.95f);
    return d;
}

float look_tone_t(float t, float shadows, float contrast, float mid)
{
    if (!(t > 0.0f && t < 1.0f))
        return t;
    if (shadows != 0.0f && t < mid) {
        const float a = shadows > 0 ? kShadowLift : kShadowDeepen;
        const float u = 1.0f - t / mid;
        t = t + shadows * a * t * u * u;
    }
    if (contrast != 0.0f) {
        const float g = std::exp2(contrast);
        t = t < mid ? mid * std::pow(t / mid, g) : 1.0f - (1.0f - mid) * std::pow((1.0f - t) / (1.0f - mid), g);
    }
    return t;
}

float look_tone_nits(float nits, const LookSettings &l, const LookDomain &d)
{
    if (l.shadows == 0.0f && l.contrast == 0.0f)
        return nits;
    const float span = d.white_pq - d.black_pq;
    if (span <= 0)
        return nits;
    const float t = (pq_from_nits(std::max(nits, 0.0f)) - d.black_pq) / span;
    const float t2 = look_tone_t(t, l.shadows, l.contrast, d.mid);
    if (t2 == t)
        return nits;
    return nits_from_pq(d.black_pq + t2 * span);
}

float look_chroma_factor(float t, float saturation, float highlight_desat)
{
    return (1.0f + kSatRange * saturation) * (1.0f - highlight_desat * smoothstep(kDesatStart, 1.0f, t));
}

const std::string &look_glsl_header()
{
    static const std::string h = R"(
float look_pq(float nits) {
    float y = pow(max(nits, 0.0) / 10000.0, 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);
}
float look_nits(float pq) {
    float p = pow(clamp(pq, 0.0, 1.0), 1.0 / 78.84375);
    return 10000.0 * pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578125);
}
float look_tone(float t, float s, float c, float mid) {
    if (!(t > 0.0 && t < 1.0))
        return t;
    if (s != 0.0 && t < mid) {
        float a = s > 0.0 ? )" + std::to_string(kShadowLift) + R"( : )" + std::to_string(kShadowDeepen) + R"(;
        float u = 1.0 - t / mid;
        t = t + s * a * t * u * u;
    }
    if (c != 0.0) {
        float g = exp2(c);
        t = t < mid ? mid * pow(t / mid, g) : 1.0 - (1.0 - mid) * pow((1.0 - t) / (1.0 - mid), g);
    }
    return t;
}
)";
    return h;
}

const std::string &look_glsl_body()
{
    static const std::string b = R"(
    {
        vec3 lin = max(color.rgb, vec3(0.0));
        float Y = dot(lin, look_luma);
        if (Y > 0.0) {
            float span = look_dom.y - look_dom.x;
            float t = (look_pq(Y * )" + std::to_string(kSdrWhite) + R"() - look_dom.x) / span;
            float t2 = look_tone(t, look_k.x, look_k.y, look_dom.z);
            float Y2 = t2 == t ? Y : look_nits(look_dom.x + t2 * span) / )" + std::to_string(kSdrWhite) + R"(;
            vec3 c = lin * (Y2 / Y);
            float k = (1.0 + )" + std::to_string(kSatRange) + R"( * look_k.z)
                      * (1.0 - look_k.w * smoothstep()" + std::to_string(kDesatStart) + R"(, 1.0, t2));
            color.rgb = max(vec3(Y2) + (c - vec3(Y2)) * k, vec3(0.0));
        }
    }
)";
    return b;
}

} // namespace kestrel
