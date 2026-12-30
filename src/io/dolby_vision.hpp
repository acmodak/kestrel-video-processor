// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

struct AVDOVIMetadata;

namespace kestrel {

// True when a frame's Dolby Vision data only makes sense together with the
// picture in a second video layer (profile 7 with a full enhancement layer).
// False for single-layer films and for a second layer that adds nothing.
bool dovi_needs_second_layer(const AVDOVIMetadata *m);

} // namespace kestrel
