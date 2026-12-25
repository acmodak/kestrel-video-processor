// SPDX-License-Identifier: GPL-3.0-or-later
// PNG through FFmpeg's encoder, which the engine already links.
#include "io/png_writer.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
}

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unistd.h>

namespace kestrel {

namespace {

uint32_t crc32_png(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

struct FreeCtx { void operator()(AVCodecContext *c) const { avcodec_free_context(&c); } };
struct FreeFrame { void operator()(AVFrame *f) const { av_frame_free(&f); } };
struct FreePacket { void operator()(AVPacket *p) const { av_packet_free(&p); } };

} // namespace

bool write_png(const std::string &path, const CaptureImage &img, std::string *err)
{
    auto fail = [&](const std::string &why) {
        if (err)
            *err = why;
        return false;
    };
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_PNG);
    if (!codec)
        return fail("this FFmpeg has no PNG encoder");
    std::unique_ptr<AVCodecContext, FreeCtx> cc(avcodec_alloc_context3(codec));
    std::unique_ptr<AVFrame, FreeFrame> fr(av_frame_alloc());
    std::unique_ptr<AVPacket, FreePacket> pk(av_packet_alloc());
    if (!cc || !fr || !pk || img.rgb.empty())
        return fail("no picture");
    cc->width = fr->width = img.w;
    cc->height = fr->height = img.h;
    cc->pix_fmt = img.bits == 16 ? AV_PIX_FMT_RGB48BE : AV_PIX_FMT_RGB24;
    fr->format = cc->pix_fmt;
    cc->time_base = {1, 1};
    cc->compression_level = 2; // quick; a little larger
    if (avcodec_open2(cc.get(), codec, nullptr) < 0 || av_frame_get_buffer(fr.get(), 0) < 0)
        return fail("the PNG encoder did not start");
    const size_t row = size_t(img.w) * 3 * (img.bits / 8);
    for (int y = 0; y < img.h; y++)
        std::memcpy(fr->data[0] + ptrdiff_t(y) * fr->linesize[0], img.rgb.data() + size_t(y) * row, row);
    if (avcodec_send_frame(cc.get(), fr.get()) < 0 || avcodec_send_frame(cc.get(), nullptr) < 0 ||
        avcodec_receive_packet(cc.get(), pk.get()) < 0)
        return fail("the picture could not be encoded");

    FILE *f = std::fopen(path.c_str(), "wbx");
    if (!f)
        return fail("cannot write " + path + ": " + std::strerror(errno));
    // Signature and IHDR are the first 33 bytes; cICP goes right after.
    const size_t head = 33, size = size_t(pk->size);
    bool ok = size > head && std::fwrite(pk->data, 1, head, f) == head;
    if (ok && img.pq) {
        uint8_t c[16] = {0, 0, 0, 4, 'c', 'I', 'C', 'P', 9, 16, 0, 1};
        const uint32_t crc = crc32_png(c + 4, 8);
        for (int i = 0; i < 4; i++)
            c[12 + i] = uint8_t(crc >> (24 - 8 * i));
        ok = std::fwrite(c, 1, sizeof(c), f) == sizeof(c);
    }
    ok = ok && std::fwrite(pk->data + head, 1, size - head, f) == size - head;
    ok = std::fclose(f) == 0 && ok;
    if (!ok) {
        unlink(path.c_str());
        return fail("writing " + path + " failed (disk full?)");
    }
    return true;
}

} // namespace kestrel
