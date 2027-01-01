// SPDX-License-Identifier: GPL-3.0-or-later
// Blackmagic DeckLink capture (HDMI in), built with -DKESTREL_WITH_DECKLINK=ON
// against the Desktop Video SDK (12.x or later; DECKLINK_SDK_DIR = its Linux/include).
//
// STATUS: written against the SDK documentation, not yet compiled or run here
// (the SDK cannot be downloaded in the build environment). Expect small fixes
// on the first build with the real SDK.
//
// - Input format detection: the card follows the source's resolution / rate and
//   switches between YUV 4:2:2 10-bit and RGB 4:4:4 12-bit.
// - HDR10 metadata (EOTF, mastering luminance and primaries) comes from the frame metadata.
// - Hardware reference timestamps feed the engine's clock lock.
// - Frames go to the GPU as the card packs them and are taken apart there
//   (gpu/capture_upload.hpp); on the CPU only when the GPU can't.
#include "core/log.hpp"
#include "core/realtime.hpp"
#include "gpu/capture_upload.hpp"
#include "gpu/gpu_context.hpp"
#include "io/source.hpp"

#include <DeckLinkAPI.h>
#include <libplacebo/utils/upload.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace kestrel {

namespace {

// The mastering display's primaries, when the source sends them.
pl_raw_primaries read_primaries(IDeckLinkVideoFrameMetadataExtensions &meta)
{
    auto xy = [&](BMDDeckLinkFrameMetadataID x, BMDDeckLinkFrameMetadataID y) {
        double a = 0, b = 0;
        if (meta.GetFloat(x, &a) != S_OK || meta.GetFloat(y, &b) != S_OK)
            return pl_cie_xy{};
        return pl_cie_xy{float(a), float(b)};
    };
    const pl_cie_xy points[3] = {
        xy(bmdDeckLinkFrameMetadataHDRDisplayPrimariesRedX, bmdDeckLinkFrameMetadataHDRDisplayPrimariesRedY),
        xy(bmdDeckLinkFrameMetadataHDRDisplayPrimariesGreenX, bmdDeckLinkFrameMetadataHDRDisplayPrimariesGreenY),
        xy(bmdDeckLinkFrameMetadataHDRDisplayPrimariesBlueX, bmdDeckLinkFrameMetadataHDRDisplayPrimariesBlueY)};
    return mastering_primaries(points, xy(bmdDeckLinkFrameMetadataHDRWhitePointX, bmdDeckLinkFrameMetadataHDRWhitePointY));
}

struct CapturedFrame {
    double arrived = -1, ready = -1; // SourceFrame's
    int w = 0, h = 0;
    bool rgb = false;          // true: 12-bit RGB 4:4:4, false: 10-bit YCbCr 4:2:2
    bool hdr = false;          // PQ transfer signalled
    BMDColorspace space = bmdColorspaceRec709; // matrix and primaries
    float max_luma = 1000, min_luma = 0.005f;
    pl_raw_primaries mastered_on{}; // HDR: the mastering display's primaries, empty if not sent
    double pts = 0;            // seconds (hardware reference clock)
    RawFrame raw;                       // as the card packed it
    std::vector<uint16_t> planes[3];    // or unpacked on the CPU
};

// What frames and their source share; frames may be dropped after the source
// has let go of the GPU.
struct Uploads {
    CaptureUpload gpu;
    // The GPU can't (or KESTREL_CPU_UNPACK is set, to compare): unpack on arrival.
    std::atomic<bool> on_cpu{std::getenv("KESTREL_CPU_UNPACK") != nullptr};
};

void unpack_on_cpu(const uint8_t *src, size_t stride, CapturedFrame &f)
{
    if (f.rgb)
        unpack_r12l(src, f.w, f.h, stride, f.planes);
    else
        unpack_v210(src, f.w, f.h, stride, f.planes);
}

class DeckLinkFrame final : public SourceFrame {
public:
    DeckLinkFrame(std::unique_ptr<CapturedFrame> f, std::shared_ptr<Uploads> up) : f_(std::move(f)), up_(std::move(up)) {}
    ~DeckLinkFrame() override { up_->gpu.give(f_->raw); }
    bool map(pl_gpu gpu, pl_frame *out) override
    {
        *out = {};
        if (f_->planes[0].empty()) {
            if (up_->gpu.run(gpu, f_->raw, out)) {
                describe(out);
                return true;
            }
            *out = {};
            if (!up_->on_cpu.exchange(true))
                KLOGW("decklink", "this GPU cannot unpack captured frames: unpacking on the CPU");
            unpack_on_cpu(f_->raw.data(), f_->raw.stride, *f_);
        }
        const int cw = f_->rgb ? f_->w : f_->w / 2;
        for (int i = 0; i < 3; i++) {
            pl_plane_data pd{};
            pd.type = PL_FMT_UNORM;
            pd.width = i == 0 ? f_->w : cw;
            pd.height = f_->h;
            pd.pixel_stride = 2;
            pd.component_size[0] = 16;
            pd.component_map[0] = f_->rgb ? i : i; // R,G,B or Y,Cb,Cr
            pd.pixels = f_->planes[i].data();
            if (!pl_upload_plane(gpu, &out->planes[i], &tex_[i], &pd))
                return false;
        }
        out->num_planes = 3;
        describe(out);
        return true;
    }
    // Colour, crop and siting: the same however the planes were made.
    void describe(pl_frame *out) const
    {
        const bool wide = f_->space == bmdColorspaceRec2020;
        if (f_->rgb) {
            out->repr = pl_color_repr_rgb;
        } else {
            out->repr.sys = wide                              ? PL_COLOR_SYSTEM_BT_2020_NC
                            : f_->space == bmdColorspaceRec601 ? PL_COLOR_SYSTEM_BT_601
                                                               : PL_COLOR_SYSTEM_BT_709;
            out->repr.levels = PL_COLOR_LEVELS_LIMITED;
            pl_frame_set_chroma_location(out, PL_CHROMA_LEFT);
        }
        out->color.primaries = wide ? PL_COLOR_PRIM_BT_2020 : PL_COLOR_PRIM_BT_709;
        out->color.transfer = f_->hdr ? PL_COLOR_TRC_PQ : PL_COLOR_TRC_BT_1886;
        if (f_->hdr) { // SDR: libplacebo's own white and black, as for files
            out->color.hdr.max_luma = f_->max_luma;
            out->color.hdr.min_luma = f_->min_luma;
            out->color.hdr.prim = f_->mastered_on;
        }
        out->crop = {0, 0, float(f_->w), float(f_->h)};
    }
    void unmap(pl_gpu gpu, pl_frame *) override
    {
        for (auto &t : tex_)
            pl_tex_destroy(gpu, &t);
    }

private:
    std::unique_ptr<CapturedFrame> f_;
    std::shared_ptr<Uploads> up_;
    pl_tex tex_[3] = {};
};

// What the driver knows of the card itself; what it does not report stays unset.
void read_hardware(IDeckLinkStatus *st, CaptureStats *out)
{
    int64_t v = 0;
    if (st->GetInt(bmdDeckLinkStatusDeviceTemperature, &v) == S_OK)
        out->temp_c = int(v);
    if (st->GetInt(bmdDeckLinkStatusPCIExpressLinkSpeed, &v) == S_OK)
        out->pcie_gen = int(v);
    if (st->GetInt(bmdDeckLinkStatusPCIExpressLinkWidth, &v) == S_OK)
        out->pcie_lanes = int(v);
}

class DeckLinkSource final : public VideoSource, public IDeckLinkInputCallback {
public:
    explicit DeckLinkSource(int index) : index_(index) {}
    ~DeckLinkSource() override
    {
        {
            std::lock_guard<std::mutex> lk(m_);
            quit_ = true;
        }
        poll_cv_.notify_all();
        if (poll_.joinable())
            poll_.join();
        if (input_) {
            input_->StopStreams();
            input_->DisableVideoInput();
            input_->SetCallback(nullptr);
            input_->Release();
        }
        if (config_)
            config_->Release();
        if (card_)
            card_->Release();
    }

