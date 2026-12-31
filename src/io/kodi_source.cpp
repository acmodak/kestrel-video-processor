// SPDX-License-Identifier: GPL-3.0-or-later
// Kodi as an input: Kestrel keeps the screen, and Kodi's menus come in like
// any other picture (through geometry, the 3D LUT and the HDR output), so the
// display never changes mode between the menus and a film.
//
// Kodi runs full screen inside a headless Wayland compositor (sway, which is
// built on wlroots, with a 1920x1080 output and nothing else;
// packaging/kestrel-kodi.service). This source connects to that compositor
// and copies its output with the wlr-screencopy protocol, at a steady 60
// frames a second. (cage 0.1.5, Ubuntu 24.04's, cannot size a headless
// output: it crashes when told to, and stays at 1280x720.)
//
// FIRST STEP (spike): frames are copied through shared memory, so the
// compositor reads each picture back from the GPU and Kestrel uploads it again
// (about 8 MB per frame at 1080p). Good enough for menus; the planned second
// step hosts Kodi in a small compositor inside Kestrel and takes its GPU
// buffers directly (docs/kodi.md, "Kodi inside Kestrel").
//
// Keys: the engine passes the remote's keys on (send_key) while the menus
// are shown; they reach Kodi through a virtual keyboard on the compositor's
// seat (virtual-keyboard protocol, US keymap), as ordinary key presses.
//
// The compositor may come and go (Kodi restarts, the service is stopped):
// this source then waits and connects again, and the last picture stays.
#include "core/log.hpp"
#include "core/realtime.hpp"
#include "io/kodi_input.hpp"
#include "io/source.hpp"

#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"

#include <libplacebo/utils/upload.h>
#include <sys/eventfd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <memory>
#include <mutex>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace kestrel {

namespace {

double mono_now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Shared memory one picture is copied into. A frame handed to the engine keeps
// its memory busy until the engine has uploaded it.
struct ShmMem {
    void *ptr = MAP_FAILED;
    size_t size = 0;
    std::atomic<bool> busy{false};
    ~ShmMem()
    {
        if (ptr != MAP_FAILED)
            munmap(ptr, size);
    }
};

class KodiFrame final : public SourceFrame {
public:
    std::shared_ptr<ShmMem> mem;
    int w = 0, h = 0;
    uint32_t stride = 0;
    ShmLayout layout;
    bool y_invert = false;

    ~KodiFrame() override
    {
        if (mem)
            mem->busy = false;
    }

    bool map(pl_gpu gpu, pl_frame *out) override
    {
        *out = {};
        pl_plane_data pd{};
        pd.type = PL_FMT_UNORM;
        pd.width = w;
        pd.height = h;
        pd.pixel_stride = 4;
        pd.row_stride = stride;
        for (int c = 0; c < 3; c++) {
            pd.component_size[c] = 8;
            pd.component_pad[c] = 0;
            pd.component_map[c] = layout.map[c];
        }
        pd.pixels = mem->ptr;
        if (!pl_upload_plane(gpu, &out->planes[0], &tex_, &pd))
            return false;
        out->planes[0].flipped = y_invert;
        out->num_planes = 1;
        out->repr = pl_color_repr_rgb;
        // Kodi draws its menus for a TV, which shows the values it is sent with
        // BT.1886 gamma: tagging them as video passes them through unchanged on
        // a BT.1886 display. (Tagged sRGB, libplacebo lifts the dark end.)
        out->color = pl_color_space_bt709;
        out->crop = {0, 0, float(w), float(h)};
        return true;
    }

    void unmap(pl_gpu gpu, pl_frame *) override { pl_tex_destroy(gpu, &tex_); }

private:
    pl_tex tex_ = nullptr;
};

class KodiSource final : public VideoSource {
public:
    explicit KodiSource(std::string display) : display_(std::move(display)) { wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK); }
    ~KodiSource() override
    {
        stop_ = true;
        if (thread_.joinable())
            thread_.join();
        if (wake_ >= 0)
            ::close(wake_);
    }

