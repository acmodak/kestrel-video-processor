// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/v4l2_format.hpp"

#include <linux/videodev2.h>

#include <algorithm>
#include <cstring>

namespace kestrel {

namespace {

CapturePlane plane1(int bits, int pad, int bytes, int map, int xs = 0, int ys = 0)
{
    CapturePlane p;
    p.x_shift = xs;
    p.y_shift = ys;
    p.pixel_bytes = bytes;
    p.comps = 1;
    p.size[0] = bits;
    p.pad[0] = pad;
    p.map[0] = map;
    return p;
}

// Interleaved chroma (the second plane of NV12 and friends).
CapturePlane chroma2(int bits, int pad, int bytes, bool cr_first, int xs, int ys)
{
    CapturePlane p;
    p.x_shift = xs;
    p.y_shift = ys;
    p.pixel_bytes = bytes;
    p.comps = 2;
    p.size[0] = p.size[1] = bits;
    p.pad[0] = p.pad[1] = pad;
    p.map[0] = cr_first ? 2 : 1;
    p.map[1] = cr_first ? 1 : 2;
    return p;
}

// Semi-planar Y + CbCr.
CaptureFormat semi(uint32_t cc, const char *name, int depth, int bytes, bool cr_first, int xs, int ys, bool separate)
{
    CaptureFormat f;
    f.fourcc = cc;
    f.name = name;
    f.depth = depth;
    f.chroma_x_shift = xs;
    f.chroma_y_shift = ys;
    f.separate_planes = separate;
    f.num_planes = 2;
    const int pad = bytes * 8 - depth;
    f.planes[0] = plane1(depth, pad, bytes, 0);
    f.planes[1] = chroma2(depth, pad, bytes * 2, cr_first, xs, ys);
    return f;
}

// Fully planar Y, Cb, Cr (8-bit).
CaptureFormat planar(uint32_t cc, const char *name, bool cr_first, int xs, int ys, bool separate)
{
    CaptureFormat f;
    f.fourcc = cc;
    f.name = name;
    f.chroma_x_shift = xs;
    f.chroma_y_shift = ys;
    f.separate_planes = separate;
    f.num_planes = 3;
    f.planes[0] = plane1(8, 0, 1, 0);
    f.planes[1] = plane1(8, 0, 1, cr_first ? 2 : 1, xs, ys);
    f.planes[2] = plane1(8, 0, 1, cr_first ? 1 : 2, xs, ys);
    return f;
}

// Packed RGB, 8 bits per component. `order` gives the channel of each byte
// in memory (0 R, 1 G, 2 B, -1 unused).
CaptureFormat rgb8(uint32_t cc, const char *name, std::initializer_list<int> order)
{
    CaptureFormat f;
    f.fourcc = cc;
    f.name = name;
    f.rgb = true;
    f.num_planes = 1;
    CapturePlane &p = f.planes[0];
    p.pixel_bytes = int(order.size());
    p.comps = 0;
    int pad = 0;
    for (int ch : order) {
        if (ch < 0) {
            pad += 8;
            continue;
        }
        p.size[p.comps] = 8;
        p.pad[p.comps] = pad;
        p.map[p.comps] = ch;
        p.comps++;
        pad = 0;
    }
    return f;
}

// YUYV-style 4:2:2. `pos` = place of Y0, Cb, Y1, Cr in the macropixel.
CaptureFormat packed(uint32_t cc, const char *name, int depth, int bytes, std::initializer_list<int> pos)
{
    CaptureFormat f;
    f.fourcc = cc;
    f.name = name;
    f.depth = depth;
    f.chroma_x_shift = 1;
    f.layout = CaptureLayout::Packed422;
    f.packed_bytes = bytes;
    f.packed_shift = bytes * 8 - depth;
    std::copy(pos.begin(), pos.end(), f.packed_pos);
    // As uploaded after repack_packed422: planar 16-bit, values in the top bits.
    f.num_planes = 3;
    f.planes[0] = plane1(depth, 16 - depth, 2, 0);
    f.planes[1] = plane1(depth, 16 - depth, 2, 1, 1, 0);
    f.planes[2] = plane1(depth, 16 - depth, 2, 2, 1, 0);
    return f;
}

// Rockchip packed 10-bit: as uploaded after unpacking, the same planes as
// P010 (4:2:0), P210 (4:2:2) or a 4:4:4 equivalent.
CaptureFormat packed10(uint32_t cc, const char *name, int xs, int ys)
{
    CaptureFormat f = semi(cc, name, 10, 2, false, xs, ys, false);
    f.layout = CaptureLayout::Packed10;
    return f;
}

std::vector<CaptureFormat> build_formats()
{
    std::vector<CaptureFormat> v = {
        // 10/12-bit
        semi(V4L2_PIX_FMT_P010, "P010", 10, 2, false, 1, 1, false),
        semi(V4L2_PIX_FMT_P012, "P012", 12, 2, false, 1, 1, false),
        packed(V4L2_PIX_FMT_Y210, "Y210", 10, 2, {0, 1, 2, 3}),
        packed(V4L2_PIX_FMT_Y212, "Y212", 12, 2, {0, 1, 2, 3}),
        packed(V4L2_PIX_FMT_Y216, "Y216", 16, 2, {0, 1, 2, 3}),
        packed10(kFourccNV30, "NV30", 0, 0),
        packed10(kFourccNV20, "NV20", 1, 0),
        packed10(kFourccNV15, "NV15", 1, 1),
        // 8-bit semi-planar (what the RK3588 HDMI receiver delivers)
        semi(V4L2_PIX_FMT_NV24, "NV24", 8, 1, false, 0, 0, false),
        semi(V4L2_PIX_FMT_NV42, "NV42", 8, 1, true, 0, 0, false),
        semi(V4L2_PIX_FMT_NV16, "NV16", 8, 1, false, 1, 0, false),
        semi(V4L2_PIX_FMT_NV61, "NV61", 8, 1, true, 1, 0, false),
        semi(V4L2_PIX_FMT_NV12, "NV12", 8, 1, false, 1, 1, false),
        semi(V4L2_PIX_FMT_NV21, "NV21", 8, 1, true, 1, 1, false),
        semi(V4L2_PIX_FMT_NV16M, "NV16M", 8, 1, false, 1, 0, true),
        semi(V4L2_PIX_FMT_NV61M, "NV61M", 8, 1, true, 1, 0, true),
        semi(V4L2_PIX_FMT_NV12M, "NV12M", 8, 1, false, 1, 1, true),
        semi(V4L2_PIX_FMT_NV21M, "NV21M", 8, 1, true, 1, 1, true),
        // 8-bit planar
        planar(V4L2_PIX_FMT_YUV444M, "YUV444M", false, 0, 0, true),
        planar(V4L2_PIX_FMT_YUV422P, "YUV422P", false, 1, 0, false),
        planar(V4L2_PIX_FMT_YUV422M, "YUV422M", false, 1, 0, true),
        planar(V4L2_PIX_FMT_YUV420, "YU12", false, 1, 1, false),
        planar(V4L2_PIX_FMT_YVU420, "YV12", true, 1, 1, false),
        planar(V4L2_PIX_FMT_YUV420M, "YM12", false, 1, 1, true),
        // 8-bit packed 4:2:2 (USB capture sticks)
        packed(V4L2_PIX_FMT_YUYV, "YUYV", 8, 1, {0, 1, 2, 3}),
        packed(V4L2_PIX_FMT_YVYU, "YVYU", 8, 1, {0, 3, 2, 1}),
        packed(V4L2_PIX_FMT_UYVY, "UYVY", 8, 1, {1, 0, 3, 2}),
        packed(V4L2_PIX_FMT_VYUY, "VYUY", 8, 1, {1, 2, 3, 0}),
        // 8-bit RGB
        rgb8(V4L2_PIX_FMT_BGR24, "BGR24", {2, 1, 0}),
        rgb8(V4L2_PIX_FMT_RGB24, "RGB24", {0, 1, 2}),
        rgb8(V4L2_PIX_FMT_XBGR32, "XBGR32", {2, 1, 0, -1}),
        rgb8(V4L2_PIX_FMT_ABGR32, "ABGR32", {2, 1, 0, -1}),
        rgb8(V4L2_PIX_FMT_XRGB32, "XRGB32", {-1, 0, 1, 2}),
        rgb8(V4L2_PIX_FMT_ARGB32, "ARGB32", {-1, 0, 1, 2}),
        rgb8(V4L2_PIX_FMT_RGBX32, "RGBX32", {0, 1, 2, -1}),
        rgb8(V4L2_PIX_FMT_RGBA32, "RGBA32", {0, 1, 2, -1}),
    };
    std::stable_sort(v.begin(), v.end(),
                     [](const CaptureFormat &a, const CaptureFormat &b) { return capture_format_score(a) > capture_format_score(b); });
    return v;
}

} // namespace

int capture_format_score(const CaptureFormat &f)
{
    const int chroma = f.rgb ? 30 : 30 - 10 * (f.chroma_x_shift + f.chroma_y_shift);
    return f.depth * 100 + chroma + (f.layout == CaptureLayout::Direct ? 2 : 0) + (f.separate_planes ? 0 : 1);
}

const std::vector<CaptureFormat> &capture_formats()
{
    static const std::vector<CaptureFormat> v = build_formats();
    return v;
}

const CaptureFormat *find_capture_format(uint32_t fourcc)
{
    for (auto &f : capture_formats())
        if (f.fourcc == fourcc)
            return &f;
    return nullptr;
}

const CaptureFormat *pick_capture_format(const std::vector<uint32_t> &offered)
{
    for (auto &f : capture_formats()) // best first
        if (std::find(offered.begin(), offered.end(), f.fourcc) != offered.end())
            return &f;
    return nullptr;
}

std::string fourcc_name(uint32_t cc)
{
    if (auto *f = find_capture_format(cc))
        return f->name;
    std::string s;
    for (int i = 0; i < 4; i++) {
        char c = char((cc >> (8 * i)) & 0xFF);
        s += (c >= 32 && c < 127) ? c : '?';
    }
    return s;
}

size_t capture_plane_stride(const CaptureFormat &f, int i, size_t first_stride)
{
    if (i == 0)
        return first_stride;
    const CapturePlane &p = f.planes[i], &p0 = f.planes[0];
    return (first_stride * size_t(p.pixel_bytes) / size_t(p0.pixel_bytes)) >> p.x_shift;
}

int capture_plane_rows(const CaptureFormat &f, int i, int height)
{
    const int s = f.planes[i].y_shift;
    return (height + (1 << s) - 1) >> s;
}

CaptureColor capture_color(uint32_t cs, uint32_t xfer, uint32_t enc, uint32_t quant, bool rgb, int height,
                           const std::string &signal)
{
    CaptureColor c;
    // Fill in the driver's "default" values the way V4L2 defines them.
    if (cs == V4L2_COLORSPACE_DEFAULT)
        cs = rgb ? V4L2_COLORSPACE_SRGB : height <= 576 ? V4L2_COLORSPACE_SMPTE170M : V4L2_COLORSPACE_REC709;
    if (enc == V4L2_YCBCR_ENC_DEFAULT)
        enc = V4L2_MAP_YCBCR_ENC_DEFAULT(cs);
    if (quant == V4L2_QUANTIZATION_DEFAULT)
        quant = V4L2_MAP_QUANTIZATION_DEFAULT(rgb, cs, enc);

    switch (cs) {
    case V4L2_COLORSPACE_BT2020: c.prim = CaptureColor::Prim::BT2020; break;
    case V4L2_COLORSPACE_SMPTE170M:
    case V4L2_COLORSPACE_470_SYSTEM_M:
    case V4L2_COLORSPACE_BT878: c.prim = CaptureColor::Prim::BT601; break;
    case V4L2_COLORSPACE_470_SYSTEM_BG: c.prim = CaptureColor::Prim::BT601; break;
    default: c.prim = CaptureColor::Prim::BT709; break;
    }
    switch (enc) {
    case V4L2_YCBCR_ENC_BT2020:
    case V4L2_YCBCR_ENC_BT2020_CONST_LUM: c.matrix = CaptureColor::Matrix::BT2020; break;
    case V4L2_YCBCR_ENC_601:
    case V4L2_YCBCR_ENC_XV601: c.matrix = CaptureColor::Matrix::BT601; break;
    default: c.matrix = CaptureColor::Matrix::BT709; break;
    }
    c.trc = xfer == V4L2_XFER_FUNC_SMPTE2084 ? CaptureColor::Trc::PQ : CaptureColor::Trc::SDR;
    c.full_range = quant == V4L2_QUANTIZATION_FULL_RANGE;

    // The setting wins over the driver (V4L2 has no HLG value at all, and some
    // receivers do not pass the HDR InfoFrame on).
    if (signal == "sdr") {
        c.trc = CaptureColor::Trc::SDR;
        c.from_driver = false;
    } else if (signal == "hdr10" || signal == "hlg") {
        c.trc = signal == "hlg" ? CaptureColor::Trc::HLG : CaptureColor::Trc::PQ;
        c.prim = CaptureColor::Prim::BT2020;
        c.matrix = CaptureColor::Matrix::BT2020;
        c.from_driver = false;
    }
    return c;
}

const char *capture_color_name(const CaptureColor &c)
{
    using P = CaptureColor::Prim;
    using T = CaptureColor::Trc;
    if (c.trc == T::PQ)
        return c.prim == P::BT2020 ? "HDR10 (PQ, BT.2020)" : "PQ";
    if (c.trc == T::HLG)
        return "HLG (BT.2020)";
    return c.prim == P::BT2020 ? "SDR BT.2020" : c.prim == P::BT601 ? "SDR BT.601" : "SDR BT.709";
}

void unpack_packed10(const uint8_t *src, size_t n, uint16_t *dst)
{
    size_t i = 0;
    for (; i + 4 <= n; i += 4, src += 5) {
        const uint64_t v = uint64_t(src[0]) | uint64_t(src[1]) << 8 | uint64_t(src[2]) << 16 |
                           uint64_t(src[3]) << 24 | uint64_t(src[4]) << 32;
        dst[i] = uint16_t((v & 0x3FF) << 6);
        dst[i + 1] = uint16_t(((v >> 10) & 0x3FF) << 6);
        dst[i + 2] = uint16_t(((v >> 20) & 0x3FF) << 6);
        dst[i + 3] = uint16_t(((v >> 30) & 0x3FF) << 6);
    }
    // A last group of fewer than 4 samples still occupies its bytes.
    uint64_t v = 0;
    const size_t left = n - i, bytes = (left * 10 + 7) / 8;
    for (size_t b = 0; b < bytes; b++)
        v |= uint64_t(src[b]) << (8 * b);
    for (size_t k = 0; k < left; k++)
        dst[i + k] = uint16_t(((v >> (10 * k)) & 0x3FF) << 6);
}

size_t packed10_source_stride(const CaptureFormat &f, int i, size_t first_stride)
{
    if (i == 0)
        return first_stride;
    // Samples per row relative to the first plane: interleaved CbCr has 2
    // components at the chroma width.
    const CapturePlane &p = f.planes[i];
    return (first_stride * size_t(p.comps)) >> p.x_shift;
}

void repack_packed10(const CaptureFormat &f, const uint8_t *src, int w, int h, size_t stride,
                     std::vector<uint16_t> planes[3])
{
    size_t off = 0;
    for (int i = 0; i < f.num_planes; i++) {
        const CapturePlane &p = f.planes[i];
        const size_t samples = size_t((w + (1 << p.x_shift) - 1) >> p.x_shift) * size_t(p.comps);
        const int rows = capture_plane_rows(f, i, h);
        const size_t s = packed10_source_stride(f, i, stride);
        planes[i].resize(samples * size_t(rows));
        for (int y = 0; y < rows; y++)
            unpack_packed10(src + off + size_t(y) * s, samples, &planes[i][size_t(y) * samples]);
        off += s * size_t(rows);
    }
}

void repack_packed422(const CaptureFormat &f, const uint8_t *src, int w, int h, size_t stride,
                      std::vector<uint16_t> planes[3])
{
    const int cw = w / 2;
    planes[0].resize(size_t(w) * h);
    planes[1].resize(size_t(cw) * h);
    planes[2].resize(size_t(cw) * h);
    const int b = f.packed_bytes;
    const uint16_t mask = uint16_t(0xFFFF << f.packed_shift);
    auto get = [&](const uint8_t *m, int pos) -> uint16_t {
        if (b == 1)
            return uint16_t(m[pos] << 8);
        uint16_t v;
        std::memcpy(&v, m + 2 * pos, 2); // little endian, value in the top bits
        return uint16_t(v & mask);
    };
    for (int y = 0; y < h; y++) {
        const uint8_t *row = src + size_t(y) * stride;
        uint16_t *Y = &planes[0][size_t(y) * w], *U = &planes[1][size_t(y) * cw], *V = &planes[2][size_t(y) * cw];
        for (int x = 0; x < cw; x++) {
            const uint8_t *m = row + size_t(x) * 4 * b;
            Y[2 * x] = get(m, f.packed_pos[0]);
            U[x] = get(m, f.packed_pos[1]);
            Y[2 * x + 1] = get(m, f.packed_pos[2]);
            V[x] = get(m, f.packed_pos[3]);
        }
    }
}

} // namespace kestrel
