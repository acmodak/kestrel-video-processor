// SPDX-License-Identifier: GPL-3.0-or-later
// V4L2 capture: format choice, plane layout, colour signalling, 4:2:2 unpacking.
#include "core/settings.hpp"
#include "io/v4l2_format.hpp"
#include "test.hpp"

#include <linux/videodev2.h>

#include <cstring>

using namespace kestrel;

TEST(v4l2_prefers_depth_then_chroma)
{
    // What the RK3588 HDMI receiver offers: 8-bit only, best chroma wins.
    auto *f = pick_capture_format({V4L2_PIX_FMT_NV12, V4L2_PIX_FMT_NV16, V4L2_PIX_FMT_BGR24, V4L2_PIX_FMT_NV24});
    CHECK(f && f->fourcc == V4L2_PIX_FMT_NV24); // full chroma; YCbCr before RGB at equal depth
    f = pick_capture_format({V4L2_PIX_FMT_NV12, V4L2_PIX_FMT_BGR24});
    CHECK(f && f->fourcc == V4L2_PIX_FMT_BGR24);
    f = pick_capture_format({V4L2_PIX_FMT_NV12, V4L2_PIX_FMT_NV16});
    CHECK(f && f->fourcc == V4L2_PIX_FMT_NV16);
    // 10-bit beats 4:4:4 at 8 bits.
    f = pick_capture_format({V4L2_PIX_FMT_NV24, V4L2_PIX_FMT_P010});
    CHECK(f && f->fourcc == V4L2_PIX_FMT_P010);
    // Direct upload beats CPU unpacking at the same depth and chroma.
    f = pick_capture_format({V4L2_PIX_FMT_YUYV, V4L2_PIX_FMT_NV16});
    CHECK(f && f->fourcc == V4L2_PIX_FMT_NV16);
    // Compressed only (USB sticks' MJPEG): nothing usable.
    CHECK(pick_capture_format({V4L2_PIX_FMT_MJPEG}) == nullptr);
    CHECK(pick_capture_format({}) == nullptr);
}

TEST(v4l2_format_table_consistent)
{
    for (auto &f : capture_formats()) {
        CHECK(f.num_planes >= 1 && f.num_planes <= 3);
        CHECK(find_capture_format(f.fourcc) == &f);
        CHECK(fourcc_name(f.fourcc) == f.name);
        for (int i = 0; i < f.num_planes; i++) {
            const auto &p = f.planes[i];
            int bits = 0;
            for (int c = 0; c < p.comps; c++)
                bits += p.size[c] + p.pad[c];
            CHECK(bits <= p.pixel_bytes * 8);
            for (int c = 0; c < p.comps; c++)
                CHECK(p.map[c] >= 0 && p.map[c] <= 2);
        }
        if (f.rgb) {
            // R, G and B once each.
            const auto &p = f.planes[0];
            CHECK(p.comps == 3);
            CHECK(p.map[0] + p.map[1] + p.map[2] == 3 && p.map[0] != p.map[1] && p.map[1] != p.map[2]);
        }
        if (!f.rgb && f.num_planes > 1) {
            CHECK(f.planes[1].x_shift == f.chroma_x_shift);
            CHECK(f.planes[1].y_shift == f.chroma_y_shift);
        }
    }
    CHECK(fourcc_name(V4L2_PIX_FMT_MJPEG) == "MJPG");
    // BGR24: bytes B, G, R.
    auto *bgr = find_capture_format(V4L2_PIX_FMT_BGR24);
    CHECK(bgr->planes[0].map[0] == 2 && bgr->planes[0].map[1] == 1 && bgr->planes[0].map[2] == 0);
    // XRGB32: one ignored byte, then R, G, B.
    auto *xrgb = find_capture_format(V4L2_PIX_FMT_XRGB32);
    CHECK(xrgb->planes[0].pad[0] == 8 && xrgb->planes[0].map[0] == 0 && xrgb->planes[0].pad[1] == 0);
}

TEST(v4l2_plane_layout_in_one_buffer)
{
    // NV12 3840 wide with 64 bytes of row padding: chroma rows are as long as
    // luma rows and half as many.
    auto *nv12 = find_capture_format(V4L2_PIX_FMT_NV12);
    CHECK(capture_plane_stride(*nv12, 1, 3904) == 3904);
    CHECK(capture_plane_rows(*nv12, 1, 2160) == 1080);
    auto *nv24 = find_capture_format(V4L2_PIX_FMT_NV24);
    CHECK(capture_plane_stride(*nv24, 1, 3840) == 7680);
    CHECK(capture_plane_rows(*nv24, 1, 2160) == 2160);
    auto *yu12 = find_capture_format(V4L2_PIX_FMT_YUV420);
    CHECK(capture_plane_stride(*yu12, 1, 1920) == 960);
    CHECK(capture_plane_stride(*yu12, 2, 1920) == 960);
    CHECK(capture_plane_rows(*yu12, 2, 1081) == 541);
    auto *p010 = find_capture_format(V4L2_PIX_FMT_P010);
    CHECK(capture_plane_stride(*p010, 1, 7680) == 7680);
    CHECK(p010->depth == 10 && p010->planes[0].size[0] == 10 && p010->planes[0].pad[0] == 6);
}

