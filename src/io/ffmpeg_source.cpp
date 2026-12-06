// SPDX-License-Identifier: GPL-3.0-or-later
// File player: FFmpeg demux + decode, audio to ALSA, frames mapped into
// libplacebo with pl_map_avframe (HDR10, HLG and Dolby Vision metadata included).
//
// Threads: demux -> {video decode -> frame queue}, {audio decode -> sink}.
// Decoding is on the CPU for now (portable); NVDEC/Vulkan hardware decoding is
// a later step and only changes how frames are produced, not how they are used.
#include "core/log.hpp"
#include "io/audio.hpp"
#include "io/source.hpp"
#include "io/spdif.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}
#define PL_LIBAV_IMPLEMENTATION 0
#include <libplacebo/utils/libav.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace kestrel {

namespace {

// Bounded queue of owned FFmpeg objects.
template <typename T, void (*Free)(T **)>
class Queue {
public:
    explicit Queue(size_t cap) : cap_(cap) {}
    ~Queue() { clear(); }
    // Returns false if aborted.
    bool push(T *v, const std::atomic<bool> &abort)
    {
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait(lk, [&] { return q_.size() < cap_ || abort; });
        if (abort) {
            Free(&v);
            return false;
        }
        q_.push_back(v);
        cv_.notify_all();
        return true;
    }
    // nullptr on timeout / abort / closed-and-empty.
    T *pop(int timeout_ms, const std::atomic<bool> &abort, bool *closed_empty)
    {
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                     [&] { return !q_.empty() || closed_ || abort; });
        *closed_empty = q_.empty() && closed_;
        if (q_.empty() || abort)
            return nullptr;
        T *v = q_.front();
        q_.pop_front();
        cv_.notify_all();
        return v;
    }
    void close()
    {
        std::lock_guard<std::mutex> lk(m_);
        closed_ = true;
        cv_.notify_all();
    }
    void reopen()
    {
        std::lock_guard<std::mutex> lk(m_);
        closed_ = false;
    }
    void wake() { cv_.notify_all(); }
    void clear()
    {
        std::lock_guard<std::mutex> lk(m_);
        for (T *v : q_)
            Free(&v);
        q_.clear();
    }
    size_t size()
    {
        std::lock_guard<std::mutex> lk(m_);
        return q_.size();
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<T *> q_;
    size_t cap_;
    bool closed_ = false;
};

using PacketQ = Queue<AVPacket, av_packet_free>;
using FrameQ = Queue<AVFrame, av_frame_free>;

class AvSourceFrame final : public SourceFrame {
public:
    AvSourceFrame(AVFrame *f, pl_tex *tex) : f_(f), tex_(tex) {}
    ~AvSourceFrame() override { av_frame_free(&f_); }
    bool map(pl_gpu gpu, pl_frame *out) override
    {
        pl_avframe_params p{};
        p.frame = f_;
        p.tex = tex_;
        p.map_dovi = true;
        return pl_map_avframe_ex(gpu, out, &p);
    }
    void unmap(pl_gpu gpu, pl_frame *f) override { pl_unmap_avframe(gpu, f); }

private:
    AVFrame *f_;
    pl_tex *tex_;
};

class FfmpegSource final : public VideoSource {
public:
    FfmpegSource(std::string path, bool loop, const AudioSettings *audio)
        : path_(std::move(path)), loop_(loop), want_audio_(audio != nullptr), vpq_(256), apq_(1024),
          vfq_(12)
    {
        if (audio)
            audio_ = *audio;
    }
    ~FfmpegSource() override
    {
        abort_ = true;
        vpq_.wake();
        apq_.wake();
        vfq_.wake();
        for (std::thread *t : {&demux_, &vdec_, &adec_})
            if (t->joinable())
                t->join();
        avcodec_free_context(&vctx_);
        avcodec_free_context(&actx_);
        avformat_close_input(&fmt_);
        swr_free(&swr_);
    }

