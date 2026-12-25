// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/capture_image.hpp"

#include <string>

namespace kestrel {

// Writes a new PNG file (never over an existing one). HDR10 pictures are
// marked as BT.2020 / PQ (cICP chunk). False with *err set when it fails.
bool write_png(const std::string &path, const CaptureImage &img, std::string *err);

} // namespace kestrel