TEST(v4l2_colour_from_driver)
{
    // HDR10 as an HDMI receiver reports it.
    auto c = capture_color(V4L2_COLORSPACE_BT2020, V4L2_XFER_FUNC_SMPTE2084, V4L2_YCBCR_ENC_BT2020,
                           V4L2_QUANTIZATION_LIM_RANGE, false, 2160);
    CHECK(c.prim == CaptureColor::Prim::BT2020 && c.matrix == CaptureColor::Matrix::BT2020);
    CHECK(c.trc == CaptureColor::Trc::PQ && !c.full_range && c.from_driver);
    // Driver says "default" for everything: HD video is BT.709 limited...
    c = capture_color(0, 0, 0, 0, false, 1080);
    CHECK(c.prim == CaptureColor::Prim::BT709 && c.matrix == CaptureColor::Matrix::BT709);
    CHECK(c.trc == CaptureColor::Trc::SDR && !c.full_range);
    // ... SD is BT.601, and RGB defaults to full range.
    c = capture_color(0, 0, 0, 0, false, 576);
    CHECK(c.prim == CaptureColor::Prim::BT601 && c.matrix == CaptureColor::Matrix::BT601);
    c = capture_color(0, 0, 0, 0, true, 2160);
    CHECK(c.full_range);
    // HDMI RGB at a video timing can be limited range: the driver's word counts.
    c = capture_color(V4L2_COLORSPACE_REC709, 0, 0, V4L2_QUANTIZATION_LIM_RANGE, true, 2160);
    CHECK(!c.full_range);
}

TEST(v4l2_colour_override_setting)
{
    // A receiver that reports plain BT.709 while the player sends HDR10.
    auto c = capture_color(V4L2_COLORSPACE_REC709, 0, 0, 0, false, 2160, "hdr10");
    CHECK(c.trc == CaptureColor::Trc::PQ && c.prim == CaptureColor::Prim::BT2020);
    CHECK(c.matrix == CaptureColor::Matrix::BT2020 && !c.from_driver && !c.full_range);
    c = capture_color(V4L2_COLORSPACE_BT2020, 0, 0, 0, false, 2160, "hlg");
    CHECK(c.trc == CaptureColor::Trc::HLG);
    c = capture_color(V4L2_COLORSPACE_BT2020, V4L2_XFER_FUNC_SMPTE2084, 0, 0, false, 2160, "sdr");
    CHECK(c.trc == CaptureColor::Trc::SDR && c.prim == CaptureColor::Prim::BT2020);
    c = capture_color(V4L2_COLORSPACE_BT2020, V4L2_XFER_FUNC_SMPTE2084, 0, 0, false, 2160, "auto");
    CHECK(c.trc == CaptureColor::Trc::PQ && c.from_driver);
}

TEST(v4l2_unpack_yuyv_and_uyvy)
{
    // Two macropixels (4 pixels) per row, 2 rows, 4 bytes of padding per row.
    const uint8_t yuyv[] = {10, 20, 11, 30, 12, 21, 13, 31, 0, 0, 0, 0,
                            40, 50, 41, 60, 42, 51, 43, 61, 0, 0, 0, 0};
    std::vector<uint16_t> p[3];
    repack_packed422(*find_capture_format(V4L2_PIX_FMT_YUYV), yuyv, 4, 2, 12, p);
    CHECK(p[0].size() == 8 && p[1].size() == 4 && p[2].size() == 4);
    CHECK(p[0][0] == 10 << 8 && p[0][1] == 11 << 8 && p[0][3] == 13 << 8 && p[0][4] == 40 << 8);
    CHECK(p[1][0] == 20 << 8 && p[1][1] == 21 << 8 && p[1][2] == 50 << 8);
    CHECK(p[2][0] == 30 << 8 && p[2][3] == 61 << 8);

    const uint8_t uyvy[] = {20, 10, 30, 11};
    repack_packed422(*find_capture_format(V4L2_PIX_FMT_UYVY), uyvy, 2, 1, 4, p);
    CHECK(p[0][0] == 10 << 8 && p[0][1] == 11 << 8 && p[1][0] == 20 << 8 && p[2][0] == 30 << 8);
}