    bool open() override
    {
        IDeckLinkIterator *it = CreateDeckLinkIteratorInstance();
        if (!it) {
            KLOGE("decklink", "Desktop Video driver not installed");
            return false;
        }
        IDeckLink *d = nullptr;
        for (int i = 0; it->Next(&d) == S_OK; i++) {
            if (i == index_) { card_ = d; break; }
            d->Release();
        }
        it->Release();
        if (!card_ || card_->QueryInterface(IID_IDeckLinkInput, (void **)&input_) != S_OK) {
            KLOGE("decklink", "no DeckLink input %d", index_);
            return false;
        }
        select_hdmi();
        info_.live = true;
        info_.width = 3840;
        info_.height = 2160;
        info_.fps = 24000.0 / 1001;
        info_.provisional = true;
        info_.description = "DeckLink input " + std::to_string(index_);
        meter_.format(info_.fps, steady_s());
        const char *name = nullptr;
        if (card_->GetDisplayName(&name) == S_OK && name) {
            name_ = name;
            free(const_cast<char *>(name));
        }
        input_->SetCallback(this);
        // Start with 2160p23.98 YUV; format detection switches to whatever arrives.
        if (input_->EnableVideoInput(mode_, format_, bmdVideoInputEnableFormatDetection) != S_OK ||
            input_->StartStreams() != S_OK) {
            KLOGE("decklink", "cannot start capture");
            return false;
        }
        poll_ = std::thread([this] { poll_card(); });
        return true;
    }