    bool open() override
    {
        if (avformat_open_input(&fmt_, path_.c_str(), nullptr, nullptr) < 0) {
            KLOGE("ffmpeg", "cannot open %s", path_.c_str());
            return false;
        }
        if (avformat_find_stream_info(fmt_, nullptr) < 0)
            return false;
        vidx_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (vidx_ < 0) {
            KLOGE("ffmpeg", "%s has no video", path_.c_str());
            return false;
        }
        if (!open_codec(vidx_, &vctx_, /*video=*/true))
            return false;
        AVStream *vs = fmt_->streams[vidx_];
        AVRational fr = av_guess_frame_rate(fmt_, vs, nullptr);
        info_.fps = fr.num && fr.den ? av_q2d(fr) : 24.0;
        info_.width = vctx_->width;
        info_.height = vctx_->height;
        info_.hdr = vctx_->color_trc == AVCOL_TRC_SMPTE2084 || vctx_->color_trc == AVCOL_TRC_ARIB_STD_B67;
        info_.description = path_;

        if (want_audio_) {
            aidx_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_AUDIO, -1, vidx_, nullptr, 0);
#ifdef KESTREL_WITH_ALSA
            // Bitstream when possible: the receiver decodes Dolby / DTS itself.
            if (aidx_ >= 0 && audio_.passthrough) {
                packer_ = std::make_unique<SpdifPacker>();
                if (packer_->open(fmt_->streams[aidx_]->codecpar)) {
                    sink_ = make_alsa_sink(audio_.device);
                    const SpdifFormat &sf = packer_->format();
                    if (sink_->open(sf.rate, sf.channels, true)) {
                        info_.has_audio = true;
                        bitstream_ = true;
                    } else {
                        KLOGW("ffmpeg", "the audio device refused the %s bitstream; decoding instead",
                              sf.codec.c_str());
                        sink_.reset();
                    }
                }
                if (!bitstream_)
                    packer_.reset();
            }
            if (aidx_ >= 0 && !bitstream_ && open_codec(aidx_, &actx_)) {
                sink_ = make_alsa_sink(audio_.device);
                int ch = std::min(actx_->ch_layout.nb_channels, 8);
                if (sink_->open(actx_->sample_rate, ch)) {
                    AVChannelLayout out_layout;
                    av_channel_layout_default(&out_layout, ch);
                    if (swr_alloc_set_opts2(&swr_, &out_layout, AV_SAMPLE_FMT_S32, actx_->sample_rate,
                                            &actx_->ch_layout, actx_->sample_fmt, actx_->sample_rate,
                                            0, nullptr) >= 0 && swr_init(swr_) >= 0) {
                        out_channels_ = ch;
                        info_.has_audio = true;
                    }
                }
                if (!info_.has_audio)
                    sink_.reset();
            }
#endif
        }
        KLOGI("ffmpeg", "%s: %dx%d @ %.3f fps, %s, audio %s", path_.c_str(), info_.width, info_.height,
              info_.fps, info_.hdr ? "HDR" : "SDR", info_.has_audio ? "on" : "off");

        demux_ = std::thread([this] { demux_loop(); });
        vdec_ = std::thread([this] { video_loop(); });
        if (info_.has_audio)
            adec_ = std::thread([this] { audio_loop(); });
        return true;
    }

    SourceInfo info() const override { return info_; }
    void set_hwdec(const std::string &h) { hwdec_ = h; }

    std::unique_ptr<SourceFrame> read(int timeout_ms, bool *eof) override
    {
        for (;;) {
            bool closed_empty = false;
            AVFrame *f = vfq_.pop(timeout_ms, abort_, &closed_empty);
            *eof = closed_empty && vgen_done_ == gen_.load();
            if (!f)
                return nullptr;
            // Frames decoded before the latest seek are stale.
            if (reinterpret_cast<intptr_t>(f->opaque) != gen_.load()) {
                av_frame_free(&f);
                continue;
            }
            AVStream *vs = fmt_->streams[vidx_];
            int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
            double pts = ts != AV_NOPTS_VALUE ? ts * av_q2d(vs->time_base) - start_seconds() : 0.0;
            // After a seek the decoder starts at the keyframe before the target.
            if (pts < skip_until_) {
                av_frame_free(&f);
                continue;
            }
            auto out = std::make_unique<AvSourceFrame>(f, tex_);
            out->pts = pts;
            out->index = frame_count_++;
            out->hdr = f->color_trc == AVCOL_TRC_SMPTE2084 || f->color_trc == AVCOL_TRC_ARIB_STD_B67 ||
                       av_frame_get_side_data(f, AV_FRAME_DATA_DOVI_METADATA) != nullptr;
            position_ = pts;
            return out;
        }
    }