TEST(v4l2_unpack_y210_keeps_ten_bits)
{
    // Y210: little-endian 16-bit words, 10 bits at the top, low 6 bits ignored.
    uint16_t words[4] = {uint16_t(1023 << 6 | 0x3F), uint16_t(512 << 6), uint16_t(64 << 6 | 1), uint16_t(940 << 6)};
    uint8_t raw[8];
    std::memcpy(raw, words, 8);
    std::vector<uint16_t> p[3];
    auto *f = find_capture_format(V4L2_PIX_FMT_Y210);
    repack_packed422(*f, raw, 2, 1, 8, p);
    CHECK(p[0][0] == uint16_t(1023 << 6) && p[1][0] == uint16_t(512 << 6));
    CHECK(p[0][1] == uint16_t(64 << 6) && p[2][0] == uint16_t(940 << 6));
    CHECK(f->planes[0].size[0] == 10 && f->planes[0].pad[0] == 6);
}

TEST(v4l2_settings)
{
    Settings s;
    CHECK(s.input.v4l2_device == "/dev/video0" && s.input.capture_signal == "auto");
    nlohmann::json j = settings_schema();
    bool has_v4l2 = false;
    for (auto &o : j["input.source"]["options"])
        has_v4l2 |= o == "v4l2";
    CHECK(has_v4l2);
    CHECK(j["input.v4l2_device"]["type"] == "string");
    CHECK(j["input.capture_signal"]["options"].size() == 4);
    s.input.capture_signal = "bogus";
    s.sanitize();
    CHECK(s.input.capture_signal == "auto");
}

TEST(v4l2_unpack_packed10)
{
    // 4 samples in 5 bytes, least significant bits first: 1, 2, 1023, 512.
    const uint64_t v = 1ull | 2ull << 10 | 1023ull << 20 | 512ull << 30;
    uint8_t raw[10];
    for (int i = 0; i < 5; i++)
        raw[i] = uint8_t(v >> (8 * i));
    // A second group of 3 samples (64, 940, 0), as at the end of a row.
    const uint64_t w = 64ull | 940ull << 10;
    for (int i = 0; i < 5; i++)
        raw[5 + i] = uint8_t(w >> (8 * i));
    uint16_t out[7] = {};
    unpack_packed10(raw, 7, out);
    CHECK(out[0] == 1 << 6 && out[1] == 2 << 6 && out[2] == 1023 << 6 && out[3] == 512 << 6);
    CHECK(out[4] == 64 << 6 && out[5] == 940 << 6 && out[6] == 0);
}

TEST(v4l2_nv15_capture)
{
    // NV15 is a usable 10-bit capture format, preferred over 8-bit NV24.
    auto *nv15 = find_capture_format(kFourccNV15);
    CHECK(nv15 && nv15->layout == CaptureLayout::Packed10 && nv15->depth == 10);
    CHECK(pick_capture_format({V4L2_PIX_FMT_NV24, kFourccNV15}) == nv15);
    CHECK(fourcc_name(kFourccNV20) == "NV20");
    // 8x2 picture: luma rows of 10 bytes, padded to 12; chroma (4 CbCr pairs
    // = 8 samples) one row, also 12 bytes.
    CHECK(packed10_source_stride(*nv15, 1, 12) == 12);
    CHECK(packed10_source_stride(*find_capture_format(kFourccNV30), 1, 12) == 24);
    std::vector<uint8_t> buf(12 * 2 + 12, 0);
    auto put4 = [](uint8_t *d, int a, int b, int c, int e) {
        const uint64_t v = uint64_t(a) | uint64_t(b) << 10 | uint64_t(c) << 20 | uint64_t(e) << 30;
        for (int i = 0; i < 5; i++)
            d[i] = uint8_t(v >> (8 * i));
    };
    put4(&buf[0], 100, 101, 102, 103);
    put4(&buf[5], 104, 105, 106, 107);
    put4(&buf[12], 200, 201, 202, 203);
    put4(&buf[17], 204, 205, 206, 207);
    put4(&buf[24], 512, 300, 513, 301); // Cb Cr Cb Cr
    put4(&buf[29], 514, 302, 515, 303);
    std::vector<uint16_t> p[3];
    repack_packed10(*nv15, buf.data(), 8, 2, 12, p);
    CHECK(p[0].size() == 16 && p[1].size() == 8);
    CHECK(p[0][0] == 100 << 6 && p[0][7] == 107 << 6 && p[0][8] == 200 << 6 && p[0][15] == 207 << 6);
    CHECK(p[1][0] == 512 << 6 && p[1][1] == 300 << 6 && p[1][7] == 303 << 6);
}
