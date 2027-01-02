// SPDX-License-Identifier: GPL-3.0-or-later
// A disc image that holds an ordinary video file (an .iso with a film's .mkv
// in it) in place of a Blu-ray.
#pragma once
#include <memory>
#include <string>

struct AVIOContext;

namespace kestrel {

class DiscVideo {
public:
    virtual ~DiscVideo() = default; // after the FFmpeg context that reads from io()
    virtual AVIOContext *io() = 0;
    virtual const std::string &name() const = 0; // path inside the image
};

// The largest video file in the image; nullptr when there is none, or no UDF
// file system. Folders that are Blu-rays themselves are passed over.
std::unique_ptr<DiscVideo> open_disc_video(const std::string &image);

} // namespace kestrel
