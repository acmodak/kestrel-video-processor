// SPDX-License-Identifier: GPL-3.0-or-later
// Bitstream audio: compressed tracks wrapped as IEC 61937 for HDMI, so the AV
// receiver decodes them (Dolby TrueHD / Atmos, DTS-HD MA / DTS:X, DD+, DD, DTS).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct AVCodecParameters;
struct AVFormatContext;
struct AVIOContext;
struct AVPacket;

namespace kestrel {

struct SpdifFormat {
    int rate = 48000;     // carrier sample rate on HDMI
    int channels = 2;     // 2, or 8 for high-bit-rate formats (TrueHD, DTS-HD MA)
    std::string codec;    // ac3, eac3, dts, dts-hd, truehd
};

// Which IEC 61937 carrier a codec needs; false if it cannot be passed through.
bool spdif_format_for(const AVCodecParameters *par, SpdifFormat *out);

class SpdifPacker {
public:
    ~SpdifPacker();
    bool open(const AVCodecParameters *par);
    // Pack one compressed packet; returns IEC 61937 frames ready for the device
    // (16-bit little-endian samples, `format().channels` per frame).
    bool pack(const AVPacket *pkt, std::vector<uint8_t> &out);
    const SpdifFormat &format() const { return fmt_; }

    static int write_cb(void *opaque, const uint8_t *buf, int size);

private:
    ::AVFormatContext *oc_ = nullptr;
    ::AVIOContext *io_ = nullptr;
    std::vector<uint8_t> *sink_ = nullptr;
    SpdifFormat fmt_;
};

} // namespace kestrel
