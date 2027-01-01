// SPDX-License-Identifier: GPL-3.0-or-later
// HDMI capture through any Video4Linux2 device: the HDMI receiver built into
// Rockchip RK3588 boards (Radxa ROCK 5B / 5 ITX, Orange Pi 5 Plus), PCIe and
// USB capture cards with a V4L2 driver. Needs only the kernel's headers.
//
// - Receivers with DV timings (HDMI): the incoming timing is queried and set,
//   and a source-change event (new resolution or rate, cable out) restarts
//   the stream. No signal: waits and tries again.
// - Pixel formats: the best one the device offers (io/v4l2_format.hpp: bit
//   depth first, then chroma resolution). Planar and semi-planar formats are
//   uploaded as they are; YUYV-style 4:2:2 is unpacked on the CPU.
// - Colour: what the driver signals (colorspace, transfer, matrix, range);
//   input.capture_signal overrides it for receivers that do not report HDR.
//   HDR10 mastering levels come from the colorimetry controls when the driver
//   has them, else 1000 nits.
// - Timestamps: the driver's monotonic buffer time feeds the clock lock.
//
// STATUS: built and unit tested here (formats, colour, unpacking); not yet
// run against a real device.
#include "core/log.hpp"
#include "core/realtime.hpp"
#include "gpu/gpu_context.hpp"
#include "io/source.hpp"
#include "io/v4l2_format.hpp"

#include <libplacebo/utils/upload.h>
#include <linux/videodev2.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace kestrel {

namespace {

int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do
        r = ioctl(fd, req, arg);
    while (r < 0 && errno == EINTR);
    return r;
}

double mono_now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// One captured picture, copied out of the driver's buffer.
class V4l2Frame final : public SourceFrame {
public:
    const CaptureFormat *fmt = nullptr;
    int w = 0, h = 0;
    CaptureColor color;
    float max_luma = 1000, min_luma = 0.005f;
    pl_raw_primaries mastered_on{}; // the mastering display's primaries, empty if not known
    std::vector<uint8_t> bytes;        // Direct formats: the planes, one after another
    size_t offset[3] = {}, stride[3] = {};
    std::vector<uint16_t> unpacked[3]; // Packed422 / Packed10 formats
    bool widened = false;              // 3-byte RGB copied as 4-byte pixels (GPUs sample no 24-bit formats)

    bool map(pl_gpu gpu, pl_frame *out) override
    {
        *out = {};
        pl_bit_encoding bits{};
        for (int i = 0; i < fmt->num_planes; i++) {
            const CapturePlane &p = fmt->planes[i];
            pl_plane_data pd{};
            pd.type = PL_FMT_UNORM;
            pd.width = (w + (1 << p.x_shift) - 1) >> p.x_shift;
            pd.height = capture_plane_rows(*fmt, i, h);
            pd.pixel_stride = size_t(widened ? 4 : p.pixel_bytes);
            for (int c = 0; c < p.comps; c++) {
                pd.component_size[c] = p.size[c];
                pd.component_pad[c] = p.pad[c];
                pd.component_map[c] = p.map[c];
            }
            if (fmt->layout != CaptureLayout::Direct) {
                pd.pixels = unpacked[i].data();
                pd.row_stride = size_t(pd.width) * size_t(p.pixel_bytes);
            } else {
                pd.pixels = bytes.data() + offset[i];
                pd.row_stride = stride[i];
            }
            pl_bit_encoding b{};
            pl_plane_data_align(&pd, &b);
            if (i == 0)
                bits = b;
            if (!pl_upload_plane(gpu, &out->planes[i], &tex_[i], &pd))
                return false;
            out->planes[i].shift_x = out->planes[i].shift_y = 0;
            out->planes[i].flipped = false;
        }
        out->num_planes = fmt->num_planes;

        using M = CaptureColor::Matrix;
        using P = CaptureColor::Prim;
        using T = CaptureColor::Trc;
        out->repr.sys = fmt->rgb                  ? PL_COLOR_SYSTEM_RGB
                        : color.matrix == M::BT2020 ? PL_COLOR_SYSTEM_BT_2020_NC
                        : color.matrix == M::BT601  ? PL_COLOR_SYSTEM_BT_601
                                                    : PL_COLOR_SYSTEM_BT_709;
        out->repr.levels = color.full_range ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED;
        out->repr.bits = bits;
        out->color.primaries = color.prim == P::BT2020  ? PL_COLOR_PRIM_BT_2020
                               : color.prim == P::BT601 ? (h == 576 ? PL_COLOR_PRIM_BT_601_625 : PL_COLOR_PRIM_BT_601_525)
                                                        : PL_COLOR_PRIM_BT_709;
        out->color.transfer = color.trc == T::PQ ? PL_COLOR_TRC_PQ : color.trc == T::HLG ? PL_COLOR_TRC_HLG : PL_COLOR_TRC_BT_1886;
        if (color.trc == T::PQ) {
            out->color.hdr.max_luma = max_luma;
            out->color.hdr.min_luma = min_luma;
            out->color.hdr.prim = mastered_on;
        }
        if (!fmt->rgb && (fmt->chroma_x_shift || fmt->chroma_y_shift))
            pl_frame_set_chroma_location(out, PL_CHROMA_LEFT);
        out->crop = {0, 0, float(w), float(h)};
        return true;
    }

