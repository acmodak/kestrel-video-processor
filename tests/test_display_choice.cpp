// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/display_choice.hpp"
#include "test.hpp"

using namespace kestrel;

TEST(display_by_name_then_number)
{
    const std::vector<std::string> n = {"TRINNOV (HDMI-1)", "LG HDR 4K (HDMI-0)"};
    bool found = false;
    CHECK(choose_display(n, "", 0, &found) == 0 && found);
    CHECK(choose_display(n, "LG HDR 4K (HDMI-0)", 0, &found) == 1 && found);
    CHECK(choose_display(n, "lg hdr", 0, &found) == 1 && found);
    CHECK(choose_display(n, "JVC", 0, &found) == 0 && !found);
    CHECK(choose_display(n, "", 2, &found) == -1);
    CHECK(choose_display({}, "LG", 0, &found) == -1);
    // The whole name wins over a part of another.
    CHECK(choose_display({"Screen 2", "Screen"}, "Screen", 0, &found) == 1);
}

TEST(display_planes_stay_with_their_display)
{
    PlaneClaims c;
    CHECK(c.claim(10, {0, 1, 2}) == 0); // the picture
    CHECK(c.claim(20, {0, 1, 2}) == 1); // a port for sound, also while the picture's is free
    CHECK(c.claim(10, {0, 1, 2}) == 0); // the picture again after a mode switch
    CHECK(c.claim(30, {0, 1}) == -1);
    c.release(20);
    CHECK(c.claim(30, {0, 1}) == 1);
    CHECK(c.claim(10, {2}) == 2); // its plane no longer fits
}

TEST(sound_device_follows_the_screen)
{
    const std::vector<SoundPort> p = {{"d0", "LG TV"}, {"d1", ""}, {"d2", "LG HDR 4K"}, {"d3", "LG HDR 4K"}};
    CHECK(sound_device(p, "LG TV", "d1") == "d0"); // its number changed
    CHECK(sound_device(p, "LG TV", "d0") == "d0");
    CHECK(sound_device(p, "", "d1") == "d1");
    CHECK(sound_device(p, "TRINNOV", "d1") == "d1");
    CHECK(sound_device(p, "LG HDR 4K", "d3") == "d3"); // two of them: the one picked
    CHECK(sound_device(p, "LG HDR 4K", "d1") == "d1");

    CHECK(socket_of("LG Electronics LG TV (HDMI-0)") == "HDMI-0");
    CHECK(socket_of("Screen").empty() && socket_of("").empty());
}

TEST(hdmi_device_names)
{
    CHECK(hdmi_device("NVidia", "HDMI 2") == "hdmi:CARD=NVidia,DEV=2");
    CHECK(hdmi_device("PCH", "ALC897 Analog").empty());
    CHECK(hdmi_device("PCH", "HDMI ").empty());
    CHECK(hdmi_device("", "HDMI 0").empty());

    std::string card;
    unsigned n = 9;
    CHECK(parse_hdmi_device("hdmi:CARD=NVidia,DEV=2", &card, &n) && card == "NVidia" && n == 2);
    CHECK(parse_hdmi_device("hdmi:CARD=PCH", &card, &n) && card == "PCH" && n == 0);
    CHECK(parse_hdmi_device("hdmi:CARD=NVidia,DEV=1,AES0=6", &card, &n) && n == 1);
    CHECK(!parse_hdmi_device("default", &card, &n));
    CHECK(!parse_hdmi_device("hdmi:", &card, &n));
}
