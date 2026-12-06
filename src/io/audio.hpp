// SPDX-License-Identifier: GPL-3.0-or-later
// Audio output for the file player. The audio clock drives the picture.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace kestrel {

class AudioSink {
public:
    virtual ~AudioSink() = default;
    // Interleaved signed 32-bit PCM.
    virtual bool open(int rate, int channels) = 0;
    // Blocks while the device buffer is full. `pts` is the time of the first frame.
    virtual bool write(const int32_t *pcm, int frames, double pts) = 0;
    // Source time of the sample currently being heard (< 0 before playback starts).
    virtual double clock() const = 0;
    virtual void drop() = 0; // discard buffered audio (seek / stop)
    virtual void pause(bool on) = 0;
};

#ifdef KESTREL_WITH_ALSA
std::unique_ptr<AudioSink> make_alsa_sink(const std::string &device);
#endif

} // namespace kestrel
