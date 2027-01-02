// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/bluray.hpp"
#include "core/log.hpp"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
#include <libbluray/bluray.h>
#include <libbluray/filesystem.h>
#include <libbluray/log_control.h>
}

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace kestrel {
namespace {

constexpr int64_t kSecond = 90000;      // clip and playlist times are in 90 kHz
constexpr int64_t kWrap = int64_t(1) << 33;
// A jump lands on any packet, not on a key frame. Those come at most every
// second or two on a disc, so start this far before the wanted time.
constexpr int64_t kPreroll = 5 * kSecond / 2;
// The sound of the last pictures sits a little after them in the file.
constexpr int64_t kTail = 3 * kSecond / 2;
constexpr uint32_t kMinTitleSeconds = 120;

void bd_log(const char *msg)
{
    std::string s = msg ? msg : "";
    while (!s.empty() && s.back() == '\n')
        s.pop_back();
    if (!s.empty())
        KLOGI("bluray", "%s", s.c_str());
}

struct Stream {
    int pid;
    std::string lang;
};

struct Clip {
    std::string file;
    int64_t start = 0, in = 0, out = 0; // start: in the film; in, out: in the clip
    std::vector<Stream> video, audio, subs;
    int64_t length() const { return out - in; }
};

// One .m2ts file of the disc, taken apart by FFmpeg.
class ClipFile {
public:
    ~ClipFile()
    {
        avformat_close_input(&fmt_);
        if (io_)
            av_freep(&io_->buffer);
        avio_context_free(&io_);
        if (file_)
            file_->close(file_);
    }
    bool open(BLURAY *bd, const std::string &name, bool probe)
    {
        file_ = bd_open_file_dec(bd, name.c_str());
        if (!file_)
            return false;
        size_ = file_->seek(file_, 0, SEEK_END);
        file_->seek(file_, 0, SEEK_SET);
        constexpr int kBuf = 192 * 32 * 32; // whole aligned units of the disc
        auto *buf = static_cast<unsigned char *>(av_malloc(kBuf));
        io_ = avio_alloc_context(buf, kBuf, 0, this, read_cb, nullptr, seek_cb);
        fmt_ = avformat_alloc_context();
        if (!io_ || !fmt_)
            return false;
        fmt_->pb = io_;
        if (probe)
            fmt_->probesize = 50'000'000; // half a second of UHD is not enough to know every track
        return avformat_open_input(&fmt_, name.c_str(), av_find_input_format("mpegts"), nullptr) >= 0 &&
               (!probe || avformat_find_stream_info(fmt_, nullptr) >= 0);
    }
    AVFormatContext *fmt() { return fmt_; }

private:
    static int read_cb(void *o, uint8_t *buf, int n)
    {
        auto *f = static_cast<ClipFile *>(o)->file_;
        const int64_t got = f->read(f, buf, n);
        return got > 0 ? int(got) : got == 0 ? AVERROR_EOF : AVERROR(EIO);
    }
    static int64_t seek_cb(void *o, int64_t off, int whence)
    {
        auto *self = static_cast<ClipFile *>(o);
        if (whence & AVSEEK_SIZE)
            return self->size_;
        const int64_t r = self->file_->seek(self->file_, off, whence & ~AVSEEK_FORCE);
        return r < 0 ? AVERROR(EIO) : self->file_->tell(self->file_);
    }
    BD_FILE_H *file_ = nullptr;
    AVIOContext *io_ = nullptr;
    AVFormatContext *fmt_ = nullptr;
    int64_t size_ = 0;
};

// Encrypted: the disc's 6144-byte units start in the clear, the rest is noise.
// Copies without encryption often keep the AACS folder, so that proves nothing.
bool looks_encrypted(BLURAY *bd, const std::string &name)
{
    BD_FILE_H *f = bd_open_file_dec(bd, name.c_str());
    if (!f)
        return false;
    uint8_t unit[6144];
    int units = 0, bad = 0;
    for (; units < 8 && f->read(f, unit, sizeof unit) == int64_t(sizeof unit); units++)
        for (int k = 1; k < 32; k++)
            if (unit[192 * k + 4] != 0x47) {
                bad++;
                break;
            }
    f->close(f);
    return units > 0 && bad * 2 > units;
}

class Film final : public BlurayFilm {
public:
    ~Film() override
    {
        now_.reset();
        probe_.reset();
        if (bd_)
            bd_close(bd_);
    }

    bool open(const DiscPath &d, std::string *why, bool *not_bluray)
    {
        *not_bluray = false;
        bd_set_debug_handler(bd_log);
        bd_ = bd_open(d.root.c_str(), nullptr);
        if (!bd_) {
            *not_bluray = true;
            *why = "no Blu-ray found in it";
            return false;
        }
        BLURAY_TITLE_INFO *t = nullptr;
        if (d.playlist >= 0) {
            t = bd_get_playlist_info(bd_, uint32_t(d.playlist), 0);
        } else {
            uint32_t n = bd_get_titles(bd_, TITLES_RELEVANT, kMinTitleSeconds);
            if (!n) // a short disc
                n = bd_get_titles(bd_, TITLES_RELEVANT, 0);
            *not_bluray = !n;
            const int main = n ? bd_get_main_title(bd_) : -1;
            if (main >= 0)
                t = bd_get_title_info(bd_, uint32_t(main), 0);
            for (uint32_t i = 0; i < n && i < 20; i++)
                if (BLURAY_TITLE_INFO *o = bd_get_title_info(bd_, i, 0)) {
                    KLOGI("bluray", "title %05u.mpls: %d:%02d:%02d, %u clips%s", o->playlist, hours(o->duration),
                          minutes(o->duration), secs(o->duration), o->clip_count, int(i) == main ? " (main film)" : "");
                    bd_free_title_info(o);
                }
        }
        if (!t || !t->clip_count) {
            if (t)
                bd_free_title_info(t);
            *why = d.playlist >= 0 ? "the disc has no such playlist" : "no Blu-ray film found in it";
            return false;
        }
        take(*t);
        KLOGI("bluray", "playing %05u.mpls of %s: %d:%02d:%02d in %u clips", t->playlist, d.root.c_str(),
              hours(t->duration), minutes(t->duration), secs(t->duration), t->clip_count);
        bd_free_title_info(t);

        size_t longest = 0;
        for (size_t i = 1; i < clips_.size(); i++)
            if (clips_[i].length() > clips_[longest].length())
                longest = i;
        main_ = longest;
        if (looks_encrypted(bd_, clips_[longest].file)) {
            *why = "the disc is encrypted, which Kestrel does not support";
            return false;
        }
        probe_ = std::make_unique<ClipFile>();
        if (!probe_->open(bd_, clips_[longest].file, true)) {
            *why = "cannot read " + clips_[longest].file;
            return false;
        }
        name_streams();
        return start_clip(0, clips_[0].in);
    }

    AVFormatContext *streams() override { return probe_->fmt(); }
    bool listed(const AVStream *st) const override
    {
        const Clip &c = clips_[main_];
        for (auto *l : {&c.video, &c.audio, &c.subs})
            for (auto &s : *l)
                if (s.pid == st->id)
                    return true;
        return false;
    }
    int default_audio() const override
    {
        AVFormatContext *f = probe_->fmt();
        for (auto &s : clips_[main_].audio)
            // TrueHD shares its PID with a plain AC-3 track, listed after it.
            for (unsigned i = 0; i < f->nb_streams; i++)
                if (f->streams[i]->id == s.pid && f->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
                    return int(i);
        return -1;
    }
    double duration() const override { return double(length_) / kSecond; }

    int read(AVPacket *pkt) override
    {
        for (;;) {
            if (at_ >= clips_.size())
                return AVERROR_EOF;
            const Clip &c = clips_[at_];
            int r = now_ ? av_read_frame(now_->fmt(), pkt) : AVERROR_EOF;
            if (r < 0) {
                if (r != AVERROR_EOF)
                    KLOGW("bluray", "%s ended early (read error)", c.file.c_str());
                next_clip();
                continue;
            }
            const int to = match(pkt->stream_index);
            if (to < 0) {
                av_packet_unref(pkt);
                continue;
            }
            const AVMediaType type = probe_->fmt()->streams[to]->codecpar->codec_type;
            const bool video = type == AVMEDIA_TYPE_VIDEO;
            // The clip's own times: unwrapped around its start.
            for (int64_t *t : {&pkt->pts, &pkt->dts})
                if (*t != AV_NOPTS_VALUE) {
                    while (*t - c.in > kWrap / 2)
                        *t -= kWrap;
                    while (c.in - *t > kWrap / 2)
                        *t += kWrap;
                }
            const int64_t t = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
            const int64_t d = pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts;
            if (video && d != AV_NOPTS_VALUE) {
                if (fresh_ && from_ - d > 2 * kPreroll) {
                    // The film uses only a later part of this clip.
                    av_packet_unref(pkt);
                    fresh_ = false;
                    jump(from_);
                    continue;
                }
                fresh_ = false;
                if (d >= c.out + kTail) {
                    av_packet_unref(pkt);
                    next_clip();
                    continue;
                }
            }
            if (t != AV_NOPTS_VALUE && (t < c.in || t >= c.out)) {
                // Outside the part the film uses. Pictures there may still be
                // needed to decode those inside.
                if (!video) {
                    av_packet_unref(pkt);
                    continue;
                }
                pkt->flags |= AV_PKT_FLAG_DISCARD;
            }
            for (int64_t *x : {&pkt->pts, &pkt->dts})
                if (*x != AV_NOPTS_VALUE)
                    *x += c.start - c.in;
            pkt->stream_index = to;
            return 0;
        }
    }

    bool seek(double seconds) override
    {
        const int64_t t = std::clamp<int64_t>(int64_t(seconds * kSecond), 0, std::max<int64_t>(length_ - 1, 0));
        size_t i = 0;
        while (i + 1 < clips_.size() && clips_[i + 1].start <= t)
            i++;
        const int64_t in_clip = clips_[i].in + t - clips_[i].start;
        if (!start_clip(i, in_clip))
            return false;
        fresh_ = false;
        // Near the clip's beginning: simply from there.
        if (in_clip - clips_[i].in > kPreroll)
            jump(in_clip);
        else
            fresh_ = true;
        return true;
    }

private:
    static int hours(uint64_t d) { return int(d / kSecond / 3600); }
    static int minutes(uint64_t d) { return int(d / kSecond / 60 % 60); }
    static int secs(uint64_t d) { return int(d / kSecond % 60); }

    void take(const BLURAY_TITLE_INFO &t)
    {
        auto list = [](const BLURAY_STREAM_INFO *s, int n) {
            std::vector<Stream> v;
            for (int i = 0; i < n; i++)
                v.push_back({s[i].pid, std::string(reinterpret_cast<const char *>(s[i].lang),
                                                   strnlen(reinterpret_cast<const char *>(s[i].lang), 3))});
            return v;
        };
        for (uint32_t i = 0; i < t.clip_count; i++) {
            const BLURAY_CLIP_INFO &b = t.clips[i];
            Clip c;
            c.file = "BDMV/STREAM/" + std::string(b.clip_id, strnlen(b.clip_id, 5)) + ".m2ts";
            c.in = int64_t(b.in_time);
            c.out = int64_t(b.out_time);
            c.start = length_;
            c.video = list(b.video_streams, b.video_stream_count);
            c.audio = list(b.audio_streams, b.audio_stream_count);
            c.subs = list(b.pg_streams, b.pg_stream_count);
            length_ += c.length();
            clips_.push_back(std::move(c));
        }
    }

    void name_streams()
    {
        AVFormatContext *f = probe_->fmt();
        for (auto *l : {&clips_[main_].audio, &clips_[main_].subs})
            for (auto &s : *l)
                for (unsigned i = 0; i < f->nb_streams; i++)
                    if (f->streams[i]->id == s.pid && !s.lang.empty())
                        av_dict_set(&f->streams[i]->metadata, "language", s.lang.c_str(), 0);
    }

    bool start_clip(size_t i, int64_t from)
    {
        at_ = i;
        from_ = from;
        fresh_ = true;
        map_.clear();
        now_ = std::make_unique<ClipFile>();
        if (now_->open(bd_, clips_[i].file, false))
            return true;
        KLOGW("bluray", "cannot read %s", clips_[i].file.c_str());
        now_.reset();
        return false;
    }

    // A clip that cannot be opened is skipped: read() finds no clip and goes on.
    void next_clip()
    {
        now_.reset();
        if (++at_ < clips_.size())
            start_clip(at_, clips_[at_].in);
    }

    void jump(int64_t t)
    {
        AVFormatContext *f = now_->fmt();
        for (unsigned i = 0; i < f->nb_streams; i++)
            if (f->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                if (av_seek_frame(f, int(i), t - kPreroll, AVSEEK_FLAG_BACKWARD) < 0)
                    av_seek_frame(f, -1, 0, AVSEEK_FLAG_BYTE); // from the start of the clip
                return;
            }
    }

    // The stream of streams() that this clip's stream continues, or -1. Streams
    // can appear while reading, so each is looked up when first met.
    int match(int index)
    {
        if (auto it = map_.find(index); it != map_.end())
            return it->second;
        const AVStream *s = now_->fmt()->streams[index];
        AVFormatContext *f = probe_->fmt();
        int to = -1;
        for (unsigned i = 0; i < f->nb_streams && to < 0; i++)
            if (f->streams[i]->id == s->id && f->streams[i]->codecpar->codec_id == s->codecpar->codec_id)
                to = int(i);
        return map_[index] = to;
    }

    BLURAY *bd_ = nullptr;
    std::vector<Clip> clips_;
    int64_t length_ = 0;
    size_t main_ = 0; // the longest clip
    std::unique_ptr<ClipFile> probe_, now_;
    size_t at_ = 0;
    int64_t from_ = 0;
    bool fresh_ = false; // no picture read yet from this clip
    std::map<int, int> map_;
};

} // namespace

std::unique_ptr<BlurayFilm> open_bluray(const DiscPath &disc, std::string *why, bool *not_bluray)
{
    auto f = std::make_unique<Film>();
    if (!f->open(disc, why, not_bluray))
        return nullptr;
    return f;
}

} // namespace kestrel
