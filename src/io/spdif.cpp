// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/spdif.hpp"

#include "core/log.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/defs.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/mem.h>
}

namespace kestrel {

bool spdif_format_for(const AVCodecParameters *par, SpdifFormat *out)
{
    SpdifFormat f;
    const int sr = par->sample_rate > 0 ? par->sample_rate : 48000;
    switch (par->codec_id) {
    case AV_CODEC_ID_AC3:
        f = {sr, 2, "ac3"};
        break;
    case AV_CODEC_ID_EAC3:
        f = {sr * 4, 2, "eac3"}; // DD+ uses a 4x carrier (192 kHz for 48 kHz audio)
        break;
    case AV_CODEC_ID_DTS:
        if (par->profile == AV_PROFILE_DTS_HD_MA || par->profile == AV_PROFILE_DTS_HD_MA_X ||
            par->profile == AV_PROFILE_DTS_HD_MA_X_IMAX)
            f = {192000, 8, "dts-hd"}; // high bit rate: 8 x 192 kHz
        else if (par->profile == AV_PROFILE_DTS_HD_HRA)
            f = {192000, 2, "dts-hd"};
        else
            f = {sr, 2, "dts"};
        break;
    case AV_CODEC_ID_TRUEHD:
        f = {192000, 8, "truehd"}; // MAT in high bit rate: 8 x 192 kHz
        break;
    default:
        return false;
    }
    *out = f;
    return true;
}

SpdifPacker::~SpdifPacker()
{
    if (oc_) {
        if (oc_->pb)
            av_write_trailer(oc_);
        avformat_free_context(oc_);
    }
    if (io_) {
        av_freep(&io_->buffer);
        avio_context_free(&io_);
    }
}

int SpdifPacker::write_cb(void *opaque, const uint8_t *buf, int size)
{
    auto *self = static_cast<SpdifPacker *>(opaque);
    if (self->sink_)
        self->sink_->insert(self->sink_->end(), buf, buf + size);
    return size;
}

bool SpdifPacker::open(const AVCodecParameters *par)
{
    if (!spdif_format_for(par, &fmt_))
        return false;
    if (avformat_alloc_output_context2(&oc_, nullptr, "spdif", nullptr) < 0 || !oc_)
        return false;
    const int bufsize = 1 << 16;
    auto *buf = static_cast<unsigned char *>(av_malloc(bufsize));
    // FFmpeg 7 made the write callback's buffer const; accept both.
#if LIBAVFORMAT_VERSION_MAJOR >= 61
    auto cb = [](void *o, const uint8_t *b, int n) { return SpdifPacker::write_cb(o, b, n); };
#else
    auto cb = [](void *o, uint8_t *b, int n) { return SpdifPacker::write_cb(o, b, n); };
#endif
    io_ = avio_alloc_context(buf, bufsize, 1, this, nullptr, cb, nullptr);
    oc_->pb = io_;
    AVStream *st = avformat_new_stream(oc_, nullptr);
    if (!st || avcodec_parameters_copy(st->codecpar, par) < 0)
        return false;
    AVDictionary *opts = nullptr;
    if (fmt_.codec == "dts-hd")
        av_dict_set(&opts, "dtshd_rate", std::to_string(fmt_.rate * fmt_.channels / 2).c_str(), 0);
    int r = avformat_write_header(oc_, &opts);
    av_dict_free(&opts);
    if (r < 0) {
        KLOGW("spdif", "cannot pack %s for HDMI", fmt_.codec.c_str());
        return false;
    }
    KLOGI("spdif", "bitstream %s: IEC 61937 at %d Hz x %d channels", fmt_.codec.c_str(), fmt_.rate,
          fmt_.channels);
    return true;
}

bool SpdifPacker::pack(const AVPacket *pkt, std::vector<uint8_t> &out)
{
    sink_ = &out;
    AVPacket *p = av_packet_clone(pkt);
    p->stream_index = 0;
    int r = av_write_frame(oc_, p);
    av_packet_free(&p);
    avio_flush(io_);
    sink_ = nullptr;
    return r >= 0;
}

} // namespace kestrel
