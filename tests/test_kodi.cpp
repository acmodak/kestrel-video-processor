// SPDX-License-Identifier: GPL-3.0-or-later
// Kodi input: settings, shared-memory pixel layouts, socket choice.
#include "core/settings.hpp"
#include "io/kodi_input.hpp"
#include "io/source.hpp"
#include "test.hpp"

using namespace kestrel;

TEST(kodi_settings)
{
    Settings d;
    CHECK(d.input.home == "idle");
    CHECK(d.input.kodi_display == "/run/kestrel-kodi");
    Settings s = merge_settings(Settings{}, {{"input", {{"source", "kodi"}, {"home", "kodi"},
                                                       {"kodi_display", "/run/user/1000/wayland-1"}}}});
    CHECK(s.input.source == "kodi");
    CHECK(s.input.home == "kodi");
    CHECK(s.input.kodi_display == "/run/user/1000/wayland-1");
    Settings b = merge_settings(s, {{"input", {{"home", "file"}}}});
    CHECK(b.input.home == "idle"); // only idle or kodi
    auto sc = settings_schema();
    CHECK(sc["input.home"]["type"] == "choice");
    CHECK(sc["input.kodi_display"]["type"] == "string");
    // Kodi is a live input: arrival-timed clock, game mode can apply.
    CHECK(is_capture_source("kodi"));
}

TEST(kodi_shm_layouts)
{
    // XRGB8888 / ARGB8888 are B, G, R, X in memory.
    ShmLayout x = shm_layout(kShmXrgb8888);
    CHECK(x.ok);
    CHECK(x.map[0] == 2 && x.map[1] == 1 && x.map[2] == 0);
    CHECK(shm_layout(kShmArgb8888).ok);
    // XBGR8888 / ABGR8888 are R, G, B, X.
    ShmLayout b = shm_layout(kShmXbgr8888);
    CHECK(b.ok);
    CHECK(b.map[0] == 0 && b.map[1] == 1 && b.map[2] == 2);
    CHECK(shm_layout(kShmAbgr8888).ok);
    CHECK(kShmXbgr8888 == 0x34324258u); // DRM fourcc 'XB24'
    // 10-bit and other formats are not read.
    CHECK(!shm_layout(shm_fourcc('X', 'R', '3', '0')).ok);
    CHECK(!shm_layout(shm_fourcc('R', 'G', '1', '6')).ok);
}

TEST(kodi_picks_lowest_wayland_socket)
{
    CHECK(pick_wayland_socket({".", "..", "sway-ipc.0.1.sock", "wayland-1.lock", "wayland-1"}) == "wayland-1");
    CHECK(pick_wayland_socket({"wayland-10", "wayland-2", "wayland-2.lock"}) == "wayland-2");
    CHECK(pick_wayland_socket({"wayland-", "wayland-x", "pipewire-0"}).empty());
    CHECK(pick_wayland_socket({}).empty());
}
