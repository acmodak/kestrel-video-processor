// SPDX-License-Identifier: GPL-3.0-or-later
// Subtitle events and their rendering into output pixels.
//
// Text subtitles (SRT, ASS, WebVTT... as ASS events from FFmpeg) are drawn by
// libass at output resolution; image subtitles (PGS, DVD, DVB) are scaled from
// the video's coordinates. Both are kept inside the visible area (the picture
// or the screen), so subtitles of a scope film never fall off a cropped screen.
// The result is one RGBA image (straight alpha, sRGB-like code values) and its
// place on the output, composited by the warp pass after tone mapping.
#pragma once

#include "geometry/placement.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace kestrel {

struct SubImage {
    int x = 0, y = 0, w = 0, h = 0;  // output pixels
    std::vector<uint8_t> rgba;       // w * h * 4, straight alpha
    bool empty() const { return w <= 0 || h <= 0; }
};

struct SubLayout {
    int out_w = 0, out_h = 0;
    RectF area;            // where subtitles may go (output pixels)
    RectF src, dst;        // the picture: source crop -> output rectangle
    int video_w = 0, video_h = 0;
    float scale = 1.0f;    // size relative to the author's
    float margin = 0.04f;  // gap above the bottom of the area, fraction of its height
    float pixel_aspect = 1.0f; // anamorphic lens: output pixels are this much wider
    bool operator==(const SubLayout &o) const;
};

// One decoded image subtitle (PGS / DVD / DVB), in the subtitle's canvas pixels.
struct SubBitmapRect {
    int x = 0, y = 0, w = 0, h = 0;
    std::vector<uint8_t> rgba;
};
struct SubBitmapEvent {
    double start = 0, end = -1;    // seconds; end < 0: until the next event
    std::vector<SubBitmapRect> rects;
};

// Place image-subtitle rectangles (canvas_w x canvas_h canvas) on the output:
// map through the picture's crop, scale, then move the group as a whole so it
// sits inside the area, above the margin. Pure function (unit tested).
std::vector<SubImage> place_bitmaps(const std::vector<SubBitmapRect> &rects, int canvas_w, int canvas_h,
                                    const SubLayout &L);

// Bilinear resample of a straight-alpha RGBA image to nw x nh.
void resample_rgba(const SubBitmapRect &r, int nw, int nh, std::vector<uint8_t> &out);

// Alpha-composite images into one covering their bounding box.
SubImage compose(const std::vector<SubImage> &parts);

class SubtitleRenderer {
public:
    SubtitleRenderer();
    ~SubtitleRenderer();
    SubtitleRenderer(const SubtitleRenderer &) = delete;
    SubtitleRenderer &operator=(const SubtitleRenderer &) = delete;

    bool text_available() const; // built with libass
    // Text: the ASS header from the decoder (codec private / subtitle_header).
    bool begin_text(const std::string &header, int video_w, int video_h);
    void add_font(const std::string &name, const uint8_t *data, size_t size);
    void add_text(double start, double duration, const std::string &ass_event);
    // Images: the canvas the rectangles refer to.
    void begin_bitmap(int canvas_w, int canvas_h);
    void add_bitmap(SubBitmapEvent ev);
    // Drop events after a seek (sidecar files keep theirs: they are loaded once).
    void flush();
    void set_persistent(bool p) { persistent_ = p; }

    // Render at time t (seconds). Returns true when the image changed since the
    // last call (so the caller re-uploads only then).
    bool render(double t, const SubLayout &L, SubImage *out);

private:
    struct Ass;
    std::unique_ptr<Ass> ass_;
    std::mutex m_;
    bool text_ = false, persistent_ = false;
    int canvas_w_ = 0, canvas_h_ = 0;
    std::vector<SubBitmapEvent> bitmaps_;
    // change detection
    SubLayout last_layout_;
    int last_bitmap_ = -2;
    bool first_ = true;
    uint64_t gen_ = 0, last_gen_ = ~0ull;
};

} // namespace kestrel