    double clock() const override
    {
        if (!sink_)
            return -1.0;
        double c = sink_->clock();
        // Positive delay: the picture waits for the sound (lip sync).
        return c < 0 ? c : c - audio_.delay_ms / 1000.0;
    }
    double duration() const override
    {
        return fmt_ && fmt_->duration != AV_NOPTS_VALUE ? double(fmt_->duration) / AV_TIME_BASE : 0.0;
    }
    bool can_seek() const override { return true; }

    bool seek(double seconds) override
    {
        seconds = std::max(0.0, duration() > 0 ? std::min(seconds, duration() - 0.5) : seconds);
        {
            std::lock_guard<std::mutex> lk(seek_m_);
            seek_to_ = seconds;
            seek_pending_ = true;
        }
        skip_until_ = seconds - 0.5 / std::max(info_.fps, 1.0);
        gen_++;            // everything decoded from now on until the seek lands is stale...
        vpq_.clear();
        apq_.clear();
        vpq_.reopen();
        apq_.reopen();
        vfq_.clear();
        vfq_.reopen();
        if (sink_)
            sink_->drop();
        vpq_.wake();
        apq_.wake();
        vfq_.wake();
        seek_cv_.notify_all();
        return true;
    }

    void release_gpu(pl_gpu gpu) override
    {
        for (pl_tex &t : tex_)
            pl_tex_destroy(gpu, &t);
    }
    void set_paused(bool p) override
    {
        paused_ = p;
        if (sink_)
            sink_->pause(p);
        pause_cv_.notify_all();
    }

private:
    // Common zero for audio and video: the container's start time.
    double start_seconds() const
    {
        return fmt_->start_time != AV_NOPTS_VALUE ? double(fmt_->start_time) / AV_TIME_BASE : 0.0;
    }