    void unmap(pl_gpu gpu, pl_frame *) override
    {
        for (auto &t : tex_)
            pl_tex_destroy(gpu, &t);
    }

private:
    pl_tex tex_[3] = {};
};

class V4l2Source final : public VideoSource {
public:
    V4l2Source(std::string path, std::string signal) : path_(std::move(path)), signal_(std::move(signal)) {}
    ~V4l2Source() override
    {
        stop_ = true;
        if (thread_.joinable())
            thread_.join();
        stop_stream();
        if (fd_ >= 0)
            ::close(fd_);
    }

    bool open() override
    {
        fd_ = ::open(path_.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0) {
            KLOGE("v4l2", "cannot open %s: %s", path_.c_str(), std::strerror(errno));
            return false;
        }
        v4l2_capability cap{};
        if (xioctl(fd_, VIDIOC_QUERYCAP, &cap) < 0) {
            KLOGE("v4l2", "%s is not a V4L2 device", path_.c_str());
            return false;
        }
        const uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
        mplane_ = caps & V4L2_CAP_VIDEO_CAPTURE_MPLANE;
        if (!(caps & (V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_VIDEO_CAPTURE_MPLANE)) || !(caps & V4L2_CAP_STREAMING)) {
            KLOGE("v4l2", "%s (%s) cannot capture video by streaming", path_.c_str(), cap.card);
            return false;
        }
        int index = 0;
        xioctl(fd_, VIDIOC_G_INPUT, &index);
        v4l2_input in{};
        in.index = uint32_t(index);
        if (xioctl(fd_, VIDIOC_ENUMINPUT, &in) == 0)
            dv_ = in.capabilities & V4L2_IN_CAP_DV_TIMINGS;
        v4l2_event_subscription sub{};
        sub.type = V4L2_EVENT_SOURCE_CHANGE;
        xioctl(fd_, VIDIOC_SUBSCRIBE_EVENT, &sub);

        info_.live = true;
        info_.width = 1920;
        info_.height = 1080;
        info_.fps = 60;
        info_.description = std::string(reinterpret_cast<const char *>(cap.card)) + " (" + path_ + ")";
        KLOGI("v4l2", "%s: %s, driver %s%s", path_.c_str(), cap.card, cap.driver, dv_ ? ", HDMI timings" : "");
        thread_ = std::thread([this] { run(); });
        return true;
    }

    SourceInfo info() const override
    {
        std::lock_guard<std::mutex> lk(m_);
        return info_;
    }

    std::unique_ptr<SourceFrame> read(int timeout_ms, bool *eof) override
    {
        *eof = false;
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&] { return !q_.empty(); });
        if (q_.empty())
            return nullptr;
        auto f = std::move(q_.front());
        q_.pop_front();
        f->index = next_index_++;
        return f;
    }