    SourceInfo info() const override
    {
        std::lock_guard<std::mutex> lk(m_);
        return info_;
    }

    bool capture_stats(CaptureStats *out) const override
    {
        std::lock_guard<std::mutex> lk(m_);
        meter_.read(*out, steady_s());
        out->card = name_;
        if (detected_ || !info_.provisional) {
            out->width = info_.width;
            out->height = info_.height;
            out->format = std::string(format_name(captured_)) + (space_ == bmdColorspaceRec2020  ? " BT.2020"
                                                                 : space_ == bmdColorspaceRec601 ? " BT.601"
                                                                                                 : " BT.709");
        } else {
            out->fps = 0; // nothing seen yet
        }
        out->temp_c = temp_c_;
        out->pcie_gen = pcie_gen_;
        out->pcie_lanes = pcie_lanes_;
        out->problem = problem_;
        return true;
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
        const double pts = f->pts;
        const bool hdr = f->hdr;
        const double arrived = f->arrived, ready = f->ready;
        auto out = std::make_unique<DeckLinkFrame>(std::move(f), up_);
        out->index = next_index_++;
        out->pts = pts;
        out->hdr = hdr;
        out->arrived = arrived;
        out->ready = ready;
        return out;
    }

    void release_gpu(pl_gpu gpu) override
    {
        up_->gpu.close(gpu, [&] {
            std::lock_guard<std::mutex> lk(m_);
            for (auto &f : q_)
                up_->gpu.give(f->raw);
            q_.clear();
        });
    }

    // ---- IDeckLinkInputCallback -----------------------------------------------------
    HRESULT VideoInputFormatChanged(BMDVideoInputFormatChangedEvents, IDeckLinkDisplayMode *mode,
                                    BMDDetectedVideoInputFormatFlags flags) override
    {
        const BMDPixelFormat pf = (flags & bmdDetectedVideoInputRGB444) ? bmdFormat12BitRGBLE : bmdFormat10BitYUV;
        // The card can report a change that changes nothing here (seen: a Fire
        // TV at 2160p23.98, again after every restart). Restarting for it
        // brings the next report, one frame each: 8 frames a second instead of 24.
        const bool same = mode->GetDisplayMode() == mode_ && pf == format_;
        if (!same) {
            input_->PauseStreams();
            const HRESULT r = input_->EnableVideoInput(mode->GetDisplayMode(), pf, bmdVideoInputEnableFormatDetection);
            input_->FlushStreams();
            input_->StartStreams();
            if (r != S_OK) {
                KLOGW("decklink", "the card cannot capture %ldx%ld as %s (0x%x)", long(mode->GetWidth()),
                      long(mode->GetHeight()), format_name(pf), unsigned(r));
                mode_ = bmdModeUnknown; // whatever is reported next is tried
                char why[160];
                std::snprintf(why, sizeof why,
                              "The card cannot capture %ldx%ld as %s. Set the source to another resolution or rate.",
                              long(mode->GetWidth()), long(mode->GetHeight()), format_name(pf));
                std::lock_guard<std::mutex> lk(m_);
                problem_ = why;
                refused_ = true;
                return S_OK;
            }
            mode_ = mode->GetDisplayMode();
            format_ = pf;
        } else if (reported_) {
            return S_OK;
        }
        reported_ = true;
        BMDTimeValue dur;
        BMDTimeScale scale;
        mode->GetFrameRate(&dur, &scale);
        std::lock_guard<std::mutex> lk(m_);
        info_.width = int(mode->GetWidth());
        info_.height = int(mode->GetHeight());
        info_.fps = double(scale) / double(dur);
        captured_ = pf;
        detected_ = true;
        refused_ = false;
        problem_.clear();
        meter_.format(info_.fps, steady_s());
        KLOGI("decklink", "input %dx%d @ %.3f, %s", info_.width, info_.height, info_.fps, format_name(pf));
        return S_OK;
    }

