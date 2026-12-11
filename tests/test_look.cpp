// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysis/look.hpp"
#include "core/settings.hpp"
#include "test.hpp"

#include <cmath>
#include <initializer_list>

using namespace kestrel;

TEST(look_defaults_are_off)
{
    Settings s;
    CHECK(!s.look.any_adjust());
    // Gamut strength default must equal libplacebo's own default (0.8), so
    // the untouched pipeline renders exactly as before.
    CHECK(s.look.gamut_compress == 0.8f);
}

TEST(look_zero_is_identity)
{
    const LookDomain d = look_domain(0.005f, 100.0f);
    LookSettings l;
    for (float n : {0.0f, 0.004f, 0.01f, 0.5f, 18.0f, 50.0f, 99.0f, 100.0f, 150.0f})
        CHECK(look_tone_nits(n, l, d) == n);
    for (float t : {0.0f, 0.1f, 0.5f, 0.9f, 1.0f})
        CHECK(look_tone_t(t, 0, 0, d.mid) == t);
    CHECK(look_chroma_factor(0.3f, 0, 0) == 1.0f);
    CHECK(look_chroma_factor(1.0f, 0, 0) == 1.0f);
}

TEST(look_fixed_points)
{
    for (float peak : {50.0f, 100.0f, 1000.0f}) {
        const LookDomain d = look_domain(0.005f, peak);
        CHECK(d.mid > 0.05f && d.mid < 0.95f);
        for (float s : {-1.0f, -0.5f, 0.5f, 1.0f})
            for (float c : {-1.0f, 0.0f, 1.0f}) {
                CHECK(look_tone_t(0.0f, s, c, d.mid) == 0.0f);
                CHECK(look_tone_t(1.0f, s, c, d.mid) == 1.0f);
                CHECK_NEAR(look_tone_t(d.mid, s, c, d.mid), d.mid, 1e-6);
            }
        // Black and white in nits too.
        LookSettings l;
        l.contrast = 0.7f;
        l.shadows = 0.6f;
        CHECK_NEAR(look_tone_nits(peak, l, d), peak, peak * 1e-4);
        CHECK_NEAR(look_tone_nits(0.005f, l, d), 0.005f, 1e-5);
    }
}

TEST(look_monotonic_and_direction)
{
    const LookDomain d = look_domain(0.005f, 100.0f);
    for (float s : {-1.0f, -0.3f, 0.0f, 0.3f, 1.0f})
        for (float c : {-1.0f, -0.4f, 0.0f, 0.4f, 1.0f}) {
            float prev = -1;
            for (int i = 0; i <= 1000; i++) {
                const float y = look_tone_t(i / 1000.0f, s, c, d.mid);
                CHECK(y >= prev);
                CHECK(y >= 0.0f && y <= 1.0f);
                prev = y;
            }
        }
    const float dark = d.mid * 0.3f, bright = d.mid + (1 - d.mid) * 0.5f;
    CHECK(look_tone_t(dark, 0.5f, 0, d.mid) > dark);  // shadow detail lifts the darks
    CHECK(look_tone_t(dark, -0.5f, 0, d.mid) < dark); // and negative deepens them
    CHECK(look_tone_t(dark, 0, 0.5f, d.mid) < dark);  // contrast: darks down...
    CHECK(look_tone_t(bright, 0, 0.5f, d.mid) > bright); // ...brights up
    CHECK(look_tone_t(bright, 0.5f, 0, d.mid) == bright); // shadows leave the top alone
}

TEST(look_chroma)
{
    CHECK_NEAR(look_chroma_factor(0.3f, 1.0f, 0), 1.5f, 1e-6);
    CHECK_NEAR(look_chroma_factor(0.3f, -1.0f, 0), 0.5f, 1e-6);
    CHECK(look_chroma_factor(0.7f, 0, 1.0f) == 1.0f); // below the fade-in
    CHECK_NEAR(look_chroma_factor(1.0f, 0, 1.0f), 0.0f, 1e-6); // white at the peak
    CHECK(look_chroma_factor(0.9f, 0, 0.5f) < 1.0f);
}

TEST(look_settings_roundtrip_and_ranges)
{
    nlohmann::json patch = {{"look", {{"shadows", 3.0}, {"contrast", -0.25}, {"highlight_desat", 0.4}}}};
    Settings s = merge_settings(Settings{}, patch);
    s.sanitize();
    CHECK(s.look.shadows == 1.0f);
    CHECK(s.look.contrast == -0.25f);
    CHECK(s.look.highlight_desat == 0.4f);
    CHECK(s.look.any_adjust());
    nlohmann::json j = s;
    Settings back = j.get<Settings>();
    CHECK(back.look.contrast == -0.25f);
    CHECK(settings_schema().dump().find("look.highlight_desat") != std::string::npos);
}