private:
    struct Mapped {
        void *ptr[VIDEO_MAX_PLANES] = {};
        size_t len[VIDEO_MAX_PLANES] = {};
    };

    uint32_t buf_type() const { return mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE; }

    void run()
    {
        make_thread_realtime(RtRole::Capture);
        while (!stop_) {
            if (!streaming_ && !start_stream()) {
                wait_for_event(500);
                continue;
            }
            pollfd p{fd_, POLLIN | POLLPRI, 0};
            if (poll(&p, 1, 200) <= 0)
                continue;
            if (p.revents & POLLPRI) {
                if (drain_events()) {
                    KLOGI("v4l2", "input changed");
                    stop_stream();
                    continue;
                }
            }
            if (p.revents & POLLIN)
                dequeue();
            if (p.revents & (POLLERR | POLLHUP)) {
                stop_stream();
                wait_for_event(200);
            }
        }
    }

    // True when a source change was among the events.
    bool drain_events()
    {
        bool changed = false;
        v4l2_event ev{};
        while (xioctl(fd_, VIDIOC_DQEVENT, &ev) == 0)
            changed |= ev.type == V4L2_EVENT_SOURCE_CHANGE;
        return changed;
    }

    void wait_for_event(int ms)
    {
        pollfd p{fd_, POLLPRI, 0};
        if (poll(&p, 1, ms) > 0 && (p.revents & POLLPRI))
            drain_events();
    }

    std::vector<uint32_t> offered_formats()
    {
        std::vector<uint32_t> v;
        v4l2_fmtdesc d{};
        d.type = buf_type();
        for (d.index = 0; xioctl(fd_, VIDIOC_ENUM_FMT, &d) == 0; d.index++)
            v.push_back(d.pixelformat);
        return v;
    }

    bool start_stream()
    {
        double fps = 0;
        int tw = 0, th = 0;
        if (dv_) {
            v4l2_dv_timings t{};
            if (xioctl(fd_, VIDIOC_QUERY_DV_TIMINGS, &t) < 0) {
                if (!no_signal_logged_)
                    KLOGI("v4l2", "no signal on %s (%s)", path_.c_str(), std::strerror(errno));
                no_signal_logged_ = true;
                return false;
            }
            xioctl(fd_, VIDIOC_S_DV_TIMINGS, &t); // EBUSY while streaming elsewhere: keep going
            const v4l2_bt_timings &bt = t.bt;
            const double tot_w = double(bt.width + bt.hfrontporch + bt.hsync + bt.hbackporch);
            double tot_h = double(bt.height + bt.vfrontporch + bt.vsync + bt.vbackporch);
            if (bt.interlaced)
                tot_h += double(bt.il_vfrontporch + bt.il_vsync + bt.il_vbackporch);
            if (tot_w > 0 && tot_h > 0)
                fps = double(bt.pixelclock) / (tot_w * tot_h) * (bt.interlaced ? 2 : 1);
            tw = int(bt.width);
            th = int(bt.height);
            if (bt.interlaced && !interlace_warned_) {
                KLOGW("v4l2", "interlaced input: fields are shown as they arrive (no deinterlacing yet)");
                interlace_warned_ = true;
            }
        }

        // Format: the best one offered, at the incoming size.
        const auto offered = offered_formats();
        const CaptureFormat *want = pick_capture_format(offered);
        v4l2_format f{};
        f.type = buf_type();
        if (xioctl(fd_, VIDIOC_G_FMT, &f) < 0) {
            KLOGE("v4l2", "cannot read the format: %s", std::strerror(errno));
            return false;
        }
        uint32_t cur = mplane_ ? f.fmt.pix_mp.pixelformat : f.fmt.pix.pixelformat;
        if (want && (want->fourcc != cur || tw)) {
            if (mplane_) {
                f.fmt.pix_mp.pixelformat = want->fourcc;
                if (tw) { f.fmt.pix_mp.width = uint32_t(tw); f.fmt.pix_mp.height = uint32_t(th); }
            } else {
                f.fmt.pix.pixelformat = want->fourcc;
                if (tw) { f.fmt.pix.width = uint32_t(tw); f.fmt.pix.height = uint32_t(th); }
            }
            xioctl(fd_, VIDIOC_S_FMT, &f); // the driver adjusts to what it can do
            f = {};
            f.type = buf_type();
            xioctl(fd_, VIDIOC_G_FMT, &f);
        }
        cur = mplane_ ? f.fmt.pix_mp.pixelformat : f.fmt.pix.pixelformat;
        fmt_ = find_capture_format(cur);
        if (!fmt_) {
            if (!format_logged_) {
                std::string list;
                for (uint32_t o : offered)
                    list += (list.empty() ? "" : ", ") + fourcc_name(o);
                KLOGE("v4l2", "%s delivers %s, which Kestrel cannot take (offered: %s)", path_.c_str(),
                      fourcc_name(cur).c_str(), list.empty() ? "none" : list.c_str());
                format_logged_ = true;
            }
            return false;
        }

        uint32_t cs, xfer, enc, quant;
        if (mplane_) {
            const auto &p = f.fmt.pix_mp;
            w_ = int(p.width), h_ = int(p.height);
            mem_planes_ = p.num_planes;
            for (int i = 0; i < p.num_planes && i < 3; i++)
                mem_stride_[i] = p.plane_fmt[i].bytesperline;
            cs = p.colorspace, xfer = p.xfer_func, enc = p.ycbcr_enc, quant = p.quantization;
        } else {
            const auto &p = f.fmt.pix;
            w_ = int(p.width), h_ = int(p.height);
            mem_planes_ = 1;
            mem_stride_[0] = p.bytesperline;
            cs = p.colorspace, xfer = p.xfer_func, enc = p.ycbcr_enc, quant = p.quantization;
        }
        if (fmt_->separate_planes && mem_planes_ != fmt_->num_planes) {
            KLOGE("v4l2", "%s: %d memory planes for %s", path_.c_str(), mem_planes_, fmt_->name);
            return false;
        }
        if (fmt_->separate_planes && !mplane_) {
            KLOGE("v4l2", "%s: %s needs the multi-planar API", path_.c_str(), fmt_->name);
            return false;
        }
        // Some drivers leave the row length to us.
        const uint32_t min_stride = fmt_->layout == CaptureLayout::Packed422 ? uint32_t(w_ * 2 * fmt_->packed_bytes)
                                    : fmt_->layout == CaptureLayout::Packed10 ? uint32_t((w_ * 10 + 7) / 8)
                                                                              : uint32_t(w_ * fmt_->planes[0].pixel_bytes);
        if (mem_stride_[0] < min_stride)
            mem_stride_[0] = min_stride;
        color_ = capture_color(cs, xfer, enc, quant, fmt_->rgb, h_, signal_);
        read_hdr_levels();

        if (!dv_) {
            v4l2_streamparm parm{};
            parm.type = buf_type();
            if (xioctl(fd_, VIDIOC_G_PARM, &parm) == 0 && parm.parm.capture.timeperframe.numerator)
                fps = double(parm.parm.capture.timeperframe.denominator) / parm.parm.capture.timeperframe.numerator;
        }
        if (fps <= 0)
            fps = 60;

        if (!map_buffers())
            return false;
        int type = int(buf_type());
        if (xioctl(fd_, VIDIOC_STREAMON, &type) < 0) {
            KLOGE("v4l2", "cannot start capture: %s", std::strerror(errno));
            unmap_buffers();
            return false;
        }
        streaming_ = true;
        no_signal_logged_ = false;
        format_logged_ = false;
        {
            std::lock_guard<std::mutex> lk(m_);
            info_.width = w_;
            info_.height = h_;
            info_.fps = fps;
            info_.hdr = color_.trc != CaptureColor::Trc::SDR;
        }
        const char *sub = fmt_->rgb ? "RGB" : fmt_->chroma_y_shift ? "4:2:0" : fmt_->chroma_x_shift ? "4:2:2" : "4:4:4";
        KLOGI("v4l2", "input %dx%d @ %.3f, %s (%d-bit %s), %s, %s range%s", w_, h_, fps, fmt_->name, fmt_->depth, sub,
              capture_color_name(color_), color_.full_range ? "full" : "limited",
              color_.from_driver ? "" : " (set by input.capture_signal)");
        if (color_.trc != CaptureColor::Trc::SDR && fmt_->depth < 10)
            KLOGW("v4l2", "HDR arrives with %d bits: gradients may band (the device offers nothing deeper)", fmt_->depth);
        return true;
    }

    // HDR10 levels from the colorimetry controls, when the driver has them.
    void read_hdr_levels()
    {
        max_luma_ = 1000;
        min_luma_ = 0.005f;
        mastered_on_ = {};
        if (color_.trc != CaptureColor::Trc::PQ)
            return;
        v4l2_ctrl_hdr10_mastering_display md{};
        v4l2_ext_control c{};
        c.id = V4L2_CID_COLORIMETRY_HDR10_MASTERING_DISPLAY;
        c.size = sizeof(md);
        c.ptr = &md;
        v4l2_ext_controls cs{};
        cs.which = V4L2_CTRL_WHICH_CUR_VAL;
        cs.count = 1;
        cs.controls = &c;
        if (xioctl(fd_, VIDIOC_G_EXT_CTRLS, &cs) == 0 && md.max_display_mastering_luminance > 0) {
            max_luma_ = float(md.max_display_mastering_luminance) * 1e-4f; // 0.0001 cd/m² units
            min_luma_ = float(md.min_display_mastering_luminance) * 1e-4f;
            auto xy = [](uint16_t x, uint16_t y) { return pl_cie_xy{x * 2e-5f, y * 2e-5f}; }; // 0.00002 units
            const pl_cie_xy points[3] = {xy(md.display_primaries_x[0], md.display_primaries_y[0]),
                                         xy(md.display_primaries_x[1], md.display_primaries_y[1]),
                                         xy(md.display_primaries_x[2], md.display_primaries_y[2])};
            mastered_on_ = mastering_primaries(points, xy(md.white_point_x, md.white_point_y));
            KLOGI("v4l2", "mastering display %.0f / %.4f nits", max_luma_, min_luma_);
        }
    }

    bool map_buffers()
    {
        v4l2_requestbuffers rb{};
        rb.count = 4;
        rb.type = buf_type();
        rb.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd_, VIDIOC_REQBUFS, &rb) < 0 || rb.count < 2) {
            KLOGE("v4l2", "cannot get capture buffers: %s", std::strerror(errno));
            return false;
        }
        bufs_.resize(rb.count);
        for (uint32_t i = 0; i < rb.count; i++) {
            v4l2_plane planes[VIDEO_MAX_PLANES]{};
            v4l2_buffer b{};
            b.type = rb.type;
            b.memory = V4L2_MEMORY_MMAP;
            b.index = i;
            if (mplane_) {
                b.m.planes = planes;
                b.length = VIDEO_MAX_PLANES;
            }
            if (xioctl(fd_, VIDIOC_QUERYBUF, &b) < 0)
                return unmap_buffers(), false;
            const int n = mplane_ ? int(b.length) : 1;
            for (int p = 0; p < n; p++) {
                const size_t len = mplane_ ? planes[p].length : b.length;
                const off_t off = mplane_ ? off_t(planes[p].m.mem_offset) : off_t(b.m.offset);
                void *ptr = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, off);
                if (ptr == MAP_FAILED) {
                    KLOGE("v4l2", "mmap failed: %s", std::strerror(errno));
                    return unmap_buffers(), false;
                }
                bufs_[i].ptr[p] = ptr;
                bufs_[i].len[p] = len;
            }
            if (xioctl(fd_, VIDIOC_QBUF, &b) < 0)
                return unmap_buffers(), false;
        }
        return true;
    }

    void unmap_buffers()
    {
        for (auto &m : bufs_)
            for (int p = 0; p < VIDEO_MAX_PLANES; p++)
                if (m.ptr[p])
                    munmap(m.ptr[p], m.len[p]);
        bufs_.clear();
        if (fd_ >= 0) {
            v4l2_requestbuffers rb{};
            rb.type = buf_type();
            rb.memory = V4L2_MEMORY_MMAP;
            xioctl(fd_, VIDIOC_REQBUFS, &rb); // count 0: free them
        }
    }

    void stop_stream()
    {
        if (streaming_) {
            int type = int(buf_type());
            xioctl(fd_, VIDIOC_STREAMOFF, &type);
            streaming_ = false;
        }
        if (!bufs_.empty())
            unmap_buffers();
    }

    void dequeue()
    {
        v4l2_plane planes[VIDEO_MAX_PLANES]{};
        v4l2_buffer b{};
        b.type = buf_type();
        b.memory = V4L2_MEMORY_MMAP;
        if (mplane_) {
            b.m.planes = planes;
            b.length = VIDEO_MAX_PLANES;
        }
        if (xioctl(fd_, VIDIOC_DQBUF, &b) < 0) {
            if (errno != EAGAIN) {
                KLOGW("v4l2", "capture stopped: %s", std::strerror(errno));
                stop_stream();
            }
            return;
        }
        if (b.index < bufs_.size() && !(b.flags & V4L2_BUF_FLAG_ERROR)) {
            const double arrived = mono_now();
            auto f = make_frame(bufs_[b.index], mplane_ ? planes : nullptr);
            if (!f) {
                xioctl(fd_, VIDIOC_QBUF, &b);
                return;
            }
            f->pts = (b.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC
                         ? double(b.timestamp.tv_sec) + double(b.timestamp.tv_usec) * 1e-6
                         : mono_now();
            f->arrived = arrived;
            f->ready = mono_now();
            std::lock_guard<std::mutex> lk(m_);
            if (q_.size() >= 8) {
                q_.pop_front(); // the engine fell behind: keep the newest pictures
                dropped_++;
            }
            q_.push_back(std::move(f));
            cv_.notify_one();
        }
        xioctl(fd_, VIDIOC_QBUF, &b);
    }

    std::unique_ptr<V4l2Frame> make_frame(const Mapped &m, const v4l2_plane *planes)
    {
        auto f = std::make_unique<V4l2Frame>();
        f->fmt = fmt_;
        f->w = w_;
        f->h = h_;
        f->color = color_;
        f->hdr = color_.trc != CaptureColor::Trc::SDR;
        f->max_luma = max_luma_;
        f->min_luma = min_luma_;
        f->mastered_on = mastered_on_;
        auto data = [&](int p) {
            const size_t off = planes ? planes[p].data_offset : 0;
            return static_cast<const uint8_t *>(m.ptr[p]) + off;
        };
        // A buffer shorter than the format says (driver bug, mid-change): skip it.
        auto fits = [&](int p, size_t need) { return (planes ? planes[p].data_offset : 0) + need <= m.len[p]; };
        if (fmt_->layout == CaptureLayout::Packed422) {
            if (!fits(0, size_t(mem_stride_[0]) * size_t(h_ - 1) + size_t(w_) * 2 * fmt_->packed_bytes))
                return nullptr;
            repack_packed422(*fmt_, data(0), w_, h_, mem_stride_[0], f->unpacked);
            return f;
        }
        if (fmt_->layout == CaptureLayout::Packed10) {
            size_t need = 0;
            for (int i = 0; i < fmt_->num_planes; i++)
                need += packed10_source_stride(*fmt_, i, mem_stride_[0]) * size_t(capture_plane_rows(*fmt_, i, h_));
            if (!fits(0, need))
                return nullptr;
            repack_packed10(*fmt_, data(0), w_, h_, mem_stride_[0], f->unpacked);
            return f;
        }
        if (fmt_->num_planes == 1 && fmt_->planes[0].pixel_bytes == 3) {
            const uint8_t *src = data(0);
            const size_t need = size_t(mem_stride_[0]) * size_t(h_ - 1) + size_t(w_) * 3;
            if (!fits(0, need))
                return nullptr;
            f->widened = true;
            f->stride[0] = size_t(w_) * 4;
            f->bytes.resize(f->stride[0] * size_t(h_));
            for (int y = 0; y < h_; y++) {
                const uint8_t *r = src + size_t(y) * mem_stride_[0];
                uint8_t *d = f->bytes.data() + size_t(y) * f->stride[0];
                for (int x = 0; x < w_; x++, r += 3, d += 4) {
                    d[0] = r[0];
                    d[1] = r[1];
                    d[2] = r[2];
                    d[3] = 0;
                }
            }
            return f;
        }
        // Where each plane starts: its own buffer ("M" formats), or one after
        // another in a single buffer.
        size_t total = 0;
        for (int i = 0; i < fmt_->num_planes; i++) {
            const size_t s = fmt_->separate_planes ? mem_stride_[i] : capture_plane_stride(*fmt_, i, mem_stride_[0]);
            f->stride[i] = s;
            f->offset[i] = total;
            total += s * size_t(capture_plane_rows(*fmt_, i, h_));
        }
        f->bytes.resize(total);
        for (int i = 0; i < fmt_->num_planes; i++) {
            const size_t n = f->stride[i] * size_t(capture_plane_rows(*fmt_, i, h_));
            const uint8_t *src = fmt_->separate_planes ? data(i) : data(0) + f->offset[i];
            const size_t avail = fmt_->separate_planes ? m.len[i] : m.len[0];
            const size_t start = size_t(src - static_cast<const uint8_t *>(m.ptr[fmt_->separate_planes ? i : 0]));
            std::memcpy(f->bytes.data() + f->offset[i], src, start < avail ? std::min(n, avail - start) : 0);
        }
        return f;
    }

    std::string path_, signal_;
    int fd_ = -1;
    bool mplane_ = false, dv_ = false;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    // Capture thread only.
    bool streaming_ = false, no_signal_logged_ = false, format_logged_ = false, interlace_warned_ = false;
    const CaptureFormat *fmt_ = nullptr;
    int w_ = 0, h_ = 0, mem_planes_ = 1;
    uint32_t mem_stride_[3] = {};
    CaptureColor color_;
    float max_luma_ = 1000, min_luma_ = 0.005f;
    pl_raw_primaries mastered_on_{};
    std::vector<Mapped> bufs_;
    // Shared with the engine.
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::unique_ptr<V4l2Frame>> q_;
    SourceInfo info_;
    int64_t next_index_ = 0;
    int64_t dropped_ = 0;
};

} // namespace

