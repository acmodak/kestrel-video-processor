// SPDX-License-Identifier: GPL-3.0-or-later
// Draws the on-screen menu into an RGBA image with libass.
#pragma once

#include "geometry/placement.hpp"
#include "osd/menu.hpp"
#include "subs/subtitles.hpp"

#include <memory>

namespace kestrel {

class OsdRenderer {
public:
    OsdRenderer();
    ~OsdRenderer();
    bool available() const;
    // The panel goes inside `area` (output pixels: the visible screen).
    // pixel_aspect > 1 for an anamorphic lens (drawn squeezed).
    SubImage render(const MenuView &v, const RectF &area, float pixel_aspect);
    // Lines that fit at full size; more are drawn closer together.
    static constexpr int kMaxRows = 15;
    // The ASS script for a view (exposed for tests).
    static std::string script(const MenuView &v, int play_w, int play_h);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace kestrel