    HRESULT VideoInputFrameArrived(IDeckLinkVideoInputFrame *frame, IDeckLinkAudioInputPacket *) override
    {
        // The driver's callback thread: raised once (the card drops frames if
        // the callback runs late).
        static thread_local bool raised = (make_thread_realtime(RtRole::Capture), true);
        (void)raised;
        if (!frame || (frame->GetFlags() & bmdFrameHasNoInputSource))
            return S_OK;
        auto f = std::make_unique<CapturedFrame>();
        f->w = int(frame->GetWidth());
        f->h = int(frame->GetHeight());
        f->rgb = frame->GetPixelFormat() == bmdFormat12BitRGBLE;

        const double arrived = steady_s();
        f->arrived = arrived;
        BMDTimeValue t = 0, dur = 0;
        const bool stamped = frame->GetHardwareReferenceTimestamp(1000000, &t, &dur) == S_OK;
        if (stamped)
            f->pts = double(t) / 1e6;

        IDeckLinkVideoFrameMetadataExtensions *meta = nullptr;
        if (frame->QueryInterface(IID_IDeckLinkVideoFrameMetadataExtensions, (void **)&meta) == S_OK) {
            int64_t eotf = 0;
            double v = 0;
            if (meta->GetInt(bmdDeckLinkFrameMetadataHDRElectroOpticalTransferFunc, &eotf) == S_OK)
                f->hdr = eotf == 2; // SMPTE ST 2084
            if (meta->GetFloat(bmdDeckLinkFrameMetadataHDRMaxDisplayMasteringLuminance, &v) == S_OK && v > 0)
                f->max_luma = float(v);
            if (meta->GetFloat(bmdDeckLinkFrameMetadataHDRMinDisplayMasteringLuminance, &v) == S_OK)
                f->min_luma = float(v);
            if (f->hdr)
                f->mastered_on = read_primaries(*meta);
            // SDR is BT.709 at any size unless the source says otherwise: 4K
            // alone does not make it wide colour.
            int64_t cs = 0;
            if (meta->GetInt(bmdDeckLinkFrameMetadataColorspace, &cs) == S_OK &&
                (cs == bmdColorspaceRec601 || cs == bmdColorspaceRec2020))
                f->space = BMDColorspace(cs);
            meta->Release();
        }
        if (f->hdr)
            f->space = bmdColorspaceRec2020; // HDR10 is always BT.2020

        void *bytes = nullptr;
#if BLACKMAGIC_DECKLINK_API_VERSION >= 0x0e030000
        IDeckLinkVideoBuffer *buf = nullptr;
        if (frame->QueryInterface(IID_IDeckLinkVideoBuffer, (void **)&buf) != S_OK)
            return S_OK;
        buf->StartAccess(bmdBufferAccessRead);
        buf->GetBytes(&bytes);
#else
        frame->GetBytes(&bytes);
#endif
        const long stride = frame->GetRowBytes();
        const auto *src = static_cast<const uint8_t *>(bytes);
        if (up_->on_cpu) {
            unpack_on_cpu(src, size_t(stride), *f);
        } else {
            f->raw.layout = f->rgb ? RawLayout::R12L : RawLayout::V210;
            f->raw.w = f->w;
            f->raw.h = f->h;
            f->raw.stride = size_t(stride);
            up_->gpu.take(f->raw);
            std::memcpy(f->raw.data(), src, f->raw.bytes());
        }
#if BLACKMAGIC_DECKLINK_API_VERSION >= 0x0e030000
        buf->EndAccess(bmdBufferAccessRead);
        buf->Release();
#endif
        f->ready = steady_s();
        std::lock_guard<std::mutex> lk(m_);
        info_.hdr = f->hdr;
        space_ = f->space;
        info_.provisional = false; // what is captured is what the source sends
        refused_ = false;
        problem_.clear();
        meter_.frame(arrived, stamped ? f->pts : -1);
        if (q_.size() >= 8) {
            up_->gpu.give(q_.front()->raw);
            q_.pop_front(); // the engine fell behind: keep the newest frames
            meter_.skip(arrived);
        }
        q_.push_back(std::move(f));
        cv_.notify_one();
        return S_OK;
    }