std::vector<CapturePort> list_v4l2_ports()
{
    std::vector<CapturePort> out;
    for (int n = 0; n < 64; n++) {
        const std::string path = "/dev/video" + std::to_string(n);
        if (access(path.c_str(), F_OK) != 0)
            continue;
        CapturePort p;
        p.id = "v4l2:" + path;
        p.kind = "v4l2";
        p.device = path;
        const int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            p.hw_name = std::string("cannot open: ") + std::strerror(errno);
            out.push_back(p);
            continue;
        }
        v4l2_capability cap{};
        if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) {
            ::close(fd);
            continue;
        }
        const uint32_t c = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
        // Capture only: decoders/encoders (memory to memory) and metadata nodes are not inputs.
        const bool capture = c & (V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_VIDEO_CAPTURE_MPLANE);
        const bool m2m = c & (V4L2_CAP_VIDEO_M2M | V4L2_CAP_VIDEO_M2M_MPLANE | V4L2_CAP_VIDEO_OUTPUT |
                              V4L2_CAP_VIDEO_OUTPUT_MPLANE);
        if (!capture || m2m) {
            ::close(fd);
            continue;
        }
        p.hw_name = reinterpret_cast<const char *>(cap.card);
        v4l2_input in{};
        if (xioctl(fd, VIDIOC_G_INPUT, &in.index) == 0 && xioctl(fd, VIDIOC_ENUMINPUT, &in) == 0 &&
            (in.capabilities & V4L2_IN_CAP_DV_TIMINGS)) {
            v4l2_dv_timings t{};
            if (xioctl(fd, VIDIOC_QUERY_DV_TIMINGS, &t) == 0) {
                const v4l2_bt_timings &bt = t.bt;
                const double tw = double(bt.width + bt.hfrontporch + bt.hsync + bt.hbackporch);
                const double th = double(bt.height + bt.vfrontporch + bt.vsync + bt.vbackporch);
                char f[64];
                std::snprintf(f, sizeof f, "%ux%u %.3f", bt.width, bt.height,
                              tw > 0 && th > 0 ? double(bt.pixelclock) / (tw * th) : 0.0);
                p.signal = 1;
                p.format = f;
            } else if (errno == ENOLINK || errno == ENOLCK || errno == ERANGE) {
                p.signal = 0; // no link / not locked / out of range
            }
        }
        ::close(fd);
        out.push_back(p);
    }
    return out;
}

std::unique_ptr<VideoSource> make_v4l2_source(const std::string &device, const std::string &signal)
{
    return std::make_unique<V4l2Source>(device, signal);
}

} // namespace kestrel
