// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/sound_ports.hpp"
#include "core/log.hpp"
#include "io/display_planes.hpp"
#include "osd/osd_render.hpp"

#include <libplacebo/swapchain.h>

#include <algorithm>
#include <cmath>
#include <pthread.h>

namespace kestrel {

struct SoundPorts::Lit {
    VkDisplayKHR display = VK_NULL_HANDLE;
    std::string name;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    pl_swapchain sw = nullptr;
    bool card = false; // shows the panel, else plain black
};

namespace {

// 1080p60 has room for every sound format; else the nearest the port offers.
VkDisplayModePropertiesKHR sound_mode(const std::vector<VkDisplayModePropertiesKHR> &modes)
{
    auto distance = [](const VkDisplayModePropertiesKHR &m) {
        const auto &r = m.parameters.visibleRegion;
        return std::abs(double(r.width) - 1920) + std::abs(double(r.height) - 1080) +
               std::abs(m.parameters.refreshRate / 1000.0 - 60) * 10;
    };
    return *std::min_element(modes.begin(), modes.end(),
                             [&](auto &a, auto &b) { return distance(a) < distance(b); });
}

// What a lit port shows: a small panel on black that says what the port is for.
// Opaque RGBA.
std::vector<uint8_t> port_picture(const std::string &name, const std::string &film_on, int w, int h)
{
    std::vector<uint8_t> px(size_t(w) * h * 4, 0);
    for (size_t i = 3; i < px.size(); i += 4)
        px[i] = 255;
    MenuView v;
    v.title = "Kestrel";
    auto line = [&](const char *label, const std::string &value) {
        MenuLine l;
        l.label = label;
        l.value = value;
        l.info = true;
        v.lines.push_back(l);
    };
    line("This port is on", "for sound");
    line("Port", name);
    if (!film_on.empty())
        line("The film is on", film_on);
    OsdRenderer osd;
    const SubImage im = osd.render(v, RectF{0, 0, float(w), float(h)}, 1.0f);
    for (int y = std::max(0, -im.y); y < im.h && im.y + y < h; y++)
        for (int x = std::max(0, -im.x); x < im.w && im.x + x < w; x++) {
            const uint8_t *s = &im.rgba[(size_t(y) * im.w + x) * 4];
            uint8_t *d = &px[(size_t(im.y + y) * w + im.x + x) * 4];
            for (int c = 0; c < 3; c++)
                d[c] = uint8_t(s[c] * s[3] / 255);
        }
    return px;
}

// nullptr: the card cannot copy it to the screen, which then stays black.
pl_tex upload_picture(pl_gpu gpu, const std::vector<uint8_t> &px, int w, int h)
{
    pl_fmt fmt = pl_find_fmt(gpu, PL_FMT_UNORM, 4, 8, 8, pl_fmt_caps(PL_FMT_CAP_BLITTABLE | PL_FMT_CAP_SAMPLEABLE));
    if (!fmt)
        return nullptr;
    pl_tex_params tp{};
    tp.w = w;
    tp.h = h;
    tp.format = fmt;
    tp.sampleable = true;
    tp.blit_src = true;
    tp.initial_data = px.data();
    return pl_tex_create(gpu, &tp);
}

} // namespace

SoundPorts::SoundPorts(GpuContext *ctx, VkDisplayKHR picture, std::string picture_name)
    : ctx_(ctx), picture_(picture), picture_name_(std::move(picture_name))
{
    if (ctx_ && picture_)
        for (auto &d : displays_of(ctx_->vk()->phys_device))
            screens_.push_back(d.name);
    thread_ = std::thread([this] { loop(); });
    pthread_setname_np(thread_.native_handle(), "kestrel-ports");
}

SoundPorts::~SoundPorts()
{
    {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void SoundPorts::set_light(bool on)
{
    {
        std::lock_guard<std::mutex> lk(m_);
        if (want_ == on)
            return;
        want_ = on;
    }
    cv_.notify_all();
}

SoundPorts::State SoundPorts::state() const
{
    std::lock_guard<std::mutex> lk(m_);
    return state_;
}

void SoundPorts::loop()
{
    std::unique_lock<std::mutex> lk(m_);
    while (!stop_) {
        const bool want = want_;
        lk.unlock();
        if (ctx_ && picture_)
            update_lit(want);
        State s;
        s.ports = list_sound_ports();
        for (auto &l : lit_)
            s.lit.push_back(l.name);
        s.screens = screens_;
        lk.lock();
        state_ = std::move(s);
        cv_.wait_for(lk, std::chrono::seconds(3), [&] { return stop_ || want_ != want; });
    }
    lk.unlock();
    update_lit(false);
}

void SoundPorts::update_lit(bool want)
{
    std::vector<ConnectedDisplay> now;
    if (want)
        now = displays_of(ctx_->vk()->phys_device);
    if (want) {
        screens_.clear();
        for (auto &d : now)
            screens_.push_back(d.name);
    }
    // Off, or unplugged: let go.
    for (auto it = lit_.begin(); it != lit_.end();) {
        if (std::any_of(now.begin(), now.end(), [&](auto &d) { return d.display == it->display; })) {
            ++it;
            continue;
        }
        pl_swapchain_destroy(&it->sw);
        vkDestroySurfaceKHR(ctx_->vk_instance(), it->surface, nullptr);
        plane_claims().release(uint64_t(it->display));
        KLOGI("audio", "port of %s: picture for sound off", it->name.c_str());
        it = lit_.erase(it);
    }
    refused_.erase(std::remove_if(refused_.begin(), refused_.end(),
                                  [&](VkDisplayKHR r) {
                                      return std::none_of(now.begin(), now.end(), [&](auto &d) { return d.display == r; });
                                  }),
                   refused_.end());
    for (auto &d : now) {
        if (d.display == picture_ || std::find(refused_.begin(), refused_.end(), d.display) != refused_.end() || std::any_of(lit_.begin(), lit_.end(), [&](auto &l) { return l.display == d.display; }))
            continue;
        // Another screen in the socket of the picture's: the picture needs that
        // output, which a restart gives it.
        if (!socket_of(d.name).empty() && socket_of(d.name) == socket_of(picture_name_)) {
            refused_.push_back(d.display);
            KLOGW("audio", "%s is in the socket of the picture's screen (%s): restart Kestrel to use it", d.name.c_str(),
                  picture_name_.c_str());
            continue;
        }
        Lit l;
        l.display = d.display;
        l.name = d.name;
        const auto modes = modes_of(d.device, d.display);
        const char *problem = nullptr;
        DisplayMode got;
        if (modes.empty()) {
            problem = "it offers no picture modes";
        } else {
            l.surface = make_display_surface(ctx_->vk_instance(), d.device, d.display, sound_mode(modes), &got);
            if (!l.surface) {
                problem = "the graphics card has no free output for it";
            } else {
                pl_vulkan_swapchain_params p{};
                p.surface = l.surface;
                p.present_mode = VK_PRESENT_MODE_FIFO_KHR;
                p.swapchain_depth = 2;
                l.sw = pl_vulkan_create_swapchain(ctx_->vk(), &p);
                int w = got.width, h = got.height;
                bool ok = l.sw && pl_swapchain_resize(l.sw, &w, &h);
                const float black[4] = {0, 0, 0, 1};
                pl_tex card = nullptr;
                if (ok) {
                    std::string film_on;
                    for (auto &o : now)
                        if (o.display == picture_)
                            film_on = o.name;
                    card = upload_picture(ctx_->gpu(), port_picture(d.name, film_on, w, h), w, h);
                }
                for (int i = 0; ok && i < 2; i++) {
                    pl_swapchain_frame f{};
                    ok = pl_swapchain_start_frame(l.sw, &f);
                    if (ok) {
                        if (card && f.fbo->params.blit_dst) {
                            pl_tex_blit_params bp{};
                            bp.src = card;
                            bp.dst = f.fbo;
                            bp.src_rc = {0, 0, 0, w, h, 1};
                            bp.dst_rc = f.flipped ? pl_rect3d{0, h, 0, w, 0, 1} : pl_rect3d{0, 0, 0, w, h, 1};
                            pl_tex_blit(ctx_->gpu(), &bp);
                            l.card = true;
                        } else {
                            pl_tex_clear(ctx_->gpu(), f.fbo, black);
                        }
                        ok = pl_swapchain_submit_frame(l.sw);
                        pl_swapchain_swap_buffers(l.sw);
                    }
                }
                pl_tex_destroy(ctx_->gpu(), &card);
                if (!ok)
                    problem = "the graphics card refused the picture";
            }
        }
        if (problem) {
            pl_swapchain_destroy(&l.sw);
            if (l.surface)
                vkDestroySurfaceKHR(ctx_->vk_instance(), l.surface, nullptr);
            plane_claims().release(uint64_t(d.display));
            // Trying over and over could disturb the picture.
            refused_.push_back(d.display);
            KLOGW("audio", "cannot light the port of %s for sound: %s", d.name.c_str(), problem);
            continue;
        }
        KLOGI("audio", "port of %s lit for sound: %s, %dx%d @ %.3f Hz", d.name.c_str(),
              l.card ? "Kestrel card" : "black", got.width, got.height,
              got.refresh);
        lit_.push_back(std::move(l));
    }
}

} // namespace kestrel
