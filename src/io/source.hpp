// SPDX-License-Identifier: GPL-3.0-or-later
// Video inputs: file player, capture card, test pattern.
#pragma once

#include "core/settings.hpp"
#include "io/capture_meter.hpp"
#include "subs/subtitles.hpp"
#include "subs/tracks.hpp"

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
    // Capture: size and rate are only a starting guess, the signal has not been
    // seen yet. The display mode and game mode wait for the real ones.
    bool provisional = false;
    std::string description;
};

struct TrackList {
    std::vector<TrackInfo> audio, subtitles;
    int audio_current = -1, subtitle_current = -1;
};

// One decoded / captured frame, waiting to be put on the GPU.
class SourceFrame {
public:
    virtual ~SourceFrame() = default;
    double pts = 0;          // seconds on the source timeline
    int64_t index = 0;
    bool hdr = false;
    // Compressed size of the frame's packet, bytes: only while diagnostics are on
    // (VideoSource::set_diagnostics), else -1.
    int64_t packet_bytes = -1;
    // Capture cards and Kodi: when the frame was handed over, and when it was
    // unpacked and queued (steady_seconds()). < 0: not known (films).
    double arrived = -1, ready = -1;
    // Make the frame available to libplacebo. `unmap` is called once it has been
    // converted into the working format.
    virtual bool map(pl_gpu gpu, pl_frame *out) = 0;
    virtual void unmap(pl_gpu gpu, pl_frame *f) {}
};

// Threading: the engine calls every method from its main (present) thread,
// except where noted. Sources run their own threads (decoders, the capture
// card's callback) and hand frames over through read().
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
    // Files: audio and subtitle tracks.
    virtual TrackList tracks() const { return {}; }
    // Show subtitle track `id` (-1: none). Returns true when the caller should
    // seek to the current position so the track's earlier events are read again.
    virtual bool select_subtitle(int) { return false; }
    // Subtitles at source time t. Returns true when *out changed since last call.
    virtual bool subtitles(double, const SubLayout &, SubImage *) { return false; }
    // Inputs with their own user interface (Kodi): pass a key on (Linux input
    // key code, pressed or released). False when the source takes no keys.
    virtual bool send_key(int, bool) { return false; }
    // Diagnostics (the engine's trace): record each frame's packet size while
    // on, and how many decoded frames are waiting. -1: the source can't tell.
    virtual void set_diagnostics(bool) {}
    virtual int queued_frames() { return -1; }
    // Capture cards: how the card and its signal are doing. False: not known.
    virtual bool capture_stats(CaptureStats *) const { return false; }
};

std::unique_ptr<VideoSource> make_testpattern_source(int w, int h, double fps, int frames);
// The test pattern as a live capture with no frames from gap_start to gap_end
// seconds after opening (source "testcapture", for tests; input.path = "START-END" and "@FPS", both optional).
std::unique_ptr<VideoSource> make_testcapture_source(double gap_start, double gap_end, double fps);
// Built-in set-up patterns (io/setup_patterns.hpp), drawn at w x h.
std::unique_ptr<VideoSource> make_setup_pattern_source(int w, int h, const std::string &name, bool hdr, float level);
#ifdef KESTREL_WITH_FFMPEG
// `audio` (nullptr: no sound) selects the device and bitstream passthrough.
// `subs` chooses the subtitle track to start with.
// Send FFmpeg's own messages through Kestrel's log (module "libav"): fatal
// ones as warnings, its errors as info (many are routine: rejected hardware
// decoders, concealed damage; Kestrel warns about consequences itself), the
// rest as debug.
void install_ffmpeg_log();

std::unique_ptr<VideoSource> make_ffmpeg_source(const std::string &path, bool loop,
                                                const AudioSettings *audio,
                                                const std::string &hwdec = "auto",
                                                const SubtitleSettings *subs = nullptr);
#endif
// One capture input the box has, for the web UI's list. Listing is quick but
// opens devices: call it from the control thread, never the present lane.
struct CapturePort {
    std::string id;      // "decklink:N" or "v4l2:/dev/videoN" (key of input.port_names)
    std::string kind;    // decklink | v4l2
    std::string device;  // DeckLink index ("0") or the device path
    std::string hw_name; // as the driver names it
    int signal = -1;     // 1 locked, 0 no signal, -1 unknown (busy or not reported)
    std::string format;  // e.g. "3840x2160 23.976" when known
};

#ifdef KESTREL_WITH_DECKLINK
std::unique_ptr<VideoSource> make_decklink_source(int device_index);
std::vector<CapturePort> list_decklink_ports();
// Name, temperature and slot of the card behind input `device_index`, without
// capturing. False: no driver or no such input. Asks the driver: not for the
// present or control thread.
bool read_decklink_card(int device_index, CaptureStats *out);
#endif
#ifdef KESTREL_WITH_V4L2
// Any Video4Linux2 capture device (`device` = /dev/videoN), e.g. the HDMI input
// of RK3588 boards. `signal` = input.capture_signal (auto | sdr | hdr10 | hlg).
std::unique_ptr<VideoSource> make_v4l2_source(const std::string &device, const std::string &signal);
// Video capture devices under /dev (decoders and other memory-to-memory devices left out).
std::vector<CapturePort> list_v4l2_ports();
#endif

#ifdef KESTREL_WITH_WAYLAND
// Kodi's menus from a headless wlroots compositor (sway), copied with
// wlr-screencopy. `display` = the compositor's Wayland socket (absolute path or
// a name in $XDG_RUNTIME_DIR), or its runtime directory (the lowest wayland-N
// socket in it is used).
std::unique_ptr<VideoSource> make_kodi_source(const std::string &display);
#endif

// Live inputs: frames arrive in real time (capture devices, and Kodi's menus),
// so the clock follows their arrival and game mode can apply.
inline bool is_capture_source(const std::string &source)
{
    return source == "decklink" || source == "v4l2" || source == "kodi" || source == "testcapture";
}

} // namespace kestrel