    HRESULT QueryInterface(REFIID, LPVOID *ppv) override
    {
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG AddRef() override { return ++refs_; }
    ULONG Release() override { return --refs_; }

private:
    static double steady_s()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    static const char *format_name(BMDPixelFormat pf)
    {
        return pf == bmdFormat12BitRGBLE ? "RGB 4:4:4 12-bit" : "YCbCr 4:2:2 10-bit";
    }

    // The card's temperature and slot, every 2 s on a thread of its own: these
    // ask the driver, which must hold up neither the picture nor the capture.
    void poll_card()
    {
        IDeckLinkStatus *st = nullptr;
        if (card_->QueryInterface(IID_IDeckLinkStatus, (void **)&st) != S_OK)
            return;
        std::unique_lock<std::mutex> lk(m_);
        while (!quit_) {
            lk.unlock();
            CaptureStats hw;
            read_hardware(st, &hw);
            bool locked = false;
            if (st->GetFlag(bmdDeckLinkStatusVideoInputSignalLocked, &locked) != S_OK)
                locked = false;
            lk.lock();
            temp_c_ = hw.temp_c;
            pcie_gen_ = hw.pcie_gen;
            pcie_lanes_ = hw.pcie_lanes;
            if (!refused_) {
                std::string why;
                if (locked && detected_ && meter_.nothing_since_format(2, steady_s()))
                    why = no_picture_reason(info_.width, info_.height, info_.fps,
                                            captured_ == bmdFormat12BitRGBLE ? 4.5 : 8.0 / 3, pcie_gen_, pcie_lanes_);
                if (!why.empty() && why != problem_)
                    KLOGW("decklink", "%s", why.c_str());
                problem_ = why;
            }
            poll_cv_.wait_for(lk, std::chrono::seconds(2), [&] { return quit_; });
        }
        lk.unlock();
        st->Release();
    }

    // Cards with SDI and HDMI capture from one connector at a time, and the
    // driver's choice may be SDI: take HDMI where this input has it. Not written
    // to the driver's preferences, so the configuration object is kept while
    // capturing.
    void select_hdmi()
    {
        IDeckLinkProfileAttributes *attr = nullptr;
        int64_t conns = 0;
        if (card_->QueryInterface(IID_IDeckLinkProfileAttributes, (void **)&attr) == S_OK) {
            if (attr->GetInt(BMDDeckLinkVideoInputConnections, &conns) != S_OK)
                conns = 0;
            attr->Release();
        }
        if (!(conns & bmdVideoConnectionHDMI)) {
            KLOGW("decklink", "input %d has no HDMI connector (connectors 0x%llx): using the driver's choice",
                  index_, (unsigned long long)conns);
            return;
        }
        if (card_->QueryInterface(IID_IDeckLinkConfiguration, (void **)&config_) != S_OK) {
            config_ = nullptr;
            KLOGW("decklink", "cannot choose the HDMI connector: no configuration interface");
            return;
        }
        if (config_->SetInt(bmdDeckLinkConfigVideoInputConnection, bmdVideoConnectionHDMI) == S_OK)
            KLOGI("decklink", "input %d: HDMI connector", index_);
        else
            KLOGW("decklink", "input %d: the driver refused the HDMI connector", index_);
    }

    // What the card captures now: set before the streams start, then only in
    // the driver's callback.
    BMDDisplayMode mode_ = bmdMode4K2160p2398;
    BMDPixelFormat format_ = bmdFormat10BitYUV;
    bool reported_ = false; // a detected format was logged

    int index_;
    IDeckLink *card_ = nullptr;
    IDeckLinkConfiguration *config_ = nullptr;
    IDeckLinkInput *input_ = nullptr;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::unique_ptr<CapturedFrame>> q_;
    std::shared_ptr<Uploads> up_ = std::make_shared<Uploads>();
    SourceInfo info_;
    int64_t next_index_ = 0;

    // For capture_stats(); all under m_.
    CaptureMeter meter_;
    std::string name_, problem_;
    BMDPixelFormat captured_ = bmdFormat10BitYUV;
    BMDColorspace space_ = bmdColorspaceRec709;
    bool detected_ = false; // the driver has reported the source's format
    bool refused_ = false;  // problem_ is a mode the card turned down
    int temp_c_ = -1, pcie_gen_ = 0, pcie_lanes_ = 0;
    bool quit_ = false;
    std::condition_variable poll_cv_;
    std::thread poll_;
    std::atomic<ULONG> refs_{1};
};

} // namespace

std::vector<CapturePort> list_decklink_ports()
{
    std::vector<CapturePort> out;
    IDeckLinkIterator *it = CreateDeckLinkIteratorInstance();
    if (!it)
        return out; // driver not installed
    IDeckLink *d = nullptr;
    for (int i = 0; it->Next(&d) == S_OK; i++) {
        CapturePort p;
        p.id = "decklink:" + std::to_string(i);
        p.kind = "decklink";
        p.device = std::to_string(i);
        // Each sub-device of a multi-port card is listed on its own, with its own name.
#if defined(__linux__)
        const char *name = nullptr;
        if (d->GetDisplayName(&name) == S_OK && name) {
            p.hw_name = name;
            free(const_cast<char *>(name));
        }
#endif
        IDeckLinkInput *in = nullptr;
        const bool has_input = d->QueryInterface(IID_IDeckLinkInput, (void **)&in) == S_OK;
        if (in)
            in->Release();
        IDeckLinkStatus *st = nullptr;
        if (has_input && d->QueryInterface(IID_IDeckLinkStatus, (void **)&st) == S_OK) {
            bool locked = false;
            if (st->GetFlag(bmdDeckLinkStatusVideoInputSignalLocked, &locked) == S_OK)
                p.signal = locked ? 1 : 0;
            int64_t mode = 0;
            if (locked && st->GetInt(bmdDeckLinkStatusDetectedVideoInputMode, &mode) == S_OK) {
                IDeckLinkInput *in2 = nullptr;
                IDeckLinkDisplayMode *dm = nullptr;
                if (d->QueryInterface(IID_IDeckLinkInput, (void **)&in2) == S_OK &&
                    in2->GetDisplayMode(BMDDisplayMode(mode), &dm) == S_OK && dm) {
                    BMDTimeValue dur = 0;
                    BMDTimeScale scale = 0;
                    dm->GetFrameRate(&dur, &scale);
                    char f[64];
                    std::snprintf(f, sizeof f, "%ldx%ld %.3f", long(dm->GetWidth()), long(dm->GetHeight()),
                                  dur > 0 ? double(scale) / double(dur) : 0.0);
                    p.format = f;
                    dm->Release();
                }
                if (in2)
                    in2->Release();
            }
            st->Release();
        }
        d->Release();
        if (has_input)
            out.push_back(p);
    }
    it->Release();
    return out;
}

bool read_decklink_card(int index, CaptureStats *out)
{
    IDeckLinkIterator *it = CreateDeckLinkIteratorInstance();
    if (!it)
        return false; // driver not installed
    bool found = false;
    IDeckLink *d = nullptr;
    for (int i = 0; !found && it->Next(&d) == S_OK; i++) {
        IDeckLinkStatus *st = nullptr;
        if (i == index && d->QueryInterface(IID_IDeckLinkStatus, (void **)&st) == S_OK) {
            const char *name = nullptr;
            if (d->GetDisplayName(&name) == S_OK && name) {
                out->card = name;
                free(const_cast<char *>(name));
            }
            read_hardware(st, out);
            st->Release();
            found = true;
        }
        d->Release();
    }
    it->Release();
    return found;
}

std::unique_ptr<VideoSource> make_decklink_source(int index)
{
    return std::make_unique<DeckLinkSource>(index);
}

} // namespace kestrel