    // Hardware decoding: the GPU's decoder (NVDEC via CUDA, VA-API, or Vulkan
    // video), frames copied once to system memory for the render path.
    static enum AVPixelFormat pick_hw_format(AVCodecContext *ctx, const enum AVPixelFormat *fmts)
    {
        auto *self = static_cast<FfmpegSource *>(ctx->opaque);
        for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++)
            if (*p == self->hw_pix_fmt_)
                return *p;
        if (!self->hw_warned_.exchange(true))
            KLOGW("ffmpeg", "hardware decoder cannot handle this stream; decoding on the CPU");
        return fmts[0] == self->hw_pix_fmt_ && fmts[1] != AV_PIX_FMT_NONE ? fmts[1] : fmts[0];
    }

    bool setup_hwdec(const AVCodec *dec, AVCodecContext *ctx)
    {
        if (hwdec_ == "no")
            return false;
        std::vector<AVHWDeviceType> want;
        if (hwdec_ == "auto")
            want = {AV_HWDEVICE_TYPE_CUDA, AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_VULKAN};
        else
            want = {av_hwdevice_find_type_by_name(hwdec_.c_str())};
        for (AVHWDeviceType type : want) {
            if (type == AV_HWDEVICE_TYPE_NONE)
                continue;
            for (int i = 0;; i++) {
                const AVCodecHWConfig *c = avcodec_get_hw_config(dec, i);
                if (!c)
                    break;
                if (!(c->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) || c->device_type != type)
                    continue;
                AVBufferRef *dev = nullptr;
                if (av_hwdevice_ctx_create(&dev, type, nullptr, nullptr, 0) < 0)
                    break; // this kind of device is not present
                ctx->hw_device_ctx = dev;
                ctx->opaque = this;
                ctx->get_format = pick_hw_format;
                hw_pix_fmt_ = c->pix_fmt;
                KLOGI("ffmpeg", "hardware decoding: %s (%s)", av_hwdevice_get_type_name(type), dec->name);
                return true;
            }
        }
        KLOGI("ffmpeg", "no hardware decoder available; decoding on the CPU");
        return false;
    }

    bool open_codec(int idx, AVCodecContext **ctx, bool video = false)
    {
        AVStream *st = fmt_->streams[idx];
        const AVCodec *dec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!dec)
            return false;
        *ctx = avcodec_alloc_context3(dec);
        avcodec_parameters_to_context(*ctx, st->codecpar);
        (*ctx)->thread_count = 0; // auto
        (*ctx)->pkt_timebase = st->time_base;
        if (video)
            setup_hwdec(dec, *ctx);
        if (avcodec_open2(*ctx, dec, nullptr) < 0) {
            KLOGE("ffmpeg", "cannot open decoder %s", dec->name);
            avcodec_free_context(ctx);
            return false;
        }
        return true;
    }

    // Demuxer: reads packets; on seek, repositions and starts a new generation.
    // At the end of the file it waits (a seek may come) instead of exiting.
    void demux_loop()
    {
        AVPacket *pkt = av_packet_alloc();
        bool at_end = false;
        while (!abort_) {
            {
                std::unique_lock<std::mutex> lk(seek_m_);
                if (at_end && !seek_pending_)
                    seek_cv_.wait_for(lk, std::chrono::milliseconds(100), [&] { return seek_pending_ || abort_.load(); });
                if (seek_pending_) {
                    seek_pending_ = false;
                    int64_t ts = int64_t((seek_to_ + start_seconds()) * AV_TIME_BASE);
                    if (av_seek_frame(fmt_, -1, ts, AVSEEK_FLAG_BACKWARD) < 0)
                        KLOGW("ffmpeg", "seek to %.1f s failed", seek_to_);
                    vpq_.clear();
                    apq_.clear();
                    vpq_.reopen();
                    apq_.reopen();
                    demux_gen_ = gen_.load();
                    at_end = false;
                }
            }
            if (at_end)
                continue;
            int r = av_read_frame(fmt_, pkt);
            if (r < 0) {
                // End of file (or read error): let the decoders drain, then wait.
                eof_gen_ = demux_gen_;
                vpq_.close();
                apq_.close();
                at_end = true;
                continue;
            }
            AVPacket *c = nullptr;
            if (pkt->stream_index == vidx_ || (pkt->stream_index == aidx_ && info_.has_audio)) {
                c = av_packet_clone(pkt);
                c->opaque = reinterpret_cast<void *>(intptr_t(demux_gen_));
                (pkt->stream_index == vidx_ ? vpq_ : apq_).push(c, abort_);
            }
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
        vpq_.close();
        apq_.close();
    }

    void video_loop()
    {
        AVFrame *f = av_frame_alloc();
        int64_t gen = gen_.load();
        bool drained = false;
        while (!abort_) {
            if (gen != gen_.load()) {
                avcodec_flush_buffers(vctx_);
                gen = gen_.load();
                drained = false;
            }
            bool closed = false;
            AVPacket *p = vpq_.pop(50, abort_, &closed);
            // An end-of-file marker only counts for the generation that reached it
            // (a seek may have been requested after the demuxer hit the end).
            if (closed && eof_gen_ != gen) {
                if (!p)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                closed = false;
            }
            if (!p && !closed)
                continue;
            if (!p && drained) {
                vgen_done_ = gen; // end of stream reached for this generation
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            if (p && reinterpret_cast<intptr_t>(p->opaque) != gen) {
                av_packet_free(&p); // from before the seek
                continue;
            }
            avcodec_send_packet(vctx_, p); // nullptr flushes at the end
            av_packet_free(&p);
            while (!abort_) {
                if (avcodec_receive_frame(vctx_, f) != 0)
                    break;
                if (f->format == hw_pix_fmt_ && f->hw_frames_ctx) {
                    AVFrame *sw = av_frame_alloc();
                    if (av_hwframe_transfer_data(sw, f, 0) < 0 || av_frame_copy_props(sw, f) < 0) {
                        av_frame_free(&sw);
                        av_frame_unref(f);
                        continue;
                    }
                    av_frame_unref(f);
                    av_frame_move_ref(f, sw);
                    av_frame_free(&sw);
                }
                AVFrame *c = av_frame_clone(f);
                c->opaque = reinterpret_cast<void *>(intptr_t(gen));
                vfq_.push(c, abort_);
                av_frame_unref(f);
            }
            if (closed) {
                drained = true;
                vfq_.close();
            }
        }
        av_frame_free(&f);
        vfq_.close();
    }

    void audio_loop()
    {
        AVFrame *f = av_frame_alloc();
        std::vector<int32_t> buf;
        AVStream *as = fmt_->streams[aidx_];
        int64_t gen = gen_.load();
        while (!abort_) {
            {
                std::unique_lock<std::mutex> lk(pause_m_);
                pause_cv_.wait(lk, [&] { return !paused_ || abort_; });
            }
            if (gen != gen_.load()) {
                if (actx_)
                    avcodec_flush_buffers(actx_);
                if (bitstream_) { // TrueHD's MAT framing must restart cleanly
                    packer_ = std::make_unique<SpdifPacker>();
                    packer_->open(fmt_->streams[aidx_]->codecpar);
                }
                gen = gen_.load();
            }
            bool closed = false;
            AVPacket *p = apq_.pop(50, abort_, &closed);
            if (!p) {
                if (closed) // end of file: wait for a seek
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            if (reinterpret_cast<intptr_t>(p->opaque) != gen) {
                av_packet_free(&p);
                continue;
            }
            if (bitstream_) {
                int64_t ts = p->pts != AV_NOPTS_VALUE ? p->pts : p->dts;
                double pts = ts != AV_NOPTS_VALUE ? ts * av_q2d(as->time_base) - start_seconds() : 0.0;
                if (pts >= skip_until_ - 0.05 && packer_->pack(p, iec_) && !iec_.empty()) {
                    const int frame_bytes = 2 * packer_->format().channels;
                    sink_->write(iec_.data(), int(iec_.size() / frame_bytes), pts);
                }
                iec_.clear();
                av_packet_free(&p);
                continue;
            }
            avcodec_send_packet(actx_, p);
            av_packet_free(&p);
            while (!abort_ && avcodec_receive_frame(actx_, f) == 0) {
                int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
                double pts = ts != AV_NOPTS_VALUE ? ts * av_q2d(as->time_base) - start_seconds() : 0.0;
                if (gen != gen_.load() || pts < skip_until_ - 0.05) {
                    av_frame_unref(f); // stale, or before the seek target
                    continue;
                }
                int max_out = swr_get_out_samples(swr_, f->nb_samples);
                buf.resize(size_t(max_out) * out_channels_);
                uint8_t *outp = reinterpret_cast<uint8_t *>(buf.data());
                int n = swr_convert(swr_, &outp, max_out, (const uint8_t **)f->extended_data, f->nb_samples);
                if (n > 0)
                    sink_->write(buf.data(), n, pts);
                av_frame_unref(f);
            }
        }
        av_frame_free(&f);
    }

    std::string path_;
    bool loop_, want_audio_;
    AVFormatContext *fmt_ = nullptr;
    AVCodecContext *vctx_ = nullptr, *actx_ = nullptr;
    SwrContext *swr_ = nullptr;
    int vidx_ = -1, aidx_ = -1, out_channels_ = 2;
    SourceInfo info_;
    PacketQ vpq_, apq_;
    FrameQ vfq_;
    std::thread demux_, vdec_, adec_;
    std::atomic<bool> abort_{false};
    int64_t frame_count_ = 0;
    pl_tex tex_[4] = {};
    std::unique_ptr<AudioSink> sink_;
    AudioSettings audio_;
    std::string hwdec_ = "auto";
    enum AVPixelFormat hw_pix_fmt_ = AV_PIX_FMT_NONE;
    std::atomic<bool> hw_warned_{false};
    std::unique_ptr<SpdifPacker> packer_;
    bool bitstream_ = false;
    std::vector<uint8_t> iec_;
    std::mutex pause_m_;
    std::condition_variable pause_cv_;
    std::atomic<bool> paused_{false};
    // seeking
    std::mutex seek_m_;
    std::condition_variable seek_cv_;
    bool seek_pending_ = false;
    double seek_to_ = 0;
    std::atomic<int64_t> gen_{0};
    int64_t demux_gen_ = 0;
    std::atomic<int64_t> vgen_done_{-1};
    std::atomic<int64_t> eof_gen_{-1};
    std::atomic<double> skip_until_{-1e9};
    std::atomic<double> position_{0};
};

} // namespace

std::unique_ptr<VideoSource> make_ffmpeg_source(const std::string &path, bool loop, const AudioSettings *audio,
                                                const std::string &hwdec)
{
    auto s = std::make_unique<FfmpegSource>(path, loop, audio);
    s->set_hwdec(hwdec);
    return s;
}

} // namespace kestrel
