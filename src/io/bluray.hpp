// SPDX-License-Identifier: GPL-3.0-or-later
// Blu-ray folders and images: one playlist of the disc, read as one film.
#pragma once
#include "io/disc_path.hpp"

#include <cstdint>
#include <memory>
#include <string>

struct AVFormatContext;
struct AVPacket;
struct AVStream;

namespace kestrel {

// libbluray says which clips (.m2ts files) make up the film and which part of
// each; FFmpeg takes each clip apart. Packets come out with the stream numbers
// of streams() and with times that run on across the clips from 0.
class BlurayFilm {
public:
    virtual ~BlurayFilm() = default;
    // The film's streams (from its longest clip), languages filled in. Only to
    // look at: packets come from read().
    virtual AVFormatContext *streams() = 0;
    // The disc's own list has this stream (clips can carry others).
    virtual bool listed(const AVStream *st) const = 0;
    virtual int default_audio() const = 0; // the disc's first sound track, -1: none
    virtual double duration() const = 0;
    // 0, or an FFmpeg error (AVERROR_EOF after the last clip).
    virtual int read(AVPacket *pkt) = 0;
    // The next packets start far enough before `seconds` to decode from there.
    virtual bool seek(double seconds) = 0;
};

// nullptr with a reason; `not_bluray` when the path holds no Blu-ray at all.
std::unique_ptr<BlurayFilm> open_bluray(const DiscPath &disc, std::string *why, bool *not_bluray);

} // namespace kestrel
