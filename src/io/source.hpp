// SPDX-License-Identifier: GPL-3.0-or-later
// Video inputs: file player, capture card, test pattern.
#pragma once

#include "core/settings.hpp"

#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>

#include <memory>
#include <string>

namespace kestrel {

struct SourceInfo {
    int width = 0, height = 0;
    double fps = 0;          // nominal frame rate
    bool hdr = false;
    bool live = false;       // capture: frames arrive in real time, cannot be paused
    bool has_audio = false;
    std::string description;
};

// One decoded / captured frame, waiting to be put on the GPU.
class SourceFrame {
public:
    virtual ~SourceFrame() = default;
    double pts = 0;          // seconds on the source timeline
    int64_t index = 0;
    bool hdr = false;
    // Make the frame available to libplacebo. `unmap` is called once it has been
    // converted into the working format.
    virtual bool map(pl_gpu gpu, pl_frame *out) = 0;
    virtual void unmap(pl_gpu gpu, pl_frame *f) {}
};

class VideoSource {
public:
    virtual ~VideoSource() = default;
    virtual bool open() = 0;
    virtual SourceInfo info() const = 0;
    // Next frame, waiting up to timeout_ms. nullptr with *eof = true at the end.
    virtual std::unique_ptr<SourceFrame> read(int timeout_ms, bool *eof) = 0;
    // Playback clock in source seconds (audio-driven), or < 0 when there is none.
    virtual double clock() const { return -1; }
    virtual void set_paused(bool) {}
    // Files: length and seeking (seconds on the source timeline).
    virtual double duration() const { return 0; }
    virtual bool can_seek() const { return false; }
    virtual bool seek(double) { return false; }
    // Free GPU objects owned by the source (called before the GPU goes away).
    virtual void release_gpu(pl_gpu) {}
};

std::unique_ptr<VideoSource> make_testpattern_source(int w, int h, double fps, int frames);
#ifdef KESTREL_WITH_FFMPEG
// `audio` (nullptr: no sound) selects the device and bitstream passthrough.
std::unique_ptr<VideoSource> make_ffmpeg_source(const std::string &path, bool loop,
                                                const AudioSettings *audio,
                                                const std::string &hwdec = "auto");
#endif
#ifdef KESTREL_WITH_DECKLINK
std::unique_ptr<VideoSource> make_decklink_source(int device_index);
#endif

} // namespace kestrel
