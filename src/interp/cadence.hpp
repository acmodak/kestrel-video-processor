// SPDX-License-Identifier: GPL-3.0-or-later
// Which source frames, and at what point between them, each output refresh shows.
#pragma once

#include <limits>

#include <cstdint>
#include <optional>
#include <vector>

namespace kestrel {

struct CadenceStep {
    int64_t a = -1;     // index of the earlier source frame
    int64_t b = -1;     // index of the later source frame (== a when showing a as-is)
    float t = 0;        // 0 = a, 1 = b
    bool synthesize() const { return b != a && t > 0; }
};

enum class InterpMode { Repeat, Blend, Flow };

struct CadenceParams {
    InterpMode mode = InterpMode::Repeat;
    float strength = 1.0f; // < 1 pulls t toward the nearer real frame
    // Reduced strength without the 3:2 beat (even_position), for rates that are
    // not a whole multiple of the film's (uneven_ratio). No effect at 1 or 0.
    bool even = false;
};

// True when film frames can't all last equally many refreshes: 2x and up, but
// not a whole multiple (24 -> 60, 25 -> 60). 24 -> 48 or 120: false.
bool uneven_ratio(double source_fps, double output_hz);

// Where a refresh due at t (0..1 between two film frames) is shown at a reduced
// strength. Pulling t toward the nearer frame leaves a sawtooth between the
// motion shown and even motion; its corners hold multiples of 24 Hz that a
// 60 Hz output can't show, and 48 Hz comes back as a 12 Hz beat: 3:2 pulldown
// (steps of 20, 70, 20, 70, 20 % at half strength). A plain sine at the film's
// own rate has no such multiples: t - a sin(2 pi t), steps of 32, 60, 15, 60,
// 32 %. Film frames stay where they are. The sine is as high as it can be
// without moving backwards from 40 % strength down. (Idea and the 40 %: FilmFI,
// MIT licence; see docs/interpolation.md.)
float even_position(float t, float strength);

// Film shown as film on an uneven ratio: each film frame lasts equally long
// (2.5 refreshes at 24 -> 60, not 3 and 2) when the refresh during which the
// picture changes shows both. The later frame's share for a refresh due at t;
// `step` is one refresh in film frames. 0 or 1: a film frame as it is.
float film_share(float t, double step);

// Given a presentation time on the source timeline and the source frame times
// (ascending), choose what to show.
CadenceStep plan_step(double time, const std::vector<double> &frame_times,
                      const std::vector<int64_t> &frame_indices, const CadenceParams &p);

// Phase lock. On a display, each refresh's time comes from the playback clock,
// which has an arbitrary phase against the film's frames: at 23.976 -> 59.94
// the positions can come out as 0.15, 0.35, ... so no refresh ever shows a real
// frame. cadence_points(src, out) is how many evenly spaced positions a clean
// ratio uses per source frame (2x: 2; 2.5x: 5, i.e. 0, 0.2 ... 0.8), 0 when the
// ratio isn't clean (23.976 -> 60.000: the phase drifts through anyway).
int cadence_points(double src_fps, double out_hz);
// Seconds to add to `time` to land on the nearest of those positions, between
// the frames around it (ft: frame times, sorted). 0 when outside ft.
double phase_residual(double time, const std::vector<double> &ft, int points);
// The phase lock's offset after one more refresh: follows the residual
// smoothly (a tenth of the way each refresh, ~0.2 s at 60 Hz), across the
// wrap between two grid points, and stays within half a grid step.
double track_phase(double offset, double residual, double grid);


// The same step with another strength: `s` must have been planned at strength 1.
// Used when the strength depends on the frame pair (motion-adaptive smoothness).
CadenceStep with_strength(const CadenceStep &s, float strength, bool even = false);

// Motion-adaptive smoothness for one pair: 1 for motion at least as fast as
// crossing the picture in `adapt_seconds`, 0 at a quarter of that speed, smooth
// in between. `widths_per_s`: motion in picture widths per second.
float adapt_factor(float widths_per_s, float adapt_seconds);

// Spread the factors of neighbouring pairs so smoothing starts before a pan
// and ends after it. `f` holds 2 * radius + 1 factors, the current pair in the
// middle; a negative entry is unknown (not measured, or across a cut). Returns
// the largest factor, each reduced by its distance: 1 - d / (radius + 1).
float ramp_factor(const std::vector<float> &f, int radius);

// Whether pairs are shown as film (real frames) or smooth, decided for a shot
// as a whole rather than pair by pair. Where RIFE can't follow the motion (a
// car whipping past the camera) its made frames break up; fading strength per
// pair there gave uneven motion (frames held and skipped at random) on top of
// the broken frames. So a shot turns to film as soon as one pair's
// inconsistency (share of the picture failing the forward/backward check)
// comes within `on_margin` of `fail`, and stays film until the next cut, or
// until `release_pairs` pairs in a row (2 s at 24 fps) are back `off_margin`
// under it. A lone bad pair in a smooth shot, with the next pair clearly fine,
// is a cut the brightness check missed (motion across a cut never checks out),
// not motion that can't be followed: that pair is shown as real frames and the
// next shot stays smooth. A pair in a smooth shot whose two frames don't match
// (motion_match below `low_match`, the frames are of different things: a cut
// or flash both checks missed) is shown as real frames too, like a cut; it
// never starts film, however many come in a row, and in a film shot it
// changes nothing. Feed every pair once, in order.
struct ShotLatch {
    enum Verdict : unsigned char { Smooth, Film, Cut };
    static constexpr float on_margin = 0.05f, off_margin = 0.15f;
    static constexpr int release_pairs = 48;
    // From traced films: made frames of pairs below this were broken (0.16,
    // 0.21 across a missed cut), while fast motion that interpolates well
    // stayed above 0.4 (5th percentile of fast pairs 0.61).
    static constexpr float low_match = 0.3f;
    bool film = false;
    bool spike = false; // the last pair was bad while smooth: a cut or the start of film?
    int good = 0;       // pairs in a row clearly below the limit while film
    // `cut`: this pair starts a new shot. `fail` >= 1: off. Returns this pair's
    // verdict (a bad pair is Film until the next pair tells); `prev_cut` is set
    // when this pair shows the one before was a cut. `match`: the pair's
    // motion_match; NaN (unknown) never counts as low.
    Verdict feed(bool cut, float inconsistent, float fail, bool *prev_cut = nullptr,
                 float match = std::numeric_limits<float>::quiet_NaN());
    void reset() { film = spike = false, good = 0; }
};

// Motion-adaptive smoothness without the in-between (interp.adapt_whole):
// whole stretches are fully smooth or plain film. A part-way strength makes
// frames and still moves unevenly (steps of 0.2 and 0.7 of a source frame at
// half strength, 24 -> 60), and a shot whose speed is near the limit wanders
// through it. Decided at each cut from the shot's first pairs; within a shot,
// smooth once two pairs in a row reach `on`, film again after `release_pairs`
// pairs in a row (1 s at 24 fps) below half of it. Feed every pair once, in order.
struct SpeedLatch {
    static constexpr int start_pairs = 4, release_pairs = 24;
    bool smooth = false;
    bool known = false; // decided for this shot
    int slow = 0;       // pairs in a row below half of `on` while smooth
    // `cut`: this pair starts a new shot. `speeds`: this pair's, then those
    // measured after it in the same shot (up to start_pairs in all), in
    // picture widths per second; NaN: can't be measured, changes nothing.
    // Returns whether this pair is smooth.
    bool feed(bool cut, const std::vector<float> &speeds, float on);
    void reset() { smooth = known = false, slow = 0; }
};

// Spread distrust to neighbouring pairs, so smoothing eases out over a few
// pairs before a shot turns to film and back in after (Film: 0, Smooth: 1). `f` holds
// 2 * radius + 1 trust factors, the current pair in the middle; a negative
// entry is unknown and ignored. Returns the smallest 1 - (1 - f) * (1 - d / (radius + 1)).
float distrust_ramp(const std::vector<float> &f, int radius);

// Common frame rates, recognised from an approximate value (23.976 etc.).
double snap_frame_rate(double fps);

// True when interpolation has nothing worth making: the output runs at the
// source rate (1:1, exact or within half a percent), or a hair off a higher
// multiple (24.000 fps at 2 x 23.976 Hz). Bridging such drift would synthesise
// frame after frame for no visible gain, so the engine shows real frames and
// lets one repeat or skip now and then.
bool rate_slips(double source_fps, double output_hz);

// Choose the display refresh from the modes the display offers, as close as
// possible to `target_hz` (or to 60 when 0). Without a target (no
// interpolation): whole multiples of the source only. With one: also any
// standard rate (standard_rate) from 2x the source up, whole multiples and
// then half steps preferred when about as close.
bool standard_rate(double hz);
double choose_refresh(double source_fps, double target_hz, const std::vector<double> &available);

// Choose the output size. With `upscale`: the configured display size (the
// picture is enlarged here, e.g. a 1080p film on a 4K output). Without: the
// smallest size the display offers that holds the whole source and is no
// larger than the configured size, so the display gets the film at its own
// resolution (1920x800 -> 1920x1080). The configured size when the source is
// larger than every such mode, its size is not known (0), or no modes are listed.
struct OutputSize {
    int width = 0, height = 0;
    bool operator==(const OutputSize &o) const { return width == o.width && height == o.height; }
};
OutputSize choose_output_size(int source_w, int source_h, OutputSize configured, bool upscale,
                              const std::vector<OutputSize> &available);

// The ideal sequence of steps for a constant source rate and refresh, for tests
// and for the status page ("24 -> 120: 5 steps per frame").
std::vector<CadenceStep> ideal_cadence(double source_fps, double refresh_hz, int steps,
                                       const CadenceParams &p);

} // namespace kestrel