    // Called from the engine's thread; sent from the capture thread.
    bool send_key(int code, bool pressed) override
    {
        {
            std::lock_guard<std::mutex> lk(keys_m_);
            if (keys_.size() < 128)
                keys_.push_back({code, pressed});
        }
        uint64_t one = 1;
        if (wake_ >= 0 && ::write(wake_, &one, sizeof one) < 0) {
        }
        return true;
    }

    bool open() override
    {
        info_.live = true;
        info_.width = 1920;
        info_.height = 1080;
        info_.fps = kFps;
        info_.description = "Kodi (" + display_ + ")";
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
    static constexpr double kFps = 60.0;
    static constexpr int kSlots = 4; // pictures in flight: compositor, queue, engine

    // ---- Wayland side: the capture thread only -------------------------------

    struct Slot {
        std::shared_ptr<ShmMem> mem;
        wl_buffer *buf = nullptr;
    };

    void run()
    {
        make_thread_realtime(RtRole::Capture);
        bool waiting_logged = false;
        while (!stop_) {
            if (!dpy_ && !connect()) {
                if (!waiting_logged)
                    KLOGI("kodi", "waiting for Kodi's compositor at %s", display_.c_str());
                waiting_logged = true;
                for (int i = 0; i < 10 && !stop_; i++)
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            waiting_logged = false;
            if (!pump()) {
                KLOGW("kodi", "lost Kodi's compositor; waiting for it to come back");
                disconnect();
            }
        }
        disconnect();
    }

    // The socket to connect to: input.kodi_display itself, or the lowest
    // wayland-N socket in it when it is a directory.
    std::string socket_path() const
    {
        struct stat st{};
        if (stat(display_.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
            return display_;
        std::vector<std::string> names;
        if (DIR *d = opendir(display_.c_str())) {
            while (dirent *e = readdir(d))
                names.emplace_back(e->d_name);
            closedir(d);
        }
        const std::string n = pick_wayland_socket(names);
        return n.empty() ? std::string() : display_ + "/" + n;
    }

    bool connect()
    {
        socket_ = socket_path();
        if (socket_.empty())
            return false;
        dpy_ = wl_display_connect(socket_.c_str());
        if (!dpy_)
            return false;
        reg_ = wl_display_get_registry(dpy_);
        static const wl_registry_listener rl = {
            [](void *d, wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
                static_cast<KodiSource *>(d)->global(r, name, iface, ver);
            },
            [](void *, wl_registry *, uint32_t) {},
        };
        wl_registry_add_listener(reg_, &rl, this);
        wl_display_roundtrip(dpy_);
        if (!shm_ || !mgr_ || !output_) {
            KLOGW("kodi", "%s is not a wlroots compositor with screen copy (shm %d, screencopy %d, output %d)",
                  socket_.c_str(), !!shm_, !!mgr_, !!output_);
            disconnect();
            return false;
        }
        KLOGI("kodi", "connected to %s (screencopy v%u)", socket_.c_str(), mgr_ver_);
        make_keyboard();
        next_tick_ = mono_now();
        return true;
    }

    void global(wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
    {
        if (!std::strcmp(iface, wl_shm_interface.name)) {
            shm_ = static_cast<wl_shm *>(wl_registry_bind(r, name, &wl_shm_interface, 1));
        } else if (!std::strcmp(iface, wl_output_interface.name) && !output_) {
            output_ = static_cast<wl_output *>(wl_registry_bind(r, name, &wl_output_interface, 1));
        } else if (!std::strcmp(iface, wl_seat_interface.name) && !seat_) {
            seat_ = static_cast<wl_seat *>(wl_registry_bind(r, name, &wl_seat_interface, 1));
        } else if (!std::strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name)) {
            vk_mgr_ = static_cast<zwp_virtual_keyboard_manager_v1 *>(
                wl_registry_bind(r, name, &zwp_virtual_keyboard_manager_v1_interface, 1));
        } else if (!std::strcmp(iface, zwlr_screencopy_manager_v1_interface.name)) {
            mgr_ver_ = std::min<uint32_t>(ver, 3);
            mgr_ = static_cast<zwlr_screencopy_manager_v1 *>(
                wl_registry_bind(r, name, &zwlr_screencopy_manager_v1_interface, mgr_ver_));
        }
    }

    void disconnect()
    {
        if (frame_)
            zwlr_screencopy_frame_v1_destroy(frame_);
        frame_ = nullptr;
        if (pending_slot_ >= 0)
            slots_[pending_slot_].mem->busy = false;
        pending_slot_ = -1;
        free_slots();
        if (vk_)
            zwp_virtual_keyboard_v1_destroy(vk_);
        if (vk_mgr_)
            zwp_virtual_keyboard_manager_v1_destroy(vk_mgr_);
        if (seat_)
            wl_seat_destroy(seat_);
        vk_ = nullptr;
        vk_mgr_ = nullptr;
        seat_ = nullptr;
        if (mgr_)
            zwlr_screencopy_manager_v1_destroy(mgr_);
        if (output_)
            wl_output_destroy(output_);
        if (shm_)
            wl_shm_destroy(shm_);
        if (reg_)
            wl_registry_destroy(reg_);
        if (dpy_)
            wl_display_disconnect(dpy_);
        mgr_ = nullptr;
        output_ = nullptr;
        shm_ = nullptr;
        reg_ = nullptr;
        dpy_ = nullptr;
    }

    // Shared-memory buffers for the compositor's buffer size. Memory still held
    // by the engine stays valid (shared_ptr) after its wl_buffer is gone.
    void free_slots()
    {
        for (auto &s : slots_)
            if (s.buf)
                wl_buffer_destroy(s.buf);
        slots_.clear();
    }

    bool make_slots()
    {
        free_slots();
        const size_t size = size_t(buf_stride_) * size_t(buf_h_);
        for (int i = 0; i < kSlots; i++) {
            int fd = memfd_create("kestrel-kodi", MFD_CLOEXEC);
            if (fd < 0 || ftruncate(fd, off_t(size)) < 0) {
                if (fd >= 0)
                    ::close(fd);
                KLOGE("kodi", "cannot make shared memory: %s", std::strerror(errno));
                return false;
            }
            auto mem = std::make_shared<ShmMem>();
            mem->ptr = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            mem->size = size;
            if (mem->ptr == MAP_FAILED) {
                ::close(fd);
                return false;
            }
            wl_shm_pool *pool = wl_shm_create_pool(shm_, fd, int32_t(size));
            wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, int32_t(buf_w_), int32_t(buf_h_),
                                                       int32_t(buf_stride_), buf_format_);
            wl_shm_pool_destroy(pool);
            ::close(fd);
            slots_.push_back({std::move(mem), buf});
        }
        slot_format_ = buf_format_;
        slot_w_ = buf_w_;
        slot_h_ = buf_h_;
        slot_stride_ = buf_stride_;
        return true;
    }

    // A virtual keyboard on the compositor's seat, with a US keymap, so Kodi
    // gets the remote's keys as key presses.
    void make_keyboard()
    {
        if (!seat_ || !vk_mgr_) {
            if (!keys_warned_)
                KLOGW("kodi", "the compositor has no virtual keyboard: remote keys will not reach Kodi");
            keys_warned_ = true;
            return;
        }
        xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        xkb_rule_names names{"evdev", "pc105", "us", "", ""};
        xkb_keymap *km = ctx ? xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS) : nullptr;
        char *text = km ? xkb_keymap_get_as_string(km, XKB_KEYMAP_FORMAT_TEXT_V1) : nullptr;
        if (text) {
            const size_t size = std::strlen(text) + 1;
            int fd = memfd_create("kestrel-keymap", MFD_CLOEXEC);
            if (fd >= 0 && ::write(fd, text, size) == ssize_t(size)) {
                vk_ = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(vk_mgr_, seat_);
                zwp_virtual_keyboard_v1_keymap(vk_, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, uint32_t(size));
            }
            if (fd >= 0)
                ::close(fd);
            free(text);
        } else {
            KLOGW("kodi", "cannot build a keymap (xkeyboard-config missing?): remote keys will not reach Kodi");
        }
        if (km)
            xkb_keymap_unref(km);
        if (ctx)
            xkb_context_unref(ctx);
    }

    void send_keys()
    {
        uint64_t n;
        if (wake_ >= 0 && ::read(wake_, &n, sizeof n) < 0) {
        }
        std::vector<std::pair<int, bool>> keys;
        {
            std::lock_guard<std::mutex> lk(keys_m_);
            keys.swap(keys_);
        }
        if (!vk_)
            return;
        for (auto &[code, down] : keys) {
            const uint32_t ms = uint32_t(int64_t(mono_now() * 1000.0));
            zwp_virtual_keyboard_v1_key(vk_, ms, uint32_t(code),
                                        down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
        }
    }

    // One round of the event loop: ask for a picture on every tick, deliver
    // finished ones. False when the connection is gone.
    bool pump()
    {
        const double period = 1.0 / kFps;
        double now = mono_now();
        if (!frame_ && now >= next_tick_) {
            // A late tick is not made up for: the next one is a period from now.
            next_tick_ = std::max(next_tick_ + period, now);
            request();
        }
        while (wl_display_prepare_read(dpy_) != 0)
            if (wl_display_dispatch_pending(dpy_) < 0)
                return false;
        if (wl_display_flush(dpy_) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(dpy_);
            return false;
        }
        now = mono_now();
        const int wait_ms = frame_ ? 50 : std::clamp(int((next_tick_ - now) * 1000.0) + 1, 0, 50);
        pollfd p[2] = {{wl_display_get_fd(dpy_), POLLIN, 0}, {wake_, POLLIN, 0}};
        const int r = poll(p, wake_ >= 0 ? 2 : 1, wait_ms);
        if (r > 0 && (p[0].revents & POLLIN)) {
            if (wl_display_read_events(dpy_) < 0)
                return false;
        } else {
            wl_display_cancel_read(dpy_);
            if (r > 0 && (p[0].revents & (POLLERR | POLLHUP)))
                return false;
        }
        if (wl_display_dispatch_pending(dpy_) < 0)
            return false;
        send_keys(); // sent with the next flush (top of the next round)
        if (wake_ >= 0 && (p[1].revents & POLLIN))
            wl_display_flush(dpy_);
        // A copy the compositor never answers (output switched off) is given up.
        if (frame_ && mono_now() - frame_started_ > 1.0) {
            zwlr_screencopy_frame_v1_destroy(frame_);
            frame_ = nullptr;
            release_pending();
        }
        return wl_display_get_error(dpy_) == 0;
    }

    void request()
    {
        frame_ = zwlr_screencopy_manager_v1_capture_output(mgr_, 0, output_);
        frame_started_ = mono_now();
        y_invert_ = false;
        static const zwlr_screencopy_frame_v1_listener fl = {
            // buffer: the size and format the compositor wants.
            [](void *d, zwlr_screencopy_frame_v1 *f, uint32_t format, uint32_t w, uint32_t h, uint32_t stride) {
                auto *s = static_cast<KodiSource *>(d);
                s->buf_format_ = format;
                s->buf_w_ = w;
                s->buf_h_ = h;
                s->buf_stride_ = stride;
                s->have_shm_ = true;
                if (s->mgr_ver_ < 3)
                    s->copy(f);
            },
            [](void *d, zwlr_screencopy_frame_v1 *, uint32_t flags) {
                static_cast<KodiSource *>(d)->y_invert_ = flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT;
            },
            [](void *d, zwlr_screencopy_frame_v1 *, uint32_t, uint32_t, uint32_t) {
                static_cast<KodiSource *>(d)->ready();
            },
            [](void *d, zwlr_screencopy_frame_v1 *) { static_cast<KodiSource *>(d)->failed(); },
            [](void *, zwlr_screencopy_frame_v1 *, uint32_t, uint32_t, uint32_t, uint32_t) {}, // damage
            [](void *, zwlr_screencopy_frame_v1 *, uint32_t, uint32_t, uint32_t) {},           // linux_dmabuf
            [](void *d, zwlr_screencopy_frame_v1 *f) {                                          // buffer_done
                static_cast<KodiSource *>(d)->copy(f);
            },
        };
        have_shm_ = false;
        zwlr_screencopy_frame_v1_add_listener(frame_, &fl, this);
    }

    void copy(zwlr_screencopy_frame_v1 *f)
    {
        const ShmLayout layout = shm_layout(buf_format_);
        if (!have_shm_ || !layout.ok) {
            if (!format_warned_)
                KLOGW("kodi", "the compositor offers no shared-memory format Kestrel reads (format 0x%08x)", buf_format_);
            format_warned_ = true;
            give_up();
            return;
        }
        if (slots_.empty() || slot_format_ != buf_format_ || slot_w_ != buf_w_ || slot_h_ != buf_h_ ||
            slot_stride_ != buf_stride_) {
            KLOGI("kodi", "picture %ux%u", buf_w_, buf_h_);
            if (!make_slots()) {
                give_up();
                return;
            }
            std::lock_guard<std::mutex> lk(m_);
            info_.width = int(buf_w_);
            info_.height = int(buf_h_);
        }
        pending_slot_ = -1;
        for (int i = 0; i < int(slots_.size()); i++)
            if (!slots_[i].mem->busy) {
                pending_slot_ = i;
                break;
            }
        if (pending_slot_ < 0) { // the engine holds every picture: skip this one
            give_up();
            return;
        }
        slots_[pending_slot_].mem->busy = true;
        zwlr_screencopy_frame_v1_copy(f, slots_[pending_slot_].buf);
    }

    void ready()
    {
        if (pending_slot_ >= 0) {
            auto fr = std::make_unique<KodiFrame>();
            fr->mem = slots_[pending_slot_].mem; // busy until the engine is done with it
            fr->w = int(slot_w_);
            fr->h = int(slot_h_);
            fr->stride = slot_stride_;
            fr->layout = shm_layout(slot_format_);
            fr->y_invert = y_invert_;
            fr->pts = mono_now();
            fr->arrived = fr->ready = fr->pts;
            pending_slot_ = -1;
            std::lock_guard<std::mutex> lk(m_);
            if (q_.size() >= 3)
                q_.pop_front(); // the engine fell behind: keep the newest pictures
            q_.push_back(std::move(fr));
            cv_.notify_one();
        }
        zwlr_screencopy_frame_v1_destroy(frame_);
        frame_ = nullptr;
    }

    void failed()
    {
        if (!failed_logged_)
            KLOGW("kodi", "screen copy failed (output off?)");
        failed_logged_ = true;
        give_up();
    }

    void give_up()
    {
        release_pending();
        if (frame_)
            zwlr_screencopy_frame_v1_destroy(frame_);
        frame_ = nullptr;
    }

    void release_pending()
    {
        if (pending_slot_ >= 0 && pending_slot_ < int(slots_.size()))
            slots_[pending_slot_].mem->busy = false;
        pending_slot_ = -1;
    }

    std::string display_;
    std::string socket_; // capture thread: the socket last connected to
    std::thread thread_;
    std::atomic<bool> stop_{false};
    // Capture thread only.
    wl_display *dpy_ = nullptr;
    wl_registry *reg_ = nullptr;
    wl_shm *shm_ = nullptr;
    wl_output *output_ = nullptr;
    zwlr_screencopy_manager_v1 *mgr_ = nullptr;
    uint32_t mgr_ver_ = 0;
    wl_seat *seat_ = nullptr;
    zwp_virtual_keyboard_manager_v1 *vk_mgr_ = nullptr;
    zwp_virtual_keyboard_v1 *vk_ = nullptr;
    bool keys_warned_ = false;
    int wake_ = -1; // eventfd: a key is waiting
    zwlr_screencopy_frame_v1 *frame_ = nullptr;
    double frame_started_ = 0, next_tick_ = 0;
    bool have_shm_ = false, y_invert_ = false, format_warned_ = false, failed_logged_ = false;
    uint32_t buf_format_ = 0, buf_w_ = 0, buf_h_ = 0, buf_stride_ = 0;
    uint32_t slot_format_ = 0, slot_w_ = 0, slot_h_ = 0, slot_stride_ = 0;
    std::vector<Slot> slots_;
    int pending_slot_ = -1;
    // Shared with the engine.
    std::mutex keys_m_;
    std::vector<std::pair<int, bool>> keys_;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::unique_ptr<KodiFrame>> q_;
    SourceInfo info_;
    int64_t next_index_ = 0;
};

} // namespace

std::unique_ptr<VideoSource> make_kodi_source(const std::string &display)
{
    return std::make_unique<KodiSource>(display);
}

} // namespace kestrel
