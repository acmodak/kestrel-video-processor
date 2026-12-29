// SPDX-License-Identifier: GPL-3.0-or-later
// AI upscaling: the settings, when it is used, and when it is given up.
#include "core/ai_upscale.hpp"
#include "test.hpp"

using namespace kestrel;

namespace {
ScalingSettings with(const std::string &ai, bool upscale = true)
{
    ScalingSettings s;
    s.upscale = upscale;
    s.ai_upscaler = ai;
    return s;
}
AiContext uhd()
{
    AiContext c;
    c.out_w = 3840;
    c.out_h = 2160;
    return c;
}
} // namespace

TEST(ai_upscale_is_off_by_default_and_checked)
{
    Settings s;
    CHECK(s.scaling.ai_upscaler == "off" && s.scaling.ai_shader_path.empty());
    CHECK(merge_settings(s, {{"scaling", {{"ai_upscaler", "artcnn_c4f32"}}}}).scaling.ai_upscaler == "artcnn_c4f32");
    CHECK(merge_settings(s, {{"scaling", {{"ai_upscaler", "nonsense"}}}}).scaling.ai_upscaler == "off");
    // A config file from before has neither: still off.
    nlohmann::json old = s;
    old["scaling"].erase("ai_upscaler");
    old["scaling"].erase("ai_shader_path");
    CHECK(old.get<Settings>().scaling.ai_upscaler == "off");
    auto sc = settings_schema();
    CHECK(sc["scaling.ai_upscaler"]["options"].size() == 4);
    CHECK(sc["scaling.ai_shader_path"]["type"] == "string");
}

TEST(ai_upscale_belongs_to_each_input)
{
    Settings doc;
    doc.scaling.upscale = true;
    doc.input.virtual_inputs["in01"] = {"Player", "decklink:0"};
    doc.input.selected = "in01";
    doc = edit_settings(doc, {{"scaling", {{"ai_upscaler", "artcnn_c4f16"}}}});
    CHECK(doc.scaling.ai_upscaler == "off"); // the shared settings are untouched
    CHECK(effective_settings(doc).scaling.ai_upscaler == "artcnn_c4f16");
}

TEST(ai_upscale_only_for_films_smaller_than_the_output)
{
    const auto s = with("artcnn_c4f16");
    CHECK(ai_not_used(s, uhd(), 1920, 1080).empty());
    CHECK(ai_not_used(s, uhd(), 1920, 800).empty());  // scope film without its bars
    CHECK(ai_not_used(s, uhd(), 1440, 1080).empty()); // 4:3
    CHECK(ai_not_used(s, uhd(), 720, 480).empty());
    CHECK(ai_not_used(s, uhd(), 2560, 1440).empty());
    CHECK(!ai_not_used(s, uhd(), 3840, 2160).empty());
    CHECK(!ai_not_used(s, uhd(), 3840, 1600).empty()); // a 4K film fills the width
    CHECK(!ai_not_used(s, uhd(), 3000, 1000).empty()); // 1.28 x across
    // Exactly 1.3 is not more than 1.3.
    AiContext c;
    c.out_w = 1300;
    c.out_h = 1300;
    CHECK(!ai_not_used(s, c, 1000, 1000).empty());
    CHECK(ai_not_used(s, c, 999, 999).empty());
}

TEST(ai_upscale_needs_upscale_on_and_no_game_mode)
{
    CHECK(!ai_not_used(with("off"), uhd(), 1920, 1080).empty());
    CHECK(!ai_not_used(with("artcnn_c4f16", false), uhd(), 1920, 1080).empty());
    AiContext game = uhd();
    game.blocked = "game mode";
    CHECK(ai_not_used(with("artcnn_c4f16"), game, 1920, 1080) == "game mode");
}

TEST(ai_choice_tells_when_two_settings_make_the_same_picture)
{
    CHECK(ai_choice(with("off")).empty());
    CHECK(ai_choice(with("artcnn_c4f16", false)).empty()); // Upscale off: never used
    CHECK(ai_choice(with("artcnn_c4f16")) != ai_choice(with("artcnn_c4f32")));
    auto a = with("file"), b = with("file");
    a.ai_shader_path = "/x/one.glsl";
    b.ai_shader_path = "/x/two.glsl";
    CHECK(ai_choice(a) != ai_choice(b));
    CHECK(ai_model_name(a) == "one.glsl");
    auto c = with("artcnn_c4f16"), d = c;
    d.ai_shader_path = "/x/unused.glsl";
    CHECK(ai_choice(c) == ai_choice(d));
}

TEST(ai_budget_gives_up_only_when_it_stays_slow)
{
    const double limit = AiBudget::limit_ms(24);
    CHECK_NEAR(limit, 1000.0 * 0.4 / 24, 1e-9);
    AiBudget b;
    for (int i = 0; i < 1000; i++)
        CHECK(!b.too_slow(limit * 0.9, 24));
    // A spike (a shader being built, the desktop) is not staying slow.
    CHECK(!b.too_slow(limit * 5, 24));
    for (int i = 0; i < 1000; i++)
        CHECK(!b.too_slow(limit * 0.5, 24));
    // A little over: after kFrames frames, not before.
    b.reset();
    int n = 0;
    while (!b.too_slow(limit * 1.2, 24) && n < 1000)
        n++;
    CHECK(n + 1 == AiBudget::kFrames);
    // Longer than a film frame lasts: sooner.
    b.reset();
    n = 0;
    while (!b.too_slow(100, 24) && n < 1000)
        n++;
    CHECK(n + 1 == AiBudget::kFramesFar);
    // Frames with no measurement say nothing.
    b.reset();
    for (int i = 0; i < 1000; i++)
        CHECK(!b.too_slow(0, 24));
}

TEST(ai_compare_sides)
{
    Settings s;
    s.scaling = with("artcnn_c4f32");
    s.scaling.upscaler = "spline36";
    s.look.contrast = 0.3f;
    const Settings u = compare_upscaler(s);
    CHECK(u.scaling.ai_upscaler == "off" && u.scaling.upscaler == "ewa_lanczossharp");
    CHECK_NEAR(u.look.contrast, 0.3, 1e-6); // everything else as on the left
    CHECK(compare_original(s).scaling.ai_upscaler == "off");
    Settings held = s;
    held.scaling.ai_upscaler = "artcnn_c4f16";
    CHECK(compare_side_b(s, held).scaling.ai_upscaler == "artcnn_c4f16");
    CHECK(merge_settings(s, {{"compare", {{"mode", "upscaler"}}}}).compare.mode == "upscaler");
}
