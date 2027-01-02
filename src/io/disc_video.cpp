// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/disc_video.hpp"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
#include <udfread/udfread.h>
}

#include <algorithm>
#include <cctype>

namespace kestrel {
namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

bool is_video(const std::string &name)
{
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos)
        return false;
    const std::string e = lower(name.substr(dot + 1));
    for (const char *v : {"mkv", "mp4", "m4v", "mov", "ts", "m2ts", "mts", "avi", "webm", "wmv", "mpg", "mpeg", "vob"})
        if (e == v)
            return true;
    return false;
}

class UdfVideo final : public DiscVideo {
public:
    ~UdfVideo() override
    {
        if (io_)
            av_freep(&io_->buffer);
        avio_context_free(&io_);
        if (file_)
            udfread_file_close(file_);
        if (udf_)
            udfread_close(udf_);
    }
    bool open(const std::string &image)
    {
        udf_ = udfread_init();
        if (!udf_ || udfread_open(udf_, image.c_str()) < 0)
            return false;
        int64_t best = 0;
        find("/", 0, best);
        if (name_.empty() || !(file_ = udfread_file_open(udf_, name_.c_str())))
            return false;
        size_ = best;
        constexpr int kBuf = 256 * 1024;
        auto *buf = static_cast<unsigned char *>(av_malloc(kBuf));
        io_ = buf ? avio_alloc_context(buf, kBuf, 0, this, read_cb, nullptr, seek_cb) : nullptr;
        return io_ != nullptr;
    }
    AVIOContext *io() override { return io_; }
    const std::string &name() const override { return name_; }

private:
    void find(const std::string &dir, int depth, int64_t &best)
    {
        UDFDIR *d = udfread_opendir(udf_, dir.c_str());
        if (!d)
            return;
        udfread_dirent e;
        while (udfread_readdir(d, &e)) {
            const std::string n = e.d_name ? e.d_name : "";
            if (n.empty() || n == "." || n == "..")
                continue;
            if (e.d_type == UDF_DT_DIR) {
                if (depth < 3 && lower(n) != "bdmv")
                    find(dir + n + "/", depth + 1, best);
            } else if (is_video(n)) {
                if (UDFFILE *f = udfread_file_open(udf_, (dir + n).c_str())) {
                    if (const int64_t s = udfread_file_size(f); s > best) {
                        best = s;
                        name_ = dir + n;
                    }
                    udfread_file_close(f);
                }
            }
        }
        udfread_closedir(d);
    }
    static int read_cb(void *o, uint8_t *buf, int n)
    {
        const ssize_t got = udfread_file_read(static_cast<UdfVideo *>(o)->file_, buf, size_t(n));
        return got > 0 ? int(got) : got == 0 ? AVERROR_EOF : AVERROR(EIO);
    }
    static int64_t seek_cb(void *o, int64_t off, int whence)
    {
        auto *self = static_cast<UdfVideo *>(o);
        whence &= ~AVSEEK_FORCE;
        if (whence == AVSEEK_SIZE)
            return self->size_;
        const int w = whence == SEEK_CUR ? UDF_SEEK_CUR : whence == SEEK_END ? UDF_SEEK_END : UDF_SEEK_SET;
        const int64_t r = udfread_file_seek(self->file_, off, w);
        return r < 0 ? AVERROR(EIO) : r;
    }

    udfread *udf_ = nullptr;
    UDFFILE *file_ = nullptr;
    AVIOContext *io_ = nullptr;
    std::string name_;
    int64_t size_ = 0;
};

} // namespace

std::unique_ptr<DiscVideo> open_disc_video(const std::string &image)
{
    auto v = std::make_unique<UdfVideo>();
    if (!v->open(image))
        return nullptr;
    return v;
}

} // namespace kestrel
