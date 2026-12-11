// SPDX-License-Identifier: GPL-3.0-or-later
// GPU-free parts of the Kodi input (io/kodi_source.cpp), unit tested:
// the pixel layout of Wayland shared-memory buffers, and which socket to use.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace kestrel {

// wl_shm format codes: 0 and 1 are Wayland's own, the rest are DRM fourccs.
constexpr uint32_t kShmArgb8888 = 0;
constexpr uint32_t kShmXrgb8888 = 1;
constexpr uint32_t shm_fourcc(char a, char b, char c, char d)
{
    return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 | uint32_t(uint8_t(d)) << 24;
}
constexpr uint32_t kShmXbgr8888 = shm_fourcc('X', 'B', '2', '4');
constexpr uint32_t kShmAbgr8888 = shm_fourcc('A', 'B', '2', '4');

// One 4-byte pixel: which colour (0 = R, 1 = G, 2 = B) each of the first three
// bytes in memory holds. The fourth byte is alpha or padding and is ignored
// (Kodi's picture is opaque).
struct ShmLayout {
    bool ok = false;
    int map[3] = {0, 1, 2};
};

constexpr ShmLayout shm_layout(uint32_t format)
{
    // Formats are named from the most significant bit of a little-endian
    // 32-bit word, so XRGB8888 is B, G, R, X in memory.
    switch (format) {
    case kShmArgb8888:
    case kShmXrgb8888:
        return {true, {2, 1, 0}};
    case kShmXbgr8888:
    case kShmAbgr8888:
        return {true, {0, 1, 2}};
    default:
        return {};
    }
}

// input.kodi_display may name the compositor's runtime directory rather than
// its socket, since the compositor picks the socket's number itself. Among the
// entries of that directory, the lowest-numbered "wayland-N" (not its .lock);
// "" when there is none.
inline std::string pick_wayland_socket(const std::vector<std::string> &names)
{
    std::string best;
    long best_n = -1;
    for (const auto &n : names) {
        if (n.rfind("wayland-", 0) != 0 || n.size() == 8)
            continue;
        long v = 0;
        bool digits = true;
        for (size_t i = 8; i < n.size(); i++) {
            if (n[i] < '0' || n[i] > '9' || i > 14) {
                digits = false;
                break;
            }
            v = v * 10 + (n[i] - '0');
        }
        if (digits && (best_n < 0 || v < best_n)) {
            best_n = v;
            best = n;
        }
    }
    return best;
}

} // namespace kestrel
