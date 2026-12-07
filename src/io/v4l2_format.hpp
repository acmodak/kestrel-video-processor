// SPDX-License-Identifier: GPL-3.0-or-later
// Pixel formats and colour signalling for V4L2 capture (io/v4l2_source.cpp).
//
// Kept apart from the device code and free of GPU types so it can be unit
// tested: which formats Kestrel takes, which one it prefers, how the planes of
// a captured buffer are laid out, and what colour the driver says it is.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kestrel {

// One plane of a captured picture, described the way libplacebo uploads it
// (pl_plane_data): `size` bits per component, `pad` ignored bits before each,
// `map` = which channel each component is (0 = Y or R, 1 = Cb or G, 2 = Cr or
// B), `pixel_bytes` from one pixel to the next.
struct CapturePlane {
    int x_shift = 0, y_shift = 0;   // plane size = picture size >> shift
    int pixel_bytes = 1;
    int comps = 1;
    int size[4] = {};
    int pad[4] = {};
    int map[4] = {};
};

enum class CaptureLayout {
    Direct,     // planes uploaded as they are
    Packed422,  // YUYV-style macropixels: unpacked on the CPU (repack_packed422)
    Packed10,   // Rockchip NV15 / NV20 / NV30: 4 samples in 5 bytes, unpacked on the CPU
};

struct CaptureFormat {
    uint32_t fourcc = 0;
    const char *name = "";
    bool rgb = false;
    int depth = 8;                  // bits of real picture information
    int chroma_x_shift = 0, chroma_y_shift = 0; // 4:2:0 = 1,1; 4:2:2 = 1,0
    CaptureLayout layout = CaptureLayout::Direct;
    bool separate_planes = false;   // "M" formats: each plane in its own buffer
    int num_planes = 1;
    CapturePlane planes[3];
    // Packed422 only: bytes per component (1 or 2), the component's position in
    // the 4-component macropixel for Y0, Cb, Y1, Cr, and the unused low bits.
    int packed_bytes = 1;
    int packed_pos[4] = {0, 1, 2, 3};
    int packed_shift = 0;
};

// Every format Kestrel can take, best first.
const std::vector<CaptureFormat> &capture_formats();
const CaptureFormat *find_capture_format(uint32_t fourcc);
// How good a format is: bit depth first, then chroma resolution, then formats
// that need no CPU unpacking.
int capture_format_score(const CaptureFormat &f);
// The best of the formats a device offers, or nullptr when none can be used.
const CaptureFormat *pick_capture_format(const std::vector<uint32_t> &offered);
// "NV12", "P010", or the four characters as they are.
std::string fourcc_name(uint32_t fourcc);
// Bytes per row of plane `i`, given the first plane's.
size_t capture_plane_stride(const CaptureFormat &f, int plane, size_t first_stride);
// Rows of plane `i` for a picture `height` rows high.
int capture_plane_rows(const CaptureFormat &f, int plane, int height);

// Colour signalled by the driver (v4l2_pix_format colorspace, xfer_func,
// ycbcr_enc, quantization), resolved to what the pipeline needs.
struct CaptureColor {
    enum class Prim { BT709, BT2020, BT601 } prim = Prim::BT709;
    enum class Matrix { BT709, BT2020, BT601 } matrix = Matrix::BT709;
    enum class Trc { SDR, PQ, HLG } trc = Trc::SDR;
    bool full_range = false;
    bool from_driver = true;        // false: the setting overrode the driver
};

// `signal` is the input.capture_signal setting: "auto" uses the driver's
// values; "sdr", "hdr10", "hlg" override them (for receivers that do not pass
// the HDR InfoFrame on). Values are the raw V4L2 enum numbers.
CaptureColor capture_color(uint32_t colorspace, uint32_t xfer_func, uint32_t ycbcr_enc, uint32_t quantization,
                           bool rgb, int height, const std::string &signal = "auto");
const char *capture_color_name(const CaptureColor &c);

// Rockchip's packed 10-bit formats (NV15 4:2:0, NV20 4:2:2, NV30 4:4:4):
// semi-planar like NV12, but 4 samples in 5 bytes, least significant bits
// first. Older kernel headers do not name them.
constexpr uint32_t kFourccNV15 = uint32_t('N') | uint32_t('V') << 8 | uint32_t('1') << 16 | uint32_t('5') << 24;
constexpr uint32_t kFourccNV20 = uint32_t('N') | uint32_t('V') << 8 | uint32_t('2') << 16 | uint32_t('0') << 24;
constexpr uint32_t kFourccNV30 = uint32_t('N') | uint32_t('V') << 8 | uint32_t('3') << 16 | uint32_t('0') << 24;

// Unpack `n` packed 10-bit samples into 16-bit values with the 10 bits at the
// top (P010 style). `n` need not be a multiple of 4.
void unpack_packed10(const uint8_t *src, size_t n, uint16_t *dst);

// Packed10 formats: bytes per row of the captured plane `i`, given the first's.
size_t packed10_source_stride(const CaptureFormat &f, int plane, size_t first_stride);

// Unpack a whole Packed10 picture (planes one after another in `src`, the
// first plane's rows `stride` bytes long) into P010-style planes: Y, then
// interleaved CbCr.
void repack_packed10(const CaptureFormat &f, const uint8_t *src, int w, int h, size_t stride,
                     std::vector<uint16_t> planes[3]);

// Unpack YUYV / UYVY / Y210 rows into planar 16-bit Y, Cb, Cr (values in the
// top bits, like the DeckLink path). Chroma planes are w/2 wide.
void repack_packed422(const CaptureFormat &f, const uint8_t *src, int w, int h, size_t stride,
                      std::vector<uint16_t> planes[3]);

} // namespace kestrel
