// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/engine.hpp"

#include "core/capture_image.hpp"
#include "core/color.hpp"
#include "core/cpu_work.hpp"
#include "core/log.hpp"
#include "io/remote_keys.hpp"
#ifdef KESTREL_WITH_WAYLAND
#include "io/kodi_host.hpp"
#include "io/display_planes.hpp"
#include "io/png_writer.hpp"
#endif

#include "io/setup_patterns.hpp"

#include <algorithm>
#include <fstream>
#include <filesystem>
#include <chrono>
#include <cstdio>
#include <cmath>

namespace kestrel {

using json = nlohmann::json;
using clk = std::chrono::steady_clock;

namespace {

double ms_since(clk::time_point t0)
{
    return std::chrono::duration<double, std::milli>(clk::now() - t0).count();
}

int64_t steady_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(clk::now().time_since_epoch()).count();
}

// Exponential average for timings.
void avg(double &acc, double v) { acc = acc == 0 ? v : acc * 0.9 + v * 0.1; }

const char *clock_name(ClockMode m)
{
    switch (m) {
    case ClockMode::Virtual: return "virtual";
    case ClockMode::Audio: return "audio";
    case ClockMode::Wall: return "wall";
    case ClockMode::Live: return "live";
    }
    return "?";
}

InterpMode interp_mode(const InterpSettings &s)
{
    if (!s.enabled) return InterpMode::Repeat;
    if (s.mode == "blend") return InterpMode::Blend;
    if (s.mode == "flow") return InterpMode::Flow;
    return InterpMode::Repeat;
}

// Portable float map (PFM): lossless, opens in most image tools, keeps HDR values.
bool write_pfm(const std::string &path, int w, int h, const std::vector<float> &rgb3)
{
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fprintf(f, "PF\n%d %d\n-1.0\n", w, h);
    for (int y = h - 1; y >= 0; y--) // PFM rows run bottom to top
        std::fwrite(&rgb3[size_t(y) * w * 3], sizeof(float), size_t(w) * 3, f);
    std::fclose(f);
    return true;
}

// What the screen says when the aspect lock changes.
std::string lock_text(const AspectSettings &a)
{
    if (a.lock == "widen")
        return "Aspect: widen only";
    if (a.lock != "ratio")
        return "Aspect: auto";
    char b[48];
    std::snprintf(b, sizeof b, "Aspect: locked to %.2f", a.lock_ratio);
    return b;
}

} // namespace

Engine::Engine(const Settings &s, EngineOptions o) : doc_(s), opt_(std::move(o))
{
    // A source given on the command line may belong to another virtual input.
    if (!doc_.input.virtual_inputs.empty())
        follow_source(doc_);
    settings_ = pending_ = effective_settings(doc_);
    // What is in the config file now (command-line overrides are not saved).
    Settings file;
    saved_ = !opt_.config_path.empty() && load_settings(opt_.config_path, file) ? persistable(file) : persistable(s);
}

// Changes since the last save (live-only choices such as patterns do not count).
bool Engine::unsaved_locked() const { return json(persistable(doc_)) != json(keep_watching(saved_, doc_)); }

// Keep the settings after a restart. "all": the selected input's changes since
// the last save become shared.
bool Engine::save_locked(const std::string &scope, std::string *err)
{
    const Settings next = scope == "all" ? share_input_changes(doc_, saved_) : doc_;
    if (opt_.config_path.empty() || !save_settings(opt_.config_path, next, err)) {
        if (err->empty())
            *err = "no config path";
        return false;
    }
    saved_ = persistable(next);
    if (scope == "all")
        set_doc_locked(next);
    return true;
}

void Engine::revert_locked()
{
    // Back to the saved settings. Live-only choices (an alignment or
    // calibration pattern on screen, the film's tracks) stay as they are,
    // and with virtual inputs so does the input being watched.
    Settings back = keep_watching(saved_, doc_);
    back.geometry.pattern = pending_.geometry.pattern;
    back.geometry.pattern_focus = pending_.geometry.pattern_focus;
    back.calibration.generator = pending_.calibration.generator;
    back.audio.track = pending_.audio.track;
    back.subtitles.track = pending_.subtitles.track;
    back.compare = pending_.compare; // a comparison stays up (B as held)
    if (!back.aspect.lock_keep && !pending_.aspect.lock_keep) { // and this film's aspect lock
        back.aspect.lock = pending_.aspect.lock;
        back.aspect.lock_ratio = pending_.aspect.lock_ratio;
    }
    back.sanitize();
    set_doc_locked(back);
}

void Engine::set_doc_locked(Settings doc)
{
    if (doc.input.selected != doc_.input.selected) {
        auto it = doc.input.virtual_inputs.find(doc.input.selected);
        KLOGI("engine", "input: %s", it == doc.input.virtual_inputs.end() ? "none selected (shared settings)" : it->second.name.c_str());
    }
    if (doc.aspect.lock == "hold") {
        // Lock the shape on the screen now: kept as a ratio.
        const float r = shown_ratio_.load();
        doc.aspect.lock = r > 0 ? "ratio" : "auto";
        if (r > 0)
            doc.aspect.lock_ratio = std::clamp(std::round(r * 1000.0f) / 1000.0f, 1.0f, 3.0f);
    }
    if (doc.input.source == "patterns" && doc_.input.source != "patterns")
        before_patterns_ = doc_.input.source;
    doc_ = std::move(doc);
    pending_ = effective_settings(doc_);
    settings_version_++;
}

void Engine::set_source_locked(const std::string &source)
{
    set_doc_locked(edit_settings(doc_, {{"input", {{"source", source}}}}));
}

Engine::~Engine()
{
    {
        std::lock_guard<std::mutex> lk(flow_m_);
        stop_ = true;
        flow_cv_.notify_all();
    }
    if (flow_thread_.joinable())
        flow_thread_.join();
    {
        std::lock_guard<std::mutex> lk(status_m_);
        card_stop_ = true;
    }
    card_cv_.notify_all();
    if (card_thread_.joinable())
        card_thread_.join();
    if (capture_.writer.joinable())
        capture_.writer.join();
    if (trace_)
        std::fclose(trace_);
    if (ctx_ && ctx_->gpu()) {
        pl_gpu gpu = ctx_->gpu();
        pl_gpu_finish(gpu);
        for (auto &r : recs_) {
            pl_tex_destroy(gpu, &r->working.tex);
            pl_tex_destroy(gpu, &r->alt.tex);
            r->gpu_flow.destroy(gpu);
        }
        for (auto &w : pool_)
            pl_tex_destroy(gpu, &w.tex);
        for (auto &w : alt_pool_)
            pl_tex_destroy(gpu, &w.tex);
        pl_tex_destroy(gpu, &synth_out_.tex);
        pl_tex_destroy(gpu, &synth_alt_.tex);
        if (source_)
            source_->release_gpu(gpu);
    }
    recs_.clear();
    source_.reset();
    sound_ports_.reset();
    sink_.reset();
    synth_.reset();
    analyzer_.reset();
    pipeline_.reset();
}

double Engine::now() const
{
    static const auto t0 = clk::now();
    return std::chrono::duration<double>(clk::now() - t0).count();
}

// ---- setup ---------------------------------------------------------------------

// source_ changes hands only here, under status_m_: the control thread looks at
// it for the status and to freeze. The old one is closed after the lock is let
// go (closing a file or a capture card can take a while).
void Engine::set_source(std::unique_ptr<VideoSource> next)
{
    {
        std::lock_guard<std::mutex> lk(status_m_);
        source_.swap(next);
    }
}

bool Engine::open_source()
{
    std::unique_ptr<VideoSource> src; // not seen by the control thread until it is open
    const auto &in = settings_.input;
    const bool realtime = settings_.output.sink == "display" || settings_.output.sink == "window" ||
                          settings_.output.sink == "null-paced";
    if (in.source == "file") {
#ifdef KESTREL_WITH_FFMPEG
        AudioSettings audio = settings_.audio;
        if (realtime && !audio.screen.empty()) {
            audio.device = sound_device(list_sound_ports(), audio.screen, audio.device);
            KLOGI("audio", "sound to %s: %s", audio.screen.c_str(), audio.device.c_str());
        }
        src = make_ffmpeg_source(in.path, in.loop, realtime ? &audio : nullptr, in.hwdec,
                                     &settings_.subtitles);
#else
        KLOGE("engine", "built without FFmpeg: no file playback");
        return false;
#endif
    } else if (in.source == "idle") {
        set_source(nullptr);
        std::lock_guard<std::mutex> lk(status_m_);
        src_info_ = {};
        src_info_.description = "idle";
        open_input_ = in;
        return true;
    } else if (in.source == "decklink") {
#ifdef KESTREL_WITH_DECKLINK
        src = make_decklink_source(in.decklink_device);
#else
        KLOGE("engine", "built without the DeckLink SDK: no capture");
        return false;
#endif
    } else if (in.source == "v4l2") {
#ifdef KESTREL_WITH_V4L2
        src = make_v4l2_source(in.v4l2_device, in.capture_signal);
#else
        KLOGE("engine", "built without V4L2: no capture");
        return false;
#endif
    } else if (in.source == "testcapture") {
        double a = 1e9, b = 1e9, rate = 0;
        std::sscanf(in.path.c_str(), "%lf-%lf", &a, &b);
        if (const size_t at = in.path.find('@'); at != std::string::npos)
            rate = std::atof(in.path.c_str() + at + 1);
        src = make_testcapture_source(a, b, rate > 0 ? rate : 24000.0 / 1001.0);
    } else if (in.source == "kodi") {
#ifdef KESTREL_WITH_WAYLAND
        if (in.kodi_host == "kestrel") {
            update_kodi_host();
            if (!kodi_host_)
                return false;
            src = make_kodi_host_source(kodi_host_);
        } else {
            src = make_kodi_source(in.kodi_display);
        }
#else
        KLOGE("engine", "built without Wayland: no Kodi input");
        return false;
#endif
    } else if (in.source == "patterns") {
        src = make_setup_pattern_source(settings_.display.width, settings_.display.height, in.pattern,
                                            in.pattern_signal == "hdr10", in.pattern_level);
    } else {
        src = make_testpattern_source(1920, 1080, 24000.0 / 1001.0, 0);
    }
    if (!src || !src->open())
        return false;
    const SourceInfo info = src->info();
    if (realtime && info.has_audio)
        src->set_paused(true); // start audio with the first picture
    set_source(std::move(src));
    std::lock_guard<std::mutex> lk(status_m_);
    src_info_ = info;
    open_input_ = in;
    return true;
}

bool Engine::init()
{
    set_log_level(parse_log_level(settings_.log_level));
    if (log_level() == LogLevel::Debug)
        debug_since_ = clk::now();
    ctx_ = std::make_unique<GpuContext>();
    const auto &out = settings_.output;
    DisplayMode want{settings_.display.width, settings_.display.height,
                     settings_.display.refresh_hz > 0 ? settings_.display.refresh_hz : 60.0};

    if (out.sink == "display") {
        if (!ctx_->create_instance(display_instance_extensions()))
            return false;
        auto d = prepare_display(*ctx_, out.display_index, out.display_name, want);
        if (!d)
            return false;
        if (!ctx_->create_device(display_surface(d.get()), opt_.allow_software_gpu, opt_.gpu_name,
                                 display_device(d.get())))
            return false;
        if (!finish_display(d.get()))
            return false;
        sink_ = std::move(d);
        display_name_ = display_name(sink_.get());
        sound_ports_ = std::make_unique<SoundPorts>(ctx_.get(), display_handle(sink_.get()), display_name_);
        sound_ports_->set_light(settings_.audio.light_ports);
    } else if (out.sink == "window") {
#ifdef KESTREL_WITH_X11
        if (!ctx_->create_instance(window_instance_extensions()))
            return false;
        auto w = prepare_window(*ctx_);
        if (!w || !ctx_->create_device(window_surface(w.get()), opt_.allow_software_gpu, opt_.gpu_name))
            return false;
        if (!finish_window(w.get()))
            return false;
        sink_ = std::move(w);
#else
        KLOGE("engine", "built without X11: no window output");
        return false;
#endif
    } else {
        if (!ctx_->create_instance({}) || !ctx_->create_device(VK_NULL_HANDLE, opt_.allow_software_gpu,
                                                               opt_.gpu_name))
            return false;
    }

    pipeline_ = std::make_unique<Pipeline>(*ctx_);
    analyzer_ = std::make_unique<Analyzer>(*ctx_);
    synth_ = std::make_unique<Synthesizer>(*ctx_);

    if (!open_source()) {
        if (out.sink != "display" && out.sink != "window" && out.sink != "null-paced")
            return false;
        // On a screen, a black idle picture until another input is chosen; the
        // headless sinks (tests, benchmarks) keep the moving test pattern.
        const char *fallback = out.sink == "null-paced" ? "testpattern" : "idle";
        KLOGW("engine", "input not available; starting with %s", fallback);
        settings_.input.source = fallback;
        {
            std::lock_guard<std::mutex> lk(settings_m_); // not held while opening
            set_source_locked(fallback);
        }
        if (!open_source())
            return false;
    }

    // Output rate: the source rate, or an exact multiple near the interpolation
    // target. Output size: the source's own unless upscaling (choose_mode).
    const double fps = snap_frame_rate(src_info_.fps > 0 ? src_info_.fps : 24.0);
    double target = settings_.display.refresh_hz > 0 ? settings_.display.refresh_hz
                    : settings_.interp.enabled       ? settings_.interp.target_hz
                                                     : 0.0;
    rate_waiting_ = src_info_.provisional;
    if (sink_) {
        if (!rate_waiting_)
            sink_->set_mode(choose_mode(settings_.interp.enabled));
        out_hz_ = sink_->mode().refresh;
    } else {
        out_hz_ = choose_refresh(fps, target, {});
        DisplayMode m{want.width, want.height, out_hz_};
        sink_ = out.sink == "y4m" ? make_y4m_sink(*ctx_, out.path, m)
                                  : make_null_sink(*ctx_, m, out.sink == "null-paced");
    }
    KLOGI("engine", "source %.3f fps -> output %.3f Hz (%s)", fps, out_hz_, sink_->name());
    rate_for_fps_ = src_info_.fps;
    rate_for_refresh_ = settings_.display.refresh_hz;
    rate_for_target_ = settings_.interp.target_hz;
    rate_for_interp_ = settings_.interp.enabled;
    rate_for_upscale_ = settings_.scaling.upscale;
    rate_for_w_ = src_info_.width;
    rate_for_h_ = src_info_.height;

    applied_version_ = 0; // force apply
    apply_settings_if_changed();

    flow_thread_ = std::thread([this] { flow_worker(); });
#ifdef KESTREL_WITH_DECKLINK
    card_thread_ = std::thread([this] { watch_idle_card(); });
#endif
    return true;
}

void Engine::reselect_subtitles()
{
    const auto &s = settings_.subtitles;
    TrackList tl = source_->tracks();
    std::string alang;
    for (const auto &t : tl.audio)
        if (t.id == tl.audio_current)
            alang = t.lang;
    int id = s.track == -2 ? -1 : s.track >= 0 ? s.track : choose_subtitle(tl.subtitles, s.mode, s.languages, alang);
    if (source_->select_subtitle(id) && source_->can_seek()) {
        seek_to_ = position_.load(); // read the track's earlier packets again
        seek_req_ = true;
    }
    refresh_tracks_json();
}

void Engine::refresh_tracks_json()
{
    json j = json::object();
    if (source_) {
        TrackList tl = source_->tracks();
        auto list = [](const std::vector<TrackInfo> &v) {
            json a = json::array();
            for (const auto &t : v)
                a.push_back({{"id", t.id}, {"lang", t.lang}, {"title", t.title}, {"codec", t.codec},
                             {"forced", t.forced}, {"default", t.is_default}, {"sdh", t.sdh},
                             {"text", t.text}, {"external", t.external}, {"channels", t.channels}});
            return a;
        };
        j = {{"audio", list(tl.audio)}, {"subtitles", list(tl.subtitles)},
             {"audio_current", tl.audio_current}, {"subtitle_current", tl.subtitle_current}};
    }
    std::lock_guard<std::mutex> lk(status_m_);
    tracks_json_ = j;
}

void Engine::update_subtitles(double t)
{
    if (!source_)
        return;
    const auto &ss = settings_.subtitles;
    const DisplayMode m = sink_->mode();
    SubLayout L;
    L.out_w = m.width;
    L.out_h = m.height;
    L.src = placement_.src;
    L.dst = placement_.dst;
    L.video_w = src_info_.width;
    L.video_h = src_info_.height;
    L.scale = ss.scale;
    L.margin = ss.margin;
    L.pixel_aspect = std::max(settings_.aspect.anamorphic_factor, 1.0f);
    // The area subtitles stay inside: the picture, or the whole screen; never
    // under a mask.
    RectF a = ss.placement == "picture" ? placement_.dst : placement_.visible;
    const auto &as = settings_.aspect;
    a.x0 = std::max({a.x0, 0.0f, as.mask_left * m.width});
    a.x1 = std::min({a.x1, float(m.width), m.width - as.mask_right * m.width});
    a.y0 = std::max({a.y0, 0.0f, as.mask_top * m.height});
    a.y1 = std::min({a.y1, float(m.height), m.height - as.mask_bottom * m.height});
    L.area = a;
    SubImage img;
    if (source_->subtitles(t, L, &img))
        pipeline_->set_subtitles(img);
}

int Engine::tracker_memory_frames() const
{
    const double fps = src_info_.fps > 0 ? src_info_.fps : 24.0;
    return int(std::lround(std::max(settings_.tonemap.scene_memory_s, 0.0f) * fps));
}

float Engine::tracker_target_speed() const
{
    const double fps = src_info_.fps > 0 ? src_info_.fps : 24.0;
    return float(std::max(settings_.tonemap.target_speed, 0.0f) / fps);
}

// Turning a "held" comparison on holds the settings from just before (side B,
// while the left keeps following every change); turning it off forgets them.
// Call with settings_m_ held.
void Engine::note_compare_change(const Settings &before)
{
    const bool was = before.compare.mode == "held", now_held = pending_.compare.mode == "held";
    if (now_held && !was && !held_valid_) {
        held_ = before;
        held_valid_ = true;
        KLOGI("engine", "compare: settings held as B");
    } else if (!now_held) {
        held_valid_ = false;
    }
}

void Engine::configure_compare(const Settings &held)
{
    const bool original = settings_.compare.mode == "original", upscaler = settings_.compare.mode == "upscaler";
    if (settings_.compare.mode != "held" && !original && !upscaler) {
        cmp_pipe_.reset();
        note_ai_change(nullptr);
        if (settings_.compare.mode == "off")
            pipeline_->drop_compare();
        return;
    }
    if (!cmp_pipe_)
        cmp_pipe_ = std::make_unique<Pipeline>(*ctx_);
    Settings b = original ? compare_original(settings_) : upscaler ? compare_upscaler(settings_) : compare_side_b(settings_, held);
    // The same debug bypasses and per-source rules as side A.
    if (bypass_.tonemap) b.tonemap.enabled = false;
    if (bypass_.lut) b.calibration.enabled = false;
    if (settings_.input.source == "patterns" || settings_.input.source == "kodi")
        b.tonemap.contrast_recovery = 0.0f;
    cmp_pipe_->set_ai_context(ai_context(false));
    cmp_pipe_->configure(b);
    note_ai_change(&b.scaling);
}

AiContext Engine::ai_context(bool main) const
{
    AiContext c;
    const auto &in = settings_.input;
    c.film = in.source + "|" + in.path + "|" + std::to_string(src_info_.width) + "x" + std::to_string(src_info_.height);
    c.fps = snap_frame_rate(src_info_.fps > 0 ? src_info_.fps : 24.0);
    const DisplayMode m = sink_->mode();
    c.out_w = m.width;
    c.out_h = m.height;
    c.blocked = game_active_ ? "game mode" : in.source == "kodi" ? "not used for Kodi's menus" : in.source == "patterns" ? "not used for set-up patterns" : "";
    c.deadline = sink_->realtime() && !bypass_.ai_limit;
    c.main = main;
    return c;
}

// After the pipelines took new settings (side_b: the comparison's scaling, if
// it has a pipeline of its own). Film frames are made as they arrive, so while
// the picture is held a change would only show later, and a comparison would
// lack side B: read the held frames again.
void Engine::note_ai_change(const ScalingSettings *side_b)
{
    const std::string a = ai_choice(settings_.scaling), b = side_b ? ai_choice(*side_b) : a;
    alt_wanted_ = b != a;
    if (!alt_wanted_) {
        for (auto &w : alt_pool_)
            pl_tex_destroy(ctx_->gpu(), &w.tex);
        alt_pool_.clear();
        pl_tex_destroy(ctx_->gpu(), &synth_alt_.tex);
    }
    const std::string made = a + "\n" + b;
    if (made == ai_made_)
        return;
    ai_made_ = made;
    if (const FrameRecord *r = find(last_step_.a); r && frozen_ && source_ && source_->can_seek() && !reopen_) {
        seek_to_ = r->pts;
        seek_req_ = true;
        reread_ = true;
    }
}

void Engine::apply_settings_if_changed()
{
    uint64_t v = settings_version_.load();
    if (v == applied_version_)
        return;
    bool interp_wanted = false;
    Settings held;
    {
        auto lk = lock_timed(settings_m_, &PresentTimings::wait_settings);
        held = held_valid_ ? held_ : pending_;
        if (pending_.log_level != settings_.log_level) {
            set_log_level(parse_log_level(pending_.log_level));
            debug_since_ = log_level() == LogLevel::Debug ? clk::now() : clk::time_point{};
            KLOGI("engine", "log level: %s", log_level_name(log_level()));
        }
        settings_ = pending_;
        interp_wanted = settings_.interp.enabled; // before the debug bypass: a bypass is an A/B, not a new rate
        // Debug bypasses act on an effective copy.
        if (bypass_.tonemap) settings_.tonemap.enabled = false;
        if (bypass_.lut) settings_.calibration.enabled = false;
        if (bypass_.interp) settings_.interp.enabled = false;
        if (bypass_.warp) {
            settings_.geometry.enabled = false;
            if (settings_.aspect.mode == "nls") settings_.aspect.mode = "fit";
        }
        // Set-up patterns fill the frame and must stay exact: no bar detection
        // (a black background is not a letterbox) and no detail enhancement.
        if (settings_.input.source == "patterns") {
            settings_.aspect.auto_detect = false;
            settings_.aspect.lock = "auto";
            settings_.tonemap.contrast_recovery = 0.0f;
        }
        // Kodi's menus: shown whole and as they are drawn. No bar detection
        // (dark menus are not letterboxes), no stretching to the screen shape,
        // no motion, no look-ahead (menus must answer the remote at once).
        if (settings_.input.source == "kodi") {
            settings_.aspect.auto_detect = false;
            settings_.aspect.lock = "auto";
            settings_.aspect.mode = "fit";
            settings_.tonemap.contrast_recovery = 0.0f;
            settings_.tonemap.lookahead_frames = 0;
            settings_.interp.enabled = false;
            interp_wanted = false;
        }
        // A new film: its tracks are chosen afresh.
        const bool new_film = pending_.input.path != open_input_.path || pending_.input.source != open_input_.source;
        // ...and an aspect lock ends, unless it is to stay. Another virtual
        // input on the same port counts too.
        if (new_film || pending_.input.selected != locked_selected_) {
            const bool first = !locked_selected_seen_;
            locked_selected_ = pending_.input.selected;
            locked_selected_seen_ = true;
            if (!first || new_film) {
                aspect_lock_.reset();
                if (!pending_.aspect.lock_keep && pending_.aspect.lock != "auto") {
                    KLOGI("engine", "aspect lock off (another film or input)");
                    doc_.aspect.lock = pending_.aspect.lock = settings_.aspect.lock = "auto";
                }
                shown_lock_ = lock_text(settings_.aspect); // no message for this
            }
        }
        if (new_film) {
            doc_.audio.track = pending_.audio.track = settings_.audio.track = -1;
            doc_.subtitles.track = pending_.subtitles.track = settings_.subtitles.track = -1;
        }
    }
    applied_version_ = v;
    // Say so on the screen when the lock changed (a remote button, a control system).
    if (std::string lt = lock_text(settings_.aspect); lt != shown_lock_) {
        if (source_ && settings_.input.source != "patterns" && settings_.input.source != "kodi") {
            KLOGI("engine", "%s", lt.c_str());
            toast_ = lt;
            toast_until_ = now() + 2.5;
        }
        shown_lock_ = lt;
    }
    update_remote();
    update_kodi_host();
    if (sound_ports_)
        sound_ports_->set_light(settings_.audio.light_ports);
    // Game mode: no look-ahead and no interpolation, so the picture leaves as
    // soon as it arrives. Auto: capture input above 30 fps (consoles, PCs).
    {
        const auto &gm = settings_.input.game_mode;
        const bool live_fast = is_capture_source(settings_.input.source) && src_info_.fps > 30.5;
        // Until the capture signal is known, stay as we are.
        bool game = gm == "on" || (gm == "auto" && (src_info_.provisional ? game_active_ : live_fast));
        if (game != game_active_)
            KLOGI("engine", "game mode %s", game ? "on" : "off");
        game_active_ = game;
        if (game) {
            settings_.tonemap.lookahead_frames = 0;
            settings_.interp.enabled = false;
            interp_wanted = false;
        }
        // The look-ahead is for the tone curve (HDR only) and Motion. A captured
        // picture that uses neither would only come later for it. (A film's
        // sound follows its picture, so there it costs nothing.)
        const bool curve_used = src_info_.hdr && settings_.tonemap.enabled;
        const bool skip = settings_.tonemap.lookahead_auto && !game && settings_.input.source != "kodi" &&
                          is_capture_source(settings_.input.source) && !src_info_.provisional && !curve_used &&
                          !settings_.interp.enabled && settings_.tonemap.lookahead_frames > 0;
        if (skip)
            settings_.tonemap.lookahead_frames = 0;
        if (lookahead_skipped_.exchange(skip) != skip)
            KLOGI("engine", "look-ahead %s", skip ? "off: nothing uses it (no HDR tone mapping, no motion)" : "as set");
        // Motion turned on or off, Output rate / Refresh / Upscale changed while
        // a film plays, or a capture source changed its rate or size: the
        // display mode follows.
        if (source_ && rate_for_interp_ >= 0 && !src_info_.provisional &&
            (rate_waiting_ || int(interp_wanted) != rate_for_interp_ || settings_.display.refresh_hz != rate_for_refresh_ ||
             src_info_.fps != rate_for_fps_ || int(settings_.scaling.upscale) != rate_for_upscale_ ||
             src_info_.width != rate_for_w_ || src_info_.height != rate_for_h_ ||
             (interp_wanted && settings_.interp.target_hz != rate_for_target_))) {
            const double before = out_hz_;
            const DisplayMode was = sink_->mode();
            pick_output_rate(interp_wanted);
            const DisplayMode now_mode = sink_->mode();
            if (std::fabs(out_hz_ - before) > 0.001 || now_mode.width != was.width || now_mode.height != was.height) {
                KLOGI("engine", "output %dx%d @ %.3f -> %dx%d @ %.3f Hz (motion %s, upscale %s)", was.width,
                      was.height, before, now_mode.width, now_mode.height, out_hz_, interp_wanted ? "on" : "off",
                      settings_.scaling.upscale ? "on" : "off");
                first_present_ = true; // restart the clock and refresh timing at the new mode
            }
        }
        // Display queue: frames rendered ahead of their refresh. Game mode keeps
        // it short: from a card, each picture is drawn in the refresh before its
        // own, where a refresh is long enough for that (not at 100 Hz and up).
        const int depth = !game ? settings_.output.queue_frames : quick_pick() && out_hz_ < 90 && !quick_slow_ ? 1 : 2;
        if (sink_ && depth != queue_depth_) {
            sink_->set_queue_depth(depth);
            queue_depth_ = depth;
            quick_late_.clear();
            quick_from_ = now();
        }
    }
    // Track changes on the open film.
    if (source_ && open_input_.source == "file" && !reopen_) {
        const auto &a = settings_.audio, &b = applied_audio_;
        if (a.track != b.track || a.languages != b.languages || a.device != b.device || a.screen != b.screen || a.passthrough != b.passthrough) {
            reopen_ = true; // a new audio decoder or output: reopen and continue where we were
            resume_at_ = position_.load();
        }
        const auto &s = settings_.subtitles, &o = applied_subs_;
        if (s.track != o.track || s.mode != o.mode || s.languages != o.languages)
            reselect_subtitles();
    }
    applied_subs_ = settings_.subtitles;
    applied_audio_ = settings_.audio;
    {
        const auto &a = settings_.input, &b = open_input_;
        if (source_ && (a.source != b.source || a.path != b.path || a.decklink_device != b.decklink_device ||
                        a.v4l2_device != b.v4l2_device || a.capture_signal != b.capture_signal ||
                        a.kodi_display != b.kodi_display || a.kodi_host != b.kodi_host ||
                        a.kodi_socket != b.kodi_socket))
            reopen_ = true;
        // Set-up patterns are drawn at the output size for one signal.
        if (source_ && a.source == "patterns" &&
            (a.pattern != b.pattern || a.pattern_signal != b.pattern_signal || a.pattern_level != b.pattern_level ||
             src_info_.width != settings_.display.width || src_info_.height != settings_.display.height))
            reopen_ = true;
    }
    pipeline_->set_ai_context(ai_context(true));
    pipeline_->configure(settings_);
    sink_->set_color(pipeline_->output_color());
    configure_compare(held);
    projector_.configure(settings_.projector);
    generator_.configure(settings_.calibration.generator == "resolve", settings_.calibration.generator_host,
                         settings_.calibration.generator_port);

    const auto &t = settings_.tonemap;
    PeakTrackerParams pp;
    pp.percentile = t.percentile;
    pp.min_peak_nits = t.min_peak_nits;
    pp.max_peak_nits = t.max_peak_nits;
    pp.smoothing_frames = t.smoothing_frames;
    pp.scene_low = t.scene_low;
    pp.scene_high = t.scene_high;
    pp.scene_window_frames = t.scene_window_frames;
    pp.lookahead = t.lookahead_frames;
    pp.brightness_stops = t.brightness;
    pp.memory_frames = tracker_memory_frames();
    // The scene target only means something to the Kestrel curve.
    pp.display_peak_nits = settings_.display.peak_nits;
    pp.target_strength = t.enabled && t.curve == "kestrel" ? t.scene_target : 0.0f;
    pp.bright_area_limit = t.bright_area_limit;
    pp.target_speed_stops = tracker_target_speed();
    pp.target_hold_stops = t.target_hold;
    tracker_.set_params(pp);

    BarDetectorParams bp;
    bp.threshold_pq = settings_.aspect.detect_threshold;
    bp.hold_frames = settings_.aspect.detect_hold_frames;
    bp.min_peak_pq = settings_.aspect.dark_frame_nits > 0 ? pq_from_nits(settings_.aspect.dark_frame_nits) : 0.0f;
    bars_.set_params(bp);

    {
        auto lk = lock_timed(flow_m_, &PresentTimings::wait_flow);
        const std::string backend = settings_.interp.flow_backend + "|" + settings_.interp.model_path + "|" +
                                    settings_.interp.ncnn_model_path;
        if (flow_backend_ != backend) {
            flow_backend_ = backend;
            flow_rebuild_ = true; // the worker rebuilds it before the next pair
        }
    }
    placed_ = false; // recompute placement
}

// Game mode from a capture card: the picture is chosen as late as possible.
// Not Kodi's menus, whose frames come as Kodi draws them, not at a steady rate.
bool Engine::quick_pick() const
{
    return game_active_ && delay_from(settings_.input.source) == DelayFrom::Card;
}

// ---- ingest lane ---------------------------------------------------------------

WorkingFrame Engine::take_working(std::vector<WorkingFrame> &pool)
{
    if (pool.empty())
        return {};
    WorkingFrame w = pool.back();
    pool.pop_back();
    return w;
}

// The film frame in the working format, and in the comparison's when that
// needs its own.
void Engine::make_frame(const pl_frame &pf, FrameRecord &rec, bool *ok)
{
    rec.working = take_working(pool_);
    *ok = pipeline_->make_working(pf, rec.working);
    if (*ok && alt_wanted_ && cmp_pipe_) {
        rec.alt = take_working(alt_pool_);
        if (!cmp_pipe_->make_working(pf, rec.alt))
            recycle(rec.alt, alt_pool_);
    }
    // AI upscaling went on, off or gave up: the frames waiting take the new
    // size, so no pair of frames ever mixes two.
    for (auto &r : recs_)
        if (*ok && r->working.scale != rec.working.scale && r->working.film_w() == rec.working.film_w() &&
            r->working.film_h() == rec.working.film_h())
            pipeline_->rescale_working(r->working, rec.working.scale);
}

void Engine::recycle(WorkingFrame &w, std::vector<WorkingFrame> &pool)
{
    if (w.tex && pool.size() < 8)
        pool.push_back(w);
    else
        pl_tex_destroy(ctx_->gpu(), &w.tex);
    w = {};
}

void Engine::recycle(FrameRecord &r)
{
    recycle(r.working, pool_);
    if (alt_wanted_)
        recycle(r.alt, alt_pool_);
    else
        pl_tex_destroy(ctx_->gpu(), &r.alt.tex);
}

FrameRecord *Engine::find(int64_t idx)
{
    for (auto &r : recs_)
        if (r->index == idx)
            return r.get();
    return nullptr;
}

std::unique_lock<std::mutex> Engine::lock_timed(std::mutex &m, double PresentTimings::*into)
{
    if (!pt_on_)
        return std::unique_lock<std::mutex>(m);
    std::unique_lock<std::mutex> lk(m, std::try_to_lock);
    if (!lk.owns_lock()) {
        auto t0 = clk::now();
        lk.lock();
        pt_.*into += ms_since(t0);
    }
    return lk;
}

bool Engine::ingest_one(bool block)
{
    if (eof_)
        return false;
    if (is_capture_source(open_input_.source))
        read_capture_stats();
    auto t0 = clk::now();
    bool eof = false;
    auto frame = source_->read(block ? 100 : 0, &eof);
    if (pt_on_) {
        pt_.read += ms_since(t0);
        if (frame) {
            pt_.queued = source_->queued_frames();
            pt_.bytes = frame->packet_bytes < 0 || pt_.bytes < 0 ? -1 : pt_.bytes + frame->packet_bytes;
        }
    }
    if (!frame) {
        if (eof) {
            eof_ = true;
            analyse_pending(true); // every frame measured before the look-ahead empties
            while (auto d = tracker_.flush())
                if (FrameRecord *r = find(int64_t(d->index)))
                    r->tone = *d;
        }
        return false;
    }

    auto rec = std::make_unique<FrameRecord>();
    rec->index = frame->index;
    rec->pts = frame->pts;
    rec->hdr = frame->hdr;
    {
        // A film's frames wait decoded until asked for: they start here.
        const double taken = steady_seconds();
        const double from = frame->arrived >= 0 ? std::min(frame->arrived, taken) : taken;
        rec->times = {from, std::clamp(frame->ready, from, taken), taken, 0};
    }
    pl_frame pf{};
    auto t_map = clk::now();
    const bool mapped = frame->map(ctx_->gpu(), &pf);
    if (pt_on_)
        pt_.map += ms_since(t_map);
    if (!mapped) {
        KLOGW("engine", "cannot map frame %lld", (long long)rec->index);
        counters_.dropped++;
        return true;
    }
    if (rec->hdr) {
        // What the stream says about itself (shown in the status; the curve
        // uses Kestrel's own measurement, not these).
        const pl_hdr_metadata &h = pf.color.hdr;
        if (h.max_luma != src_meta_.max_luma || h.max_cll != src_meta_.max_cll || h.max_fall != src_meta_.max_fall) {
            {
                auto lk = lock_timed(status_m_, &PresentTimings::wait_status);
                src_meta_ = h;
            }
            KLOGI("engine", "HDR metadata: mastering %.0f nits, MaxCLL %.0f, MaxFALL %.0f (for information: "
                            "tone mapping measures each frame)", h.max_luma, h.max_cll, h.max_fall);
        }
    }
    auto t_mw = clk::now();
    bool ok = false;
    make_frame(pf, *rec, &ok);
    frame->unmap(ctx_->gpu(), &pf);
    frame.reset();
    if (pt_on_)
        pt_.make_working += ms_since(t_mw);
    if (!ok) {
        counters_.render_errors++;
        recycle(*rec);
        return true;
    }
    if (is_capture_source(settings_.input.source)) {
        // Chosen late: the time it was ready, not when this loop came round to it.
        clock_.observe_arrival(rec->pts, quick_pick() ? now() - steady_seconds() + rec->times.ready : now());
        last_arrival_ = clk::now();
        no_signal_shown_ = false;
        // The source changed format (resolution, rate, HDR): status, game mode
        // and the display rate follow, and the clock starts again.
        const SourceInfo si = source_->info();
        if (si.provisional != src_info_.provisional || si.width != src_info_.width || si.height != src_info_.height || std::fabs(si.fps - src_info_.fps) > 0.001 ||
            src_info_.hdr != rec->hdr) {
            KLOGI("engine", "%s: now %dx%d %.3f Hz %s", si.description.c_str(), si.width, si.height, si.fps,
                  rec->hdr ? "HDR" : "SDR");
            // The first real format counts even when it is the one guessed.
            const bool rate_changed = si.provisional != src_info_.provisional ||
                                      std::fabs(si.fps - src_info_.fps) > 0.001;
            const bool hdr_changed = src_info_.hdr != rec->hdr;
            const bool size_changed = si.width != src_info_.width || si.height != src_info_.height;
            {
                auto lk = lock_timed(status_m_, &PresentTimings::wait_status);
                src_info_ = si;
                src_info_.hdr = rec->hdr;
            }
            if (rate_changed || size_changed)
                quick_slow_ = false; // another load: try the short queue again
            if (rate_changed || size_changed || hdr_changed)
                settings_version_++; // re-evaluates game mode, the look-ahead and the output mode
        }
        if (signal_lost_.exchange(false)) {
            const SourceInfo si = source_->info();
            KLOGI("engine", "%s: signal back: %dx%d %.3f Hz %s", si.description.c_str(), si.width, si.height,
                  si.fps, rec->hdr ? "HDR" : "SDR");
        }
    }

    // Small copies for measurement, motion and the web UI's picture. They come
    // back from the GPU while the loop goes on; analyse_pending() uses them.
    auto t_st = clk::now();
    const int aw = 384, ah = std::max(2, int(std::lround(384.0 * rec->working.height / rec->working.width)));
    analyzer_->start(Analyzer::Kind::Measure, rec->working, aw, ah, rec->rb_measure);
    if (settings_.interp.enabled && settings_.interp.mode == "flow") {
        const int fw = settings_.interp.flow_width & ~1;
        const int fh = std::max(16, int(std::lround(double(fw) * rec->working.height / rec->working.width)) & ~1);
        analyzer_->start(Analyzer::Kind::Flow, rec->working, fw, fh, rec->rb_flow);
    }
    {
        const int64_t now = steady_ms();
        const int pw = preview_w_.load();
        if (pw > 0 && now - preview_asked_ms_.load() < 3000 && now - preview_done_ms_ >= preview_every_ms_.load()) {
            const int ph = std::max(2, int(std::lround(double(pw) * rec->working.height / rec->working.width)));
            if (analyzer_->start(Analyzer::Kind::Preview, rec->working, pw, ph, rec->rb_preview))
                preview_done_ms_ = now;
        }
    }
    rec->ingest_ms = ms_since(t0);
    rec->times.ingested = steady_seconds();
    if (pt_on_) {
        pt_.starts += ms_since(t_st);
        pt_.ingest += rec->ingest_ms;
        pt_.ingested++;
    }
    recs_.push_back(std::move(rec));
    analyse_pending(false);
    return true;
}

bool Engine::analyse_pending(bool wait)
{
    bool any = false;
    for (auto &rp : recs_) {
        FrameRecord *rec = rp.get();
        if (rec->analysed)
            continue;
        // In order: the bar detector and the peak tracker see frames one by one.
        if (!wait && !(analyzer_->ready(rec->rb_measure) && analyzer_->ready(rec->rb_flow) &&
                       analyzer_->ready(rec->rb_preview)))
            break;
        analyse(*rec);
        any = true;
    }
    return any;
}

void Engine::analyse(FrameRecord &r)
{
    FrameRecord *rec = &r;
    rec->analysed = true;
    auto t1 = clk::now();

    // Measurements.
    AnalysisImage img;
    std::vector<float> px;
    const int mw = rec->rb_measure.width(), mh = rec->rb_measure.height(); // take() clears them
    auto t_tk = clk::now();
    const bool measured = analyzer_->take(rec->rb_measure, px);
    if (pt_on_)
        pt_.take += ms_since(t_tk);
    auto t_ms = clk::now();
    if (measured) {
        img.width = mw;
        img.height = mh;
        img.rgba = std::move(px);
        rec->stats = measure_frame(img);
        rec->stats.index = uint64_t(rec->index);
    }
    if (pt_on_)
        pt_.measure += ms_since(t_ms);
    rec->area = settings_.aspect.auto_detect ? bars_.update(rec->stats) : ActiveArea{};
    // Measure the picture only: black bars (and subtitles in them) would dilute
    // the average and let fewer bright pixels set the peak.
    if (img.width > 0 && (rec->area.top > 0 || rec->area.bottom > 0 || rec->area.left > 0 || rec->area.right > 0)) {
        MeasureOptions mo;
        mo.bar_top = rec->area.top;
        mo.bar_bottom = rec->area.bottom;
        mo.bar_left = rec->area.left;
        mo.bar_right = rec->area.right;
        auto t_mp = clk::now();
        measure_picture(img, mo, rec->stats);
        if (pt_on_)
            pt_.measure += ms_since(t_mp);
    }
    if (tracker_.params().memory_frames != tracker_memory_frames() ||
        tracker_.params().target_speed_stops != tracker_target_speed()) { // the source's rate changed
        PeakTrackerParams tp = tracker_.params();
        tp.memory_frames = tracker_memory_frames();
        tp.target_speed_stops = tracker_target_speed();
        tracker_.set_params(tp);
    }
    // More than one when the look-ahead became shorter (game mode, the setting).
    for (auto d = tracker_.push(rec->stats); d; d = tracker_.overdue()) {
        if (d->index == uint64_t(rec->index))
            rec->tone = *d;
        else if (FrameRecord *r2 = find(int64_t(d->index)))
            r2->tone = *d;
    }

    // Motion copy: pair it with the previous frame.
    if (rec->rb_flow.pending()) {
        const int fw = rec->rb_flow.width(), fh = rec->rb_flow.height();
        // Both reused frame to frame (see flow_img_spare_): new multi-MB buffers
        // every frame meant mmap/munmap and page faults every frame.
        static thread_local std::vector<float> fpx;
        std::shared_ptr<FlowImage> fi;
        {
            auto lk = lock_timed(flow_m_, &PresentTimings::wait_flow);
            if (!flow_img_spare_.empty()) {
                fi = std::move(flow_img_spare_.back());
                flow_img_spare_.pop_back();
            }
        }
        if (!fi)
            fi = std::make_shared<FlowImage>();
        auto t_tf = clk::now();
        const bool took = analyzer_->take(rec->rb_flow, fpx);
        if (pt_on_)
            pt_.take += ms_since(t_tf);
        if (took) {
            auto t_fr = clk::now();
            Analyzer::flow_from_rgba(fpx, fw, fh, *fi);
            if (pt_on_)
                pt_.flow_rgba += ms_since(t_fr);
            rec->flow_img = fi;
            FrameRecord *prev = nullptr;
            for (auto &q : recs_)
                if (q->index + 1 == rec->index)
                    prev = q.get();
            if (prev && prev->flow_img && !prev->flow_requested) {
                auto lk = lock_timed(flow_m_, &PresentTimings::wait_flow);
                if (prev->flow_img->width == fi->width && prev->flow_img->height == fi->height) {
                    flow_jobs_.push_back({prev->index, prev->flow_img, fi});
                    flow_pending_++;
                } else {
                    // Across a flow_width change (or a new film shape) the previous
                    // copy is the old size, and estimators read both pictures at the
                    // size of the first. That pair gets no motion, as if its estimate
                    // had failed, so nothing waits for it: it shows real frames.
                    flow_done_[prev->index] = nullptr;
                    flow_cv_.notify_all();
                }
                prev->flow_requested = true;
                prev->flow_img.reset();
                flow_cv_.notify_one();
            }
        }
    }

    // The web UI's picture.
    AnalysisImage preview;
    if (rec->rb_preview.pending()) {
        preview.width = rec->rb_preview.width();
        preview.height = rec->rb_preview.height();
        auto t_tp = clk::now();
        if (!analyzer_->take(rec->rb_preview, preview.rgba)) // after reading the size: take() clears it
            preview = {};
        if (pt_on_)
            pt_.take += ms_since(t_tp);
    }
    double t_analysis = ms_since(t1);
    if (pt_on_) {
        pt_.analyse += t_analysis;
        pt_.analysed++;
    }

    {
        auto lk = lock_timed(status_m_, &PresentTimings::wait_status);
        counters_.ingested++;
        avg(times_.ingest, rec->ingest_ms);
        avg(times_.analysis, t_analysis);
        for (GpuStage g : {GpuStage::Upload, GpuStage::Upscale, GpuStage::Measure})
            avg(times_.gpu[int(g)], ctx_->take_gpu_ns(g) / 1e6);
        last_stats_ = rec->stats;
        last_img_ = img;
        if (preview.width > 0)
            last_preview_ = std::move(preview);
    }
}

// ---- analysis lane ---------------------------------------------------------------

void Engine::flow_worker()
{
    constexpr size_t kSpareFields = 4;
    constexpr size_t kSpareImages = 4;
    std::vector<std::shared_ptr<FlowField>> retired;
    for (;;) {
        FlowJob job;
        bool rebuild = false;
        {
            std::unique_lock<std::mutex> lk(flow_m_);
            flow_cv_.wait(lk, [&] { return stop_ || !flow_jobs_.empty() || !flow_retired_.empty(); });
            if (stop_)
                break;
            retired.swap(flow_retired_);
            if (flow_jobs_.empty()) {
                // Only motion to let go of (a seek or a stop handed back a batch).
                lk.unlock();
                retired.clear();
                continue;
            }
            // Behind? Drop pairs the picture has already passed (real time only).
            const int64_t from = flow_needed_from_.load();
            int skipped = 0;
            while (from >= 0 && flow_jobs_.size() > 1 && flow_jobs_.front().index < from) {
                flow_jobs_.pop_front();
                flow_pending_--;
                skipped++;
            }
            if (skipped) {
                flow_skipped_ += skipped;
                KLOGD("flow", "skipped %d pair(s) already shown", skipped);
            }
            job = flow_jobs_.front();
            flow_jobs_.pop_front();
            rebuild = flow_rebuild_;
            flow_rebuild_ = false;
        }
        // Motion the picture has passed: keep a few fields to fill again, free
        // the rest here, never on the present thread.
        for (auto &f : retired) {
            if (f.use_count() > 1)
                f.reset(); // another holder is in this batch (or still on screen)
            else if (flow_spare_.size() < kSpareFields)
                flow_spare_.push_back(std::move(f));
        }
        retired.clear();
        // Fixed-size estimators (RIFE on TensorRT / ncnn) reject other sizes, so a
        // new film with another shape, or a new flow_width, needs a new one too.
        if (!flow_est_ || rebuild || job.a->width != flow_est_w_ || job.a->height != flow_est_h_) {
            InterpSettings is;
            {
                std::lock_guard<std::mutex> sl(settings_m_);
                is = pending_.interp;
            }
            // A pair copied before a flow_width change is the old size. Building
            // for it would pair the new model with the old size (a fixed-size
            // engine refuses it and falls back to the CPU estimator), then build
            // again for the next pair. Give it no motion and build once, for the
            // first pair at the new width.
            if (job.a->width != (is.flow_width & ~1)) {
                std::lock_guard<std::mutex> lk(flow_m_);
                flow_done_[job.index] = nullptr;
                flow_rebuild_ = flow_rebuild_ || rebuild;
                flow_pending_--;
                flow_cv_.notify_all();
                continue;
            }
            // Built without holding flow_m_: loading a model can take seconds and
            // the ingest lane must keep queueing pairs meanwhile.
            flow_est_.reset();
            flow_est_ = make_flow_estimator(is, job.a->width, job.a->height);
            flow_est_w_ = job.a->width;
            flow_est_h_ = job.a->height;
            KLOGI("flow", "motion estimator: %s at %dx%d", flow_est_->name(), flow_est_w_, flow_est_h_);
        }
        auto t0 = clk::now();
        std::shared_ptr<FlowField> field;
        if (!flow_spare_.empty()) {
            field = std::move(flow_spare_.back());
            flow_spare_.pop_back();
            // Empty but keeping capacity: estimators resize() what they fill, and
            // one that fills less (cpu-lk has no mid/mask) must not leave old motion.
            field->width = field->height = 0;
            for (auto *v : {&field->fwd, &field->bwd, &field->mid0, &field->mid1, &field->mask})
                v->clear();
        } else {
            field = std::make_shared<FlowField>();
        }
        bool ok = flow_est_->estimate(*job.a, *job.b, *field);
        PairMotion pm;
        if (ok) {
            const FlowStats st = measure_flow(*field);
            pm.inconsistent = st.inconsistent;
            pm.widths_per_frame = field->width > 0 ? st.speed / float(field->width) : 0.0f;
            pm.match = motion_match(*job.a, *job.b, *field);
            KLOGD("flow", "pair %lld: %.1f%% inconsistent, speed %.2f flow px, match %.2f", (long long)job.index,
                  100.0 * st.inconsistent, st.speed, pm.match);
        }
        double ms = ms_since(t0);
        if (!ok && flow_spare_.size() < kSpareFields)
            flow_spare_.push_back(std::move(field));
        std::lock_guard<std::mutex> lk(flow_m_);
        flow_done_[job.index] = ok ? std::move(field) : nullptr;
        if (ok)
            flow_stats_[job.index] = pm;
        // The pair's first picture is done with (the second is the next pair's
        // first): hand it back to analyse() to fill again.
        if (job.a.use_count() == 1 && flow_img_spare_.size() < kSpareImages)
            flow_img_spare_.push_back(std::move(job.a));
        flow_pending_--;
        flow_ms_ = flow_ms_ == 0 ? ms : flow_ms_ * 0.9 + ms * 0.1;
        flow_cv_.notify_all();
    }
    flow_spare_.clear();
    // Destroyed on the thread that made it (GPU runtimes such as CUDA prefer it).
    flow_est_.reset();
}

void Engine::retire_flow(std::shared_ptr<FlowField> &f)
{
    if (f)
        flow_retired_.push_back(std::move(f));
    f.reset();
}

// ---- present lane ----------------------------------------------------------------

void Engine::drop_before(int64_t idx)
{
    std::unique_lock<std::mutex> lk;
    while (!recs_.empty() && recs_.front()->index < idx) {
        auto &r = recs_.front();
        recycle(*r);
        r->gpu_flow.destroy(ctx_->gpu());
        if (r->flow) {
            if (!lk.owns_lock())
                lk = lock_timed(flow_m_, &PresentTimings::wait_flow);
            retire_flow(r->flow);
        }
        recs_.pop_front();
    }
    if (!lk.owns_lock())
        lk = lock_timed(flow_m_, &PresentTimings::wait_flow);
    for (auto it = flow_done_.begin(); it != flow_done_.end();) {
        if (it->first < idx) {
            retire_flow(it->second);
            it = flow_done_.erase(it);
        } else {
            ++it;
        }
    }
    // Keep a few earlier pairs: adaptive smoothness looks back to ramp out after a pan.
    for (auto it = flow_stats_.begin(); it != flow_stats_.end();)
        it = it->first < idx - 8 ? flow_stats_.erase(it) : std::next(it);
    for (auto it = film_pairs_.begin(); it != film_pairs_.end();)
        it = it->first < idx - 8 ? film_pairs_.erase(it) : std::next(it);
    for (auto it = smooth_pairs_.begin(); it != smooth_pairs_.end();)
        it = it->first < idx - 8 ? smooth_pairs_.erase(it) : std::next(it);
}

double Engine::upload_ahead(int64_t from, bool wanted)
{
    if (!wanted) {
        upload_credit_ = 0;
        return 0;
    }
    // Pairs from the one on screen up to a few ahead: their motion is usually
    // ready long before (look-ahead), so a texture or so per refresh keeps up
    // without any one refresh carrying a whole pair's worth (about 10 MB at
    // 960x540). The rate has to cover the source: at 24 -> 60 a pair lasts
    // 2.5 refreshes and needs 3 textures with RIFE's mask, so one a refresh
    // falls half a texture behind every pair. Send what the source needs plus
    // a quarter (at least one when any is waiting), never more than two in
    // one refresh.
    constexpr int kAhead = 3;
    const bool want_mid = settings_.interp.occlusion_mask;
    const double fps = src_info_.fps > 0 ? src_info_.fps : 24.0;
    const double per_refresh = out_hz_ > 0 ? 1.25 * (want_mid ? 3 : 2) * fps / out_hz_ : 1.0;
    upload_credit_ = std::min(upload_credit_ + per_refresh, std::max(2.0, std::ceil(per_refresh)));
    // At least one a refresh whenever something is waiting (the motion may
    // only just have arrived); the rate decides when a second one goes too.
    int budget = std::max(1, int(upload_credit_));
    double ms = 0;
    for (int64_t i = from; i <= from + kAhead && budget > 0; i++) {
        FrameRecord *r = find(i);
        if (!r)
            continue;
        if (!r->flow) {
            auto lk = lock_timed(flow_m_, &PresentTimings::wait_flow);
            auto it = flow_done_.find(i);
            if (it == flow_done_.end())
                break; // in order: later pairs aren't ready either
            r->flow = it->second;
        }
        if (!r->flow || !r->flow->valid())
            continue;
        auto t0 = clk::now();
        int sent = 0;
        upload_flow(*ctx_, *r->flow, r->gpu_flow, want_mid, budget, &sent);
        if (sent) {
            ms += ms_since(t0);
            budget -= sent;
            upload_credit_ = std::max(0.0, upload_credit_ - sent);
        }
    }
    return ms;
}

bool Engine::honours_cut(const PairMotion *motion) const
{
    const float need = settings_.interp.cut_match;
    if (need >= 1.0f || !motion || !std::isfinite(motion->match))
        return true;
    return motion->match < need;
}

float Engine::adaptive_strength(int64_t a, double fps)
{
    constexpr int R = 3; // pairs: an eighth of a second at 24 fps, each side
    constexpr int T = 2; // distrust spreads less far: a third of a frame per pair
    const float fail = settings_.interp.flow_fail / 100.0f;
    const bool adapt = settings_.interp.adapt_seconds > 0;
    const bool whole = adapt && settings_.interp.adapt_whole;
    std::vector<float> f(2 * R + 1, -1.0f), tr(2 * T + 1, -1.0f);
    auto lk = lock_timed(flow_m_, &PresentTimings::wait_flow);
    // Frame i starts a new shot (pair i - 1 ends on it).
    auto is_cut = [&](int64_t i) {
        const FrameRecord *r = find(i);
        if (!r || !r->tone || !r->tone->scene_cut)
            return false;
        auto it = flow_stats_.find(i - 1);
        return honours_cut(it != flow_stats_.end() ? &it->second : nullptr);
    };
    auto factor = [&](int64_t p) -> float {
        auto it = flow_stats_.find(p);
        if (it == flow_stats_.end() || (fail < 1.0f && it->second.inconsistent > fail))
            return -1.0f;
        return adapt_factor(float(it->second.widths_per_frame * fps), settings_.interp.adapt_seconds);
    };
    // Feed the shot latch each pair once, in order, up to T + 1 ahead of this
    // one (so smoothing can ease out before a shot turns to film, and pair a + T
    // is settled: a lone bad pair is told from a cut by the pair after it).
    // Start over after a seek back or a jump past what is still kept.
    if (latch_next_ < 0 || latch_next_ > a + T + 2 || latch_next_ < a - 8) {
        shot_latch_.reset();
        film_pairs_.clear();
        speed_latch_.reset();
        smooth_pairs_.clear();
        latch_next_ = a;
    }
    if (!whole) {
        speed_latch_.reset();
        smooth_pairs_.clear();
    }
    // This pair's speed and those measured after it in the shot (SpeedLatch).
    // Unknown where the motion failed its check or runs across a cut.
    auto speeds_from = [&](int64_t p) {
        std::vector<float> v;
        for (int64_t q = p; q < p + SpeedLatch::start_pairs && (q == p || !is_cut(q)); q++) {
            auto it = flow_stats_.find(q);
            if (it == flow_stats_.end())
                break;
            const bool ok = !is_cut(q + 1) && !(fail < 1.0f && it->second.inconsistent > fail);
            v.push_back(ok ? float(it->second.widths_per_frame * fps) : std::numeric_limits<float>::quiet_NaN());
        }
        return v;
    };
    while (latch_next_ <= a + T + 1) {
        const int64_t p = latch_next_;
        auto it = flow_stats_.find(p);
        if (it == flow_stats_.end()) {
            if (p >= a)
                break; // not measured yet
            latch_next_++; // never will be (skipped): the shot keeps its state
            continue;
        }
        bool prev_cut = false;
        film_pairs_[p] = shot_latch_.feed(is_cut(p), it->second.inconsistent, fail, &prev_cut, it->second.match);
        if (prev_cut)
            film_pairs_[p - 1] = ShotLatch::Cut;
        if (whole) {
            // A cut found by motion alone (the pair before) starts a shot too.
            auto before = film_pairs_.find(p - 1);
            const bool fresh = is_cut(p) || (before != film_pairs_.end() && before->second == ShotLatch::Cut);
            smooth_pairs_[p] = speed_latch_.feed(fresh, speeds_from(p), 1.0f / settings_.interp.adapt_seconds);
        }
        latch_next_++;
    }
    auto verdict = [&](int64_t p) {
        auto it = film_pairs_.find(p);
        return it == film_pairs_.end() ? -1 : int(it->second);
    };
    auto trust = [&](int64_t p) -> float {
        const int v = verdict(p);
        return v < 0 ? -1.0f : v == ShotLatch::Smooth ? 1.0f : 0.0f;
    };
    // A cut found by motion alone (ShotLatch): real frames, and no easing across it.
    if (verdict(a) == ShotLatch::Cut)
        return 0.0f;
    // Outward from the current pair, never past a cut (pair p ends at frame p + 1).
    f[R] = factor(a);
    tr[T] = trust(a);
    for (int k = 1; k <= R && !is_cut(a + k) && verdict(a + k) != ShotLatch::Cut; k++) {
        f[size_t(R + k)] = factor(a + k);
        if (k <= T)
            tr[size_t(T + k)] = trust(a + k);
    }
    for (int k = 1; k <= R && !is_cut(a - k + 1) && verdict(a - k) != ShotLatch::Cut; k++) {
        f[size_t(R - k)] = factor(a - k);
        if (k <= T)
            tr[size_t(T - k)] = trust(a - k);
    }
    if (whole) {
        auto it = smooth_pairs_.find(a);
        if (!(it != smooth_pairs_.end() ? it->second : speed_latch_.smooth))
            return 0.0f;
        return distrust_ramp(tr, T);
    }
    return (adapt ? ramp_factor(f, R) : 1.0f) * distrust_ramp(tr, T);
}

bool Engine::same_shot(int64_t a)
{
    if (auto it = film_pairs_.find(a); it != film_pairs_.end() && it->second == ShotLatch::Cut)
        return false;
    auto lk = lock_timed(flow_m_, &PresentTimings::wait_flow);
    auto it = flow_stats_.find(a);
    if (it == flow_stats_.end() || !std::isgreaterequal(it->second.match, ShotLatch::low_match))
        return false;
    const FrameRecord *b = find(a + 1);
    return b && b->tone && (!b->tone->scene_cut || !honours_cut(&it->second));
}

bool Engine::present_one()
{
    auto t_frame = clk::now();
    // Diagnostics: per-stage timings while a trace is open, nothing otherwise.
    pt_on_ = trace_on_.load(std::memory_order_relaxed);
    if (pt_on_) {
        pt_ = {};
        if (pt_end_ != clk::time_point{})
            pt_.between = std::chrono::duration<double, std::milli>(t_frame - pt_end_).count();
        if (diag_src_ != source_.get() && source_) {
            source_->set_diagnostics(true);
            diag_src_ = source_.get();
        }
    } else {
        pt_end_ = {};
        if (diag_src_) {
            if (diag_src_ == source_.get())
                source_->set_diagnostics(false);
            diag_src_ = nullptr;
        }
    }
    // Debug logging left on goes back to info after log_debug_hours.
    if (debug_since_ != clk::time_point{} && settings_.log_debug_hours > 0 &&
        t_frame - debug_since_ > std::chrono::duration<double>(settings_.log_debug_hours * 3600.0)) {
        debug_since_ = {};
        KLOGI("engine", "debug logging on for %g h: back to info (log_debug_hours)", settings_.log_debug_hours);
        auto lk = lock_timed(settings_m_, &PresentTimings::wait_settings);
        set_shared_locked([](Settings &s) { s.log_level = "info"; });
    }
    apply_settings_if_changed();
    // A capture asked for on the command line (offline runs are too quick for the socket).
    if (!opt_.tap_stage.empty() && !tap_cli_done_ && counters_.presented >= opt_.tap_after) {
        tap_stage_ = opt_.tap_stage;
        tap_path_ = opt_.tap_path;
        tap_pending_ = true;
        tap_cli_done_ = true;
    }
    const bool realtime = sink_->realtime();
    const double fps = snap_frame_rate(src_info_.fps > 0 ? src_info_.fps : 24.0);

    auto newest_decided = [&]() -> const FrameRecord * {
        for (auto it = recs_.rbegin(); it != recs_.rend(); ++it)
            if ((*it)->tone)
                return it->get();
        return nullptr;
    };

    // Start: fill the look-ahead before the first picture. A capture input on a
    // display may have no signal: don't block the loop waiting for one.
    const bool live_capture = realtime && is_capture_source(settings_.input.source);
    // How far behind the newest frame a picture is shown. Live input: the clock
    // is started with it, so start again when it changes (game mode, look-ahead
    // or the input's rate) even if the display keeps its rate. With game mode's
    // one frame there is never a next frame to make in-between frames towards.
    // Chosen late (quick_pick): the nearest frame to half a frame ago is the
    // newest one, once it is kFresh old. That margin keeps small differences in
    // arrival from showing one frame twice and skipping the next.
    constexpr double kFresh = 0.003;
    const bool quick = quick_pick() && live_capture;
    const double latency = quick ? 0.5 / fps + kFresh
                                 : (game_active_ ? 1 : settings_.tonemap.lookahead_frames + 2) / fps;
    if (!first_present_ && live_capture && !frozen_ && !paused_ && std::fabs(latency - clock_latency_) > 0.001)
        first_present_ = true;
    if (first_present_ && live_capture && !newest_decided() && !wait_for_signal())
        return true;
    if (first_present_) {
        while (!newest_decided() && !eof_ && !stop_) {
            ingest_one(true);
            analyse_pending(true); // starting: waiting for the GPU is fine
        }
        const FrameRecord *f = nullptr;
        for (auto &r : recs_)
            if (r->tone) { f = r.get(); break; }
        if (!f) {
            KLOGD("engine", "start: no decided frame (eof=%d stop=%d recs=%zu)", int(eof_), int(stop_.load()), recs_.size());
            return false;
        }
        ClockMode mode = !realtime                                  ? ClockMode::Virtual
                         : is_capture_source(settings_.input.source) ? ClockMode::Live
                         : src_info_.has_audio                      ? ClockMode::Audio
                                                                    : ClockMode::Wall;
        clock_latency_ = latency;
        quick_from_ = now();
        // Paused (a file opened or a seek made while paused): hold this picture.
        // The paused time still belongs to what was shown before, unless only
        // the output changed and it is within the frames kept; and the reset
        // set the clock going, which would run on under the still picture.
        double start = f->pts;
        if (frozen_) {
            // Read again for AI upscaling (note_ai_change): the same moment, also
            // between two frames when only the first is decided yet.
            const bool same = reread_ && frozen_t_ - start < 1.0;
            if (frozen_t_ > start && (same || frozen_t_ <= newest_decided()->pts))
                start = frozen_t_;
            frozen_t_ = start;
        }
        reread_ = false;
        clock_.reset(mode, start, now(), out_hz_, latency);
        // A live clock runs on arrivals. Give it those of the frames kept: with
        // enough of them decided the loop takes no new one until the clock
        // moves, and the clock would wait for a new one, for good.
        if (mode == ClockMode::Live) {
            const double to_now = now() - steady_seconds();
            for (auto &r : recs_)
                clock_.observe_arrival(r->pts, (quick ? r->times.ready : r->times.ingested) + to_now);
        }
        if (paused_)
            clock_.pause(now());
        refresh_.reset();
        phase_off_ = 0;
        {
            auto lk = lock_timed(status_m_, &PresentTimings::wait_status);
            delay_.reset();
        }
        delay_shown_ = -1;
        KLOGI("engine", "clock: %s", clock_name(mode));
    }

    // Game mode: wait for the screen's free buffer first, then choose. The other
    // way round, the chosen picture grows older during the wait (up to a refresh).
    double t_wait = 0;
    if (quick && !first_present_ && !frozen_ && !paused_) {
        auto t_r = clk::now();
        sink_->wait_ready();
        t_wait = ms_since(t_r);
    }

    double t = clock_.source_time(now(), source_->clock());
    // On a display, each frame is shown `queue_depth_ - 1` refreshes after it is
    // rendered (the queue is full in steady state). With the sound as master,
    // aim at the sound that will be heard then; and time every frame for its
    // own refresh rather than for the loop's wake-up (RefreshClock).
    if (realtime && clock_.mode() != ClockMode::Virtual && !clock_.paused() && !frozen_ && out_hz_ > 0) {
        if (clock_.mode() == ClockMode::Audio && queue_depth_ > 1)
            t += (queue_depth_ - 1) / out_hz_;
        const int64_t late_before = refresh_.late();
        t = refresh_.next(t, 1.0 / out_hz_, quick);
        if (pt_on_) {
            pt_.late = refresh_.late() != late_before;
            pt_.behind = refresh_.last_error();
        }
    } else {
        refresh_.reset();
    }
    if (frozen_) {
        if (step_requests_ > 0) {
            step_requests_--;
            frozen_t_ += 1.0 / out_hz_;
        }
        t = frozen_t_;
    } else {
        frozen_t_ = t;
    }

    // Keep decided frames ahead of the clock.
    const double need = t + 1.5 / fps;
    // With more refreshes than frames (24p at 60 Hz), take at most one frame a
    // refresh unless the frame due now has no decision yet. A frame's decision
    // comes refreshes later (its GPU copy, then the look-ahead), so without
    // this the loop kept taking frames until the cap, 3-4 at ~6 ms each, and
    // that refresh ran past its slot.
    const bool one_a_refresh = realtime && out_hz_ > 0 && fps < 0.75 * out_hz_;
    int taken = 0;
    for (int i = 0; !stop_; i++) {
        // Measurements whose GPU copies have arrived. Offline runs take every
        // copy at once (same frames, same order: deterministic); in real time
        // the loop waits for the GPU only when the frame due now has no tone
        // decision yet.
        const FrameRecord *nd = newest_decided();
        analyse_pending(!realtime || !nd || nd->pts < t);
        nd = newest_decided();
        if (nd && nd->pts >= need)
            break;
        if (eof_)
            break;
        if (realtime && i >= 4)
            break; // don't stall the refresh; count it below if we fell behind
        if (one_a_refresh && taken > 0 && nd && nd->pts >= t + 0.5 / fps)
            break; // ahead of the clock: the next refresh takes the next frame
        // Chosen late: the frame to show is here. One that came in meanwhile
        // can't be shown yet, and taking it too made this refresh late.
        if (quick && taken > 0 && nd && nd->pts >= t - 0.5 / fps)
            break;
        if (ingest_one(!realtime || !nd))
            taken++;
    }

    std::vector<double> times;
    std::vector<int64_t> idx;
    for (auto &r : recs_)
        if (r->tone) {
            times.push_back(r->pts);
            idx.push_back(r->index);
        }
    if (times.empty())
        return !eof_;
    if (eof_ && t > times.back() + 1.0 / fps && !frozen_)
        return false; // played everything
    // Capture gone quiet: within the grace time the last picture stays (a
    // source renegotiating HDR or its resolution); after it, start over as at
    // opening, which shows black and waits without blocking the loop.
    if (live_capture && !frozen_ && t > times.back() + 2.0 / fps &&
        std::chrono::duration<double>(clk::now() - last_arrival_).count() >= settings_.input.signal_grace_s) {
        flush_frames();
        tracker_.reset();
        bars_.reset();
        first_present_ = true;
        last_shown_ = -1;
        wait_for_signal();
        return true;
    }

    CadenceParams cp;
    cp.mode = interp_mode(settings_.interp);
    cp.strength = settings_.interp.strength;
    if (rate_slips(fps, out_hz_))
        cp.mode = InterpMode::Repeat; // a clock mismatch: real frames, an occasional repeat or skip
    const bool uneven = uneven_ratio(fps, out_hz_);
    cp.even = uneven && settings_.interp.even_motion;
    // Phase lock (real time): shift the cadence by at most half a grid step
    // (2.5x: a tenth of a frame, ~4 ms) so real frames land on refreshes. The
    // offset follows the measured residual smoothly, so a small steady offset
    // (seen: +0.025 of a frame, leaving many real frames at t ~ 0.03) is taken
    // out too, and a slow clock drift is followed without jumps.
    double t_plan = t;
    if (realtime && !frozen_ && cp.mode != InterpMode::Repeat && clock_.mode() != ClockMode::Virtual) {
        if (const int pts_per = cadence_points(fps, out_hz_); pts_per > 1) {
            const double grid = 1.0 / (fps * pts_per);
            phase_off_ = track_phase(phase_off_, phase_residual(t, times, pts_per), grid);
            t_plan = t + phase_off_;
        }
    }
    CadenceStep step;
    float strength = cp.strength;
    if (cp.mode != InterpMode::Repeat && (settings_.interp.adapt_seconds > 0 || settings_.interp.flow_fail < 100)) {
        // Plan at full strength to learn the pair, then pull the step toward the
        // real frame as much as that pair's motion asks (motion-adaptive), and
        // all the way in a shot whose motion can't be followed (ShotLatch).
        CadenceParams full = cp;
        full.strength = 1.0f;
        step = plan_step(t_plan, times, idx, full);
        if (step.synthesize()) {
            if (!realtime) {
                // Offline runs must not depend on timing: wait for the motion of
                // every pair queued so far (the look-ahead), as synthesis does.
                std::unique_lock<std::mutex> lk(flow_m_);
                flow_cv_.wait_for(lk, std::chrono::seconds(30), [&] { return flow_pending_ <= 0 || stop_.load(); });
            }
            strength = cp.strength * adaptive_strength(step.a, fps);
            step = with_strength(step, strength, cp.even);
        }
    } else {
        step = plan_step(t_plan, times, idx, cp);
    }
    // Film shown as film, evenly: the refresh in which the picture changes
    // shows both frames (interp.even_film). Never held on screen (paused).
    bool film_blend = false;
    if (uneven && settings_.interp.even_film && cp.mode == InterpMode::Flow && strength <= 0 && !frozen_) {
        CadenceParams full = cp;
        full.strength = 1.0f;
        CadenceStep raw = plan_step(t_plan, times, idx, full);
        const float share = raw.synthesize() ? film_share(raw.t, fps / out_hz_) : 0.0f;
        if (share > 0.02f && share < 0.98f && same_shot(raw.a)) {
            film_blend = true;
            step = raw;
            step.t = share;
        }
    }
    FrameRecord *A = find(step.a), *B = find(step.b);
    if (!A)
        return !eof_;
    if (step.a > last_shown_ + 1 && last_shown_ >= 0 && !step.synthesize())
        counters_.dropped += step.a - last_shown_ - 1;

    // Interpolate?
    const char *fallback = nullptr;
    bool synth = step.synthesize() && B && B != A;
    // A brightness cut stops interpolation at once unless the motion estimate
    // can show it was only light (interp.cut_match): then wait for it below.
    const bool cut_candidate = synth && !film_blend && B->tone && B->tone->scene_cut;
    const bool cut_checkable = cut_candidate && cp.mode == InterpMode::Flow && settings_.interp.cut_match < 1.0f;
    if (cut_candidate && !cut_checkable) {
        synth = false;
        fallback = "scene-cut";
    }
    bool cut_ignored = false;
    bool flow_used = false;
    double t_upload_now = 0; // motion uploaded on the spot because it wasn't ahead
    if (synth && !film_blend && cp.mode == InterpMode::Flow) {
        if (!A->flow) {
            auto lk = lock_timed(flow_m_, &PresentTimings::wait_flow);
            auto ready = [&] { return flow_done_.count(A->index) > 0; };
            if (!realtime)
                flow_cv_.wait_for(lk, std::chrono::seconds(30), [&] { return ready() || stop_.load(); });
            if (ready())
                A->flow = flow_done_[A->index];
        }
        if (A->flow && A->flow->valid()) {
            // Usually uploaded ahead (upload_ahead); whatever is left goes now.
            auto t_up = clk::now();
            int sent = 0;
            flow_used = upload_flow(*ctx_, *A->flow, A->gpu_flow, settings_.interp.occlusion_mask, 0, &sent);
            if (sent)
                t_upload_now = ms_since(t_up);
        }
        if (!flow_used) {
            synth = false;
            fallback = "flow-late";
            counters_.flow_late++;
        }
    }
    // The same held moment again (paused): already counted.
    const bool held = frozen_ && step.a == last_step_.a && step.t == last_step_.t;
    // Motion that could not be followed (a whip pan, a flash): like a cut.
    std::optional<PairMotion> motion;
    if (flow_used) {
        auto lk = lock_timed(flow_m_, &PresentTimings::wait_flow);
        if (auto it = flow_stats_.find(A->index); it != flow_stats_.end())
            motion = it->second;
    }
    if (cut_checkable) {
        if (synth && motion && !honours_cut(&*motion)) {
            cut_ignored = true;
            counters_.cuts_ignored += !held;
        } else {
            synth = false;
            fallback = "scene-cut"; // also when the motion came late: it was a cut either way
        }
    }
    if (synth && motion && settings_.interp.flow_fail < 100 &&
        motion->inconsistent * 100.0f > settings_.interp.flow_fail) {
        synth = false;
        fallback = "flow-fail";
        counters_.flow_failed += !held;
    }

    const FrameRecord *nearest = (step.t < 0.5f || !B) ? A : B;
    const WorkingFrame *show = &nearest->working;
    // The same moment from the comparison's own film frames, when it has them.
    const WorkingFrame *show_alt = alt_wanted_ && nearest->alt.tex ? &nearest->alt : nullptr;
    ToneDecision tone = nearest->tone ? *nearest->tone : ToneDecision{};
    double t_synth = 0;
    float still_used = 0; // flow pixels, for the synthset capture
    if (synth) {
        auto t0 = clk::now();
        SynthParams sp;
        sp.t = step.t;
        sp.confidence = settings_.interp.confidence;
        sp.use_mask = settings_.interp.occlusion_mask;
        sp.use_flow = cp.mode == InterpMode::Flow && !film_blend;
        sp.linear = film_blend;
        // Still areas keep the real frame (threshold in flow pixels).
        if (flow_used && A->working.width > 0)
            sp.still = settings_.interp.still_px * float(A->gpu_flow.width) / float(A->working.film_w());
        still_used = sp.still;
        if (synth_->run(A->working, B->working, flow_used ? &A->gpu_flow : nullptr, sp, synth_out_)) {
            show = &synth_out_;
            if (show_alt && A->alt.tex && B->alt.tex &&
                synth_->run(A->alt, B->alt, flow_used ? &A->gpu_flow : nullptr, sp, synth_alt_))
                show_alt = &synth_alt_;
            if (A->tone && B->tone) {
                tone.target_peak_nits = A->tone->target_peak_nits +
                                        (B->tone->target_peak_nits - A->tone->target_peak_nits) * step.t;
                if (A->tone->scene_target_nits > 0 && B->tone->scene_target_nits > 0) // in stops
                    tone.scene_target_nits =
                        std::exp2(std::log2(A->tone->scene_target_nits) +
                                  (std::log2(B->tone->scene_target_nits) - std::log2(A->tone->scene_target_nits)) * step.t);
                tone.frame_peak_nits = A->tone->frame_peak_nits;
            }
            (film_blend ? counters_.blended : counters_.synthesized)++;
        } else {
            counters_.render_errors++;
        }
        t_synth = ms_since(t0);
    }

    // Placement (only recomputed when the picture shape or settings change).
    const float frame_aspect = show->height > 0 ? float(show->width) / float(show->height) : 16.0f / 9.0f;
    const ActiveArea shown = aspect_lock_.update(settings_.aspect.lock, settings_.aspect.lock_ratio, nearest->area,
                                                 frame_aspect, nearest->pts);
    shown_ratio_ = shown.aspect(frame_aspect);
    if (!placed_ || !(shown == placed_area_) || placed_version_ != applied_version_) {
        PlacementInput pin;
        pin.src_w = show->film_w(); // film pixels, also when AI upscaling made it larger
        pin.src_h = show->film_h();
        pin.out_w = sink_->mode().width;
        pin.out_h = sink_->mode().height;
        pin.active = shown;
        AspectSettings aspect = settings_.aspect;
        // Whole pictures side by side: all of the picture, never cropped or stretched.
        if (settings_.compare.mode != "off" && settings_.compare.layout == "whole")
            aspect.mode = "fit";
        placement_ = compute_placement(pin, aspect, settings_.geometry);
        // Always kept current: subtitles can need the post pass at any time.
        pipeline_->update_warp(placement_, settings_.geometry, pin.out_w, pin.out_h);
        placed_area_ = shown;
        placed_version_ = applied_version_;
        placed_ = true;
    }

    // Debug taps of intermediate stages.
    if (tap_pending_) {
        if (tap_stage_ == "working")
            do_tap("working", nearest->working.tex, nearest->working.width, nearest->working.height);
        else if (tap_stage_ == "synth" && synth)
            do_tap("synth", synth_out_.tex, synth_out_.width, synth_out_.height);
        else if (tap_stage_ == "synthset" && synth && flow_used && A->flow && A->flow->valid() && B) {
            // Everything one synthesis step used, for checking a reimplementation
            // (tools/train/kestrel_synth.py): <path>.{a,b,out,fwd,bwd}.pfm + .json,
            // and {mid0,mid1,mask}.pfm when RIFE's mask was used
            const FlowField &f = *A->flow;
            auto flow_pfm = [&](const std::vector<float> &v, const std::string &p) {
                std::vector<float> rgb(size_t(f.width) * f.height * 3, 0.0f);
                for (size_t i = 0; i < size_t(f.width) * f.height; i++) {
                    rgb[i * 3] = v[i * 2];
                    rgb[i * 3 + 1] = v[i * 2 + 1];
                }
                return write_pfm(p, f.width, f.height, rgb);
            };
            const std::string &base = tap_path_;
            bool ok = save_tex(base + ".a.pfm", A->working.tex, A->working.width, A->working.height) &&
                      save_tex(base + ".b.pfm", B->working.tex, B->working.width, B->working.height) &&
                      save_tex(base + ".out.pfm", synth_out_.tex, synth_out_.width, synth_out_.height) &&
                      flow_pfm(f.fwd, base + ".fwd.pfm") && flow_pfm(f.bwd, base + ".bwd.pfm");
            // RIFE's midpoint motion and occlusion mask, when the synthesis used them.
            const bool mid = f.has_mid() && settings_.interp.occlusion_mask && A->gpu_flow.has_mid;
            if (mid) {
                std::vector<float> m2(f.mask.size() * 2, 0.0f);
                for (size_t i = 0; i < f.mask.size(); i++)
                    m2[i * 2] = f.mask[i];
                ok = ok && flow_pfm(f.mid0, base + ".mid0.pfm") && flow_pfm(f.mid1, base + ".mid1.pfm") &&
                     flow_pfm(m2, base + ".mask.pfm");
            }
            if (FILE *j = std::fopen((base + ".json").c_str(), "w")) {
                std::fprintf(j, "{\"t\": %.9g, \"confidence\": %.9g, \"mid_confidence\": %.9g, \"flow_linear\": %s, \"still\": %.9g, \"mid\": %s}\n",
                             step.t, std::max(settings_.interp.confidence, 1e-3f),
                             std::clamp(settings_.interp.confidence, 0.0f, 1.0f),
                             ctx_->flow_linear() ? "true" : "false", still_used, mid ? "true" : "false");
                std::fclose(j);
            }
            KLOGI("debug", "tap synthset (t=%.3f) -> %s.*: %s", step.t, base.c_str(), ok ? "ok" : "failed");
            tap_pending_ = false;
        }
        else if (tap_stage_ == "flow" && A->flow && A->flow->valid()) {
            const FlowField &f = *A->flow;
            std::vector<float> rgb(size_t(f.width) * f.height * 3, 0.0f);
            for (size_t i = 0; i < size_t(f.width) * f.height; i++) {
                rgb[i * 3] = f.fwd[i * 2];
                rgb[i * 3 + 1] = f.fwd[i * 2 + 1];
                rgb[i * 3 + 2] = std::hypot(f.fwd[i * 2] + f.bwd[i * 2], f.fwd[i * 2 + 1] + f.bwd[i * 2 + 1]);
            }
            bool ok = write_pfm(tap_path_, f.width, f.height, rgb);
            KLOGI("debug", "tap flow -> %s (%s; R,G = motion px, B = inconsistency)", tap_path_.c_str(),
                  ok ? "ok" : "failed");
            tap_pending_ = false;
        }
    }

    update_subtitles(t);
    update_osd();
    // Lens memory for the film's shape (sent on another thread).
    if (realtime && settings_.projector.type != "none") {
        // Locked: the locked shape, narrower too, and subtitles in a bar don't count.
        const bool locked = settings_.aspect.lock != "auto";
        ProjectorSettings pp = settings_.projector;
        if (settings_.aspect.lock == "ratio" && pp.follow == "film")
            pp.follow = "always";
        if (int mem = lens_.update(pp, locked ? shown_ratio_.load() : placement_.content_aspect, now()))
            projector_.recall(mem);
    }
    // Picture mode for the content: SDR or HDR, sent when the content type,
    // the choice or the projector changes (not again for every film).
    if (realtime && settings_.projector.type != "none") {
        const auto &pp = settings_.projector;
        const std::string want = src_info_.hdr ? pp.picture_mode_hdr : pp.picture_mode_sdr;
        const std::string key = pp.type + "|" + pp.host + "|" + want;
        if (!want.empty() && key != mode_sent_key_) {
            projector_.picture_mode(want);
            mode_sent_key_ = key;
        }
    }

    // Render and present.
    // `wait` is the time the screen took to hand over a buffer (on a display,
    // up to a refresh: that is pacing, not work); `render` is the work after it.
    auto t_w = clk::now();
    pl_frame target{};
    bool ok = sink_->begin(&target);
    t_wait += ms_since(t_w);
    auto t_r = clk::now();
    if (ok && sink_->realtime())
        fit_target_color(target);
    take_cpu_work(); // count only what the render call does
    CompareView cmp;
    if ((settings_.compare.mode == "held" || settings_.compare.mode == "upscaler") && cmp_pipe_) {
        cmp.b = cmp_pipe_.get();
        cmp.b_src = show_alt ? show_alt : show;
    } else if (settings_.compare.mode == "original" && cmp_pipe_) {
        cmp.b = cmp_pipe_.get();
        cmp.b_src = alt_wanted_ && nearest->alt.tex ? &nearest->alt : &nearest->working; // the film's own frame, never a made one
        cmp.unprocessed = true;
    } else if (settings_.compare.mode == "motion") {
        cmp.b = pipeline_.get();
        cmp.b_src = &nearest->working; // the real frame, where the left shows the made one
    }
    cmp.whole = settings_.compare.layout == "whole";
    cmp.split = settings_.compare.split;
    cmp.line = settings_.compare.line;
    ok = ok && pipeline_->render(*show, nearest->hdr, tone, placement_, target, cmp.b ? &cmp : nullptr);
    double t_render = ms_since(t_r);
    const double drawn = steady_seconds();
    if (ok && cmp.b && capture_wanted_)
        take_capture(target);
    const CpuWorkTally work = take_cpu_work();
    const double t_post = pipeline_->last_post_ms();
    note_slow_render(t_render, work, t_post);
    if (ok && tap_pending_ && tap_stage_ == "final")
        tap_final(target);
    auto t_p = clk::now();
    ok = ok && sink_->present();
    double t_present = ms_since(t_p);
    ctx_->end_frame();
    if (!ok)
        counters_.render_errors++;

    if (first_present_) {
        first_present_ = false;
        source_->set_paused(frozen_); // paused: no sound until playback resumes
    }
    if (!frozen_)
        clock_.advance_frame();
    // The next pairs' motion, a texture at a time, while this refresh is on screen.
    const double t_upload_ahead = upload_ahead(step.a, cp.mode == InterpMode::Flow && settings_.interp.enabled);
    if (!step.synthesize() || !synth)
        last_shown_ = nearest->index;
    else
        last_shown_ = A->index;
    if (realtime)
        flow_needed_from_ = step.a;

    // The delay of the moment on screen: a real frame, or one between two.
    const double part = show == &synth_out_ ? step.t : 0;
    const FrameRecord *shown_rec = part > 0 ? A : nearest;
    const double moment = double(shown_rec->index) + part;
    const bool time_delay = ok && realtime && !frozen_ && shown_rec->times.arrived >= 0 && moment != delay_shown_;
    if (time_delay)
        delay_shown_ = moment;

    {
        auto lk = lock_timed(status_m_, &PresentTimings::wait_status);
        if (time_delay)
            delay_.add(delay_parts(part > 0 ? between(A->times, B->times, part) : shown_rec->times, drawn,
                                   (t_synth + t_render) / 1000.0, delay_from(open_input_.source) == DelayFrom::Card ? 1.0 / fps : 0.0,
                                   sink_->shown_at() >= 0 ? std::max(0.0, sink_->shown_at() - drawn)
                                   : out_hz_ > 0          ? queue_depth_ / out_hz_
                                                          : 0.0),
                       drawn);
        counters_.presented++;
        counters_.late_refreshes = refresh_.late();
        if (nearest->tone && nearest->tone->scene_cut && nearest->index != last_cut_) {
            counters_.scene_cuts++; // once per cut, however long its frame is shown
            last_cut_ = nearest->index;
        }
        avg(times_.synth, t_synth);
        avg(times_.wait, t_wait);
        avg(times_.render, t_render);
        avg(times_.render_lut, work.lut_ms);
        avg(times_.render_shader, work.shader_ms);
        avg(times_.render_post, t_post);
        avg(times_.present, t_present);
        avg(times_.upload, t_upload_now + t_upload_ahead);
        if (t_upload_now > 0)
            counters_.uploads_late++;
        avg(times_.frame, ms_since(t_frame));
        for (GpuStage g : {GpuStage::Synth, GpuStage::Render, GpuStage::Warp})
            avg(times_.gpu[int(g)], ctx_->take_gpu_ns(g) / 1e6);
        times_.flow = settings_.interp.enabled && settings_.interp.mode == "flow" ? flow_ms_.load() : 0.0; // off: not the last one
        last_tone_ = tone;
        position_ = nearest->pts;
        last_area_ = shown;
        detected_ratio_ = nearest->area.aspect(frame_aspect);
        shown_lock_mode_ = settings_.aspect.lock;
        last_step_ = step;
    }
    drop_before(A->index);
    // Drawing each picture in the refresh before its own leaves no reserve: a
    // box that keeps missing refreshes that way gets the longer queue back,
    // until the input or its rate changes.
    if (quick && queue_depth_ == 1 && refresh_.late() != quick_late_seen_ &&
        now() - quick_from_ > kQuickSettle) {
        const double at = now();
        quick_late_.push_back(at);
        while (at - quick_late_.front() > kQuickLateSeconds)
            quick_late_.pop_front();
        if (int(quick_late_.size()) >= kQuickLate) {
            KLOGW("engine", "game mode: %d late refreshes in %.0f s, using the longer display queue", kQuickLate,
                  kQuickLateSeconds);
            quick_slow_ = true;
            applied_version_ = 0; // apply_settings_if_changed sets the queue
        }
    }
    quick_late_seen_ = refresh_.late();
    if (pt_on_) {
        pt_.begin = t_wait;
        pt_.render = t_render;
        pt_.present = t_present;
        pt_.upload_ahead = t_upload_ahead;
        pt_.phase = phase_off_ * 1000.0;
        pt_.loop = ms_since(t_frame);
    }
    if (trace_)
        trace_frame(step, tone, synth, flow_used, strength, motion ? &*motion : nullptr, fallback, cut_ignored, film_blend);
    if (pt_on_)
        pt_end_ = clk::now();
    if (settings_.output.max_frames > 0 && counters_.presented >= settings_.output.max_frames)
        return false;
    return true;
}

void Engine::flush_frames()
{
    pl_gpu gpu = ctx_->gpu();
    pl_gpu_finish(gpu);
    std::lock_guard<std::mutex> lk(flow_m_);
    while (!recs_.empty()) {
        recycle(*recs_.front());
        recs_.front()->gpu_flow.destroy(gpu);
        retire_flow(recs_.front()->flow);
        recs_.pop_front();
    }
    flow_pending_ -= int(flow_jobs_.size()); // a running job still counts itself down
    flow_jobs_.clear();
    for (auto &kv : flow_done_)
        retire_flow(kv.second);
    flow_done_.clear();
    flow_cv_.notify_all();
    flow_stats_.clear();
    film_pairs_.clear();
    shot_latch_.reset();
    smooth_pairs_.clear();
    speed_latch_.reset();
    latch_next_ = -1;
}

// Capture on a display, nothing decided to show yet (just opened, or the
// signal went away): wait a little, keep the loop responsive (settings,
// remote keys, another input), and after the grace time show black and say
// "no signal" once. Returns true as soon as a frame has a tone decision.
bool Engine::wait_for_signal()
{
    for (int i = 0; i < 2 && !stop_; i++) {
        ingest_one(true); // up to 100 ms each
        analyse_pending(true);
        for (auto &r : recs_)
            if (r->tone)
                return true;
    }
    const double gone = std::chrono::duration<double>(clk::now() - last_arrival_).count();
    if (gone >= settings_.input.signal_grace_s && !no_signal_shown_) {
        if (!signal_lost_)
            KLOGI("engine", "%s: no signal for %.1f s: black screen until it is back",
                  src_info_.description.c_str(), gone);
        signal_lost_ = true;
        no_signal_shown_ = true;
        show_black();
    }
    return false;
}

void Engine::watch_idle_card()
{
#ifdef KESTREL_WITH_DECKLINK
    std::unique_lock<std::mutex> lk(status_m_);
    while (!card_stop_) {
        // In use, the source reads it (see read_capture_stats).
        const bool in_use = source_ && open_input_.source == "decklink";
        const int index = open_input_.decklink_device;
        lk.unlock();
        CaptureStats cs;
        const bool have = !in_use && read_decklink_card(index, &cs);
        lk.lock();
        if (have)
            idle_card_ = std::move(cs);
        else
            idle_card_.reset();
        card_cv_.wait_for(lk, std::chrono::seconds(5), [&] { return card_stop_; });
    }
#endif
}

void Engine::read_capture_stats()
{
    if (clk::now() - card_read_ < std::chrono::milliseconds(500))
        return;
    card_read_ = clk::now();
    CaptureStats cs;
    const bool have = source_ && source_->capture_stats(&cs);
    auto lk = lock_timed(status_m_, &PresentTimings::wait_status);
    if (have)
        card_stats_ = std::move(cs);
    else
        card_stats_.reset();
}

// The input's figures for the status. null: not a capture card.
static json capture_json(const std::optional<CaptureStats> &c)
{
    if (!c)
        return nullptr;
    json j = {{"card", c->card}, {"format", c->format}, {"width", c->width}, {"height", c->height}, {"fps", c->fps},
              {"fps_in", c->fps_in >= 0 ? json(c->fps_in) : json(nullptr)}, {"frames", c->frames},
              {"missed", c->missed}, {"skipped", c->skipped}, {"missed_lately", c->missed_lately}, {"losses", c->losses}, {"lost", c->lost},
              {"problem", c->problem}, {"temp_c", c->temp_c >= 0 ? json(c->temp_c) : json(nullptr)},
              {"pcie_gen", c->pcie_gen}, {"pcie_lanes", c->pcie_lanes}};
    if (c->loss_ago >= 0)
        j["last_loss"] = {{"ago_s", c->loss_ago}, {"length_s", c->loss_s}};
    return j;
}

void Engine::restart_source()
{
    flush_frames();
    pl_gpu gpu = ctx_->gpu();
    if (source_)
        source_->release_gpu(gpu);
    set_source(nullptr);
    shown_ratio_ = 0;
    pipeline_->set_subtitles({});
    lens_.reset();
    tracker_.reset();
    bars_.reset();
    eof_ = false;
    first_present_ = true;
    last_shown_ = -1;
    reopen_ = false;
    quick_slow_ = false;
    {
        std::lock_guard<std::mutex> lk(status_m_);
        src_meta_ = {};
        card_stats_.reset();
        card_read_ = {};
    }
    last_arrival_ = clk::now(); // the grace time counts from opening
    signal_lost_ = false;
    no_signal_shown_ = false;
    if (!open_source()) {
        // A file that will not open is not tried again until the input changes
        // (a capture card that is not there yet is retried every 2 s).
        failed_file_ = settings_.input.source == "file" ? settings_.input.path : std::string();
        KLOGE("engine", "cannot open the new input (%s%s%s); black until another is chosen",
              settings_.input.source.c_str(), settings_.input.source == "file" ? ": " : "",
              settings_.input.source == "file" ? settings_.input.path.c_str() : "");
        set_source(nullptr);
        // Black, not the last picture: a frozen Kodi menu looked like Kodi had
        // stopped answering.
        if (sink_ && sink_->realtime())
            show_black();
        return;
    }
    // A film left paused must not hold the live input opened after it: only its
    // first picture would show, as if the input had stopped. (Calibration holds
    // the input on purpose and gives it back itself.)
    if (source_ && is_capture_source(settings_.input.source) && !gen_active_ && (pause_req_ || paused_ || frozen_)) {
        KLOGI("engine", "live input opened: playing (it was paused)");
        pause_req_ = false;
        paused_ = false;
        frozen_ = false;
    }
    applied_subs_ = settings_.subtitles;
    applied_audio_ = settings_.audio;
    refresh_tracks_json();
    settings_version_++; // re-evaluate game mode for the new source
    if (!source_) {
        // Idle: nothing is drawn any more, so the menu goes too. (A loop or a
        // new audio track reopens the same film and keeps it open.)
        menu_.close();
        pipeline_->set_osd({});
        osd_shown_ = false;
        return;
    }
    if (resume_at_ > 0 && source_->can_seek()) {
        seek_to_ = resume_at_;
        seek_req_ = true;
    }
    resume_at_ = -1;
    // Follow the new source's frame rate.
    pick_output_rate(settings_.interp.enabled);
    const DisplayMode om = sink_->mode();
    if (rate_waiting_) {
        KLOGI("engine", "input switched: %s (waiting for its signal; output stays %dx%d %.3f Hz)",
              src_info_.description.c_str(), om.width, om.height, out_hz_);
        return;
    }
    KLOGI("engine", "input switched: %s (%dx%d %.3f fps -> %dx%d %.3f Hz, upscale %s)", src_info_.description.c_str(),
          src_info_.width, src_info_.height, snap_frame_rate(src_info_.fps > 0 ? src_info_.fps : 24.0), om.width,
          om.height, out_hz_, settings_.scaling.upscale ? "on" : "off");
}

void Engine::pick_output_rate(bool interp_on)
{
    // A capture input whose signal is not known yet: switching to a guess and
    // then to the real rate would black out the TV twice.
    rate_waiting_ = source_ && src_info_.provisional;
    if (rate_waiting_)
        return;
    rate_for_fps_ = src_info_.fps;
    rate_for_refresh_ = settings_.display.refresh_hz;
    rate_for_target_ = settings_.interp.target_hz;
    rate_for_interp_ = interp_on;
    rate_for_upscale_ = settings_.scaling.upscale;
    rate_for_w_ = src_info_.width;
    rate_for_h_ = src_info_.height;
    if (!sink_ || !sink_->realtime() || !source_)
        return;
    DisplayMode want = choose_mode(interp_on);
    // Kodi's menus have no rate of their own: keep the display's refresh, so
    // going back to the menus after a film does not switch it. The size still
    // follows Kodi's picture (1920x1080, or the configured size when
    // upscaling): after a small film the menus must not stay at, say, 640x480.
    if (open_input_.source == "kodi") {
        const DisplayMode cur = sink_->mode();
        for (const DisplayMode &m : sink_->modes())
            if (m.width == want.width && m.height == want.height && std::fabs(m.refresh - cur.refresh) < 0.01) {
                want.refresh = m.refresh;
                break;
            }
    }
    const DisplayMode cur = sink_->mode();
    if (want.width != cur.width || want.height != cur.height || std::fabs(want.refresh - cur.refresh) > 0.001)
        sink_->set_mode(want);
    out_hz_ = sink_->mode().refresh;
}

// The display mode for the current source: its own size unless upscaling (see
// choose_output_size), at the refresh choose_refresh picks among that size's rates.
DisplayMode Engine::choose_mode(bool interp_on) const
{
    const double fps = snap_frame_rate(src_info_.fps > 0 ? src_info_.fps : 24.0);
    const double target = settings_.display.refresh_hz > 0 ? settings_.display.refresh_hz
                          : interp_on                       ? settings_.interp.target_hz
                                                            : 0.0;
    const std::vector<DisplayMode> modes = sink_->modes();
    std::vector<OutputSize> sizes;
    for (const DisplayMode &m : modes)
        if (std::find(sizes.begin(), sizes.end(), OutputSize{m.width, m.height}) == sizes.end())
            sizes.push_back({m.width, m.height});
    const OutputSize size = choose_output_size(src_info_.width, src_info_.height,
                                               {settings_.display.width, settings_.display.height},
                                               settings_.scaling.upscale, sizes);
    std::vector<double> rates;
    for (const DisplayMode &m : modes)
        if (m.width == size.width && m.height == size.height)
            rates.push_back(m.refresh);
    return {size.width, size.height, choose_refresh(fps, target, rates)};
}

// A screen's swapchain reports a generic colour space (usually sRGB). What goes
// down the cable must follow the user's display settings instead: gamma,
// primaries and the measured peak. HDR10 needs an HDR-capable swapchain.
void Engine::note_slow_render(double render_ms, const CpuWorkTally &work, double post_ms)
{
    const double budget = 1000.0 / std::max(out_hz_, 1.0);
    if (render_ms <= 0.5 * budget || !sink_->realtime())
        return;
    const int64_t now_ms = steady_ms();
    if (slow_render_logged_ms_ && now_ms - slow_render_logged_ms_ < 10000)
        return;
    slow_render_logged_ms_ = now_ms;
    const double rest = std::max(render_ms - work.lut_ms - work.shader_ms - post_ms, 0.0);
    KLOGW("engine",
          "slow render step %.1f ms (refresh %.1f ms): LUTs %.1f ms (%d), shader builds %.1f ms (%d), "
          "overlay pass %.1f ms, main render call %.1f ms",
          render_ms, budget, work.lut_ms, work.luts, work.shader_ms, work.shaders, post_ms, rest);
}

void Engine::fit_target_color(pl_frame &target)
{
    const pl_color_space want = pipeline_->output_color();
    const bool want_hdr = want.transfer == PL_COLOR_TRC_PQ;
    const bool have_hdr = target.color.transfer == PL_COLOR_TRC_PQ;
    if (want_hdr && !have_hdr) {
        static bool warned = false;
        if (!warned)
            KLOGW("engine", "the display path did not accept HDR10; sending SDR BT.2020 instead");
        warned = true;
        target.color = want;
        target.color.transfer = PL_COLOR_TRC_BT_1886;
        return;
    }
    target.color = want;
}

// The remote: read from /dev/input when input.remote says so ("auto": with
// the direct display output, where no desktop delivers keys).
void Engine::update_remote()
{
    const auto &r = settings_.input.remote;
    const bool want = r == "on" || (r == "auto" && settings_.output.sink == "display");
    if (want && !remote_)
        remote_ = std::make_unique<RemoteInput>();
    else if (!want && remote_)
        remote_.reset();
}

// Keys go to Kodi while its menus are shown, unless Kestrel's own menu is open.
// Kestrel hosts Kodi whenever input.kodi_host = kestrel, whatever the input:
// Kodi stays connected while films and captures play. (Closing the host when
// a film started cut Kodi off: it crashed, taking kestrel-play with it.) The
// socket exists from start-up, so kestrel-kodi.service can connect any time.
void Engine::update_kodi_host()
{
#ifdef KESTREL_WITH_WAYLAND
    const auto &in = settings_.input;
    // On the box's display always; elsewhere (tests, a window) only while Kodi
    // is the input or the screen to go back to.
    const bool in_use = settings_.output.sink == "display" || in.source == "kodi" || in.home == "kodi";
    const bool want = in.kodi_host == "kestrel" && in_use && ctx_ && ctx_->gpu();
    if (!want) {
        kodi_host_.reset();
        kodi_host_socket_.clear();
        return;
    }
    if (kodi_host_ && kodi_host_socket_ == in.kodi_socket)
        return;
    kodi_host_.reset(); // the old socket goes first
    kodi_host_ = make_kodi_host(in.kodi_socket, ctx_->gpu(), 1920, 1080);
    kodi_host_socket_ = kodi_host_ ? in.kodi_socket : std::string();
#endif
}

std::string Engine::home_source() const
{
    const std::string &h = pending_.input.home;
    if (h == "kodi")
        return "kodi";
    if (h == "auto" && kodi_window_)
        return "kodi";
    return "idle";
}

bool Engine::keys_to_kodi() const
{
    return source_ && open_input_.source == "kodi" && !menu_.open();
}

void Engine::route_remote_key(const RemoteKey &k)
{
    // A release goes where its press went.
    auto down = kodi_down_.find(k.code);
    if (down != kodi_down_.end()) {
        if (k.value == 0) {
            if (source_)
                source_->send_key(down->second, false);
            kodi_down_.erase(down);
        }
        return; // repeats: Kodi repeats held keys itself
    }
    if (k.value == 1 && keys_to_kodi()) {
        const int code = kodi_key_for(k.code);
        if (source_->send_key(code, true))
            kodi_down_[k.code] = code;
        return;
    }
    if (k.value == 1 || (k.value == 2 && kestrel_key_repeats(k.code))) {
        const std::string a = kestrel_action_for_key(k.code);
        if (!a.empty())
            do_action(a);
    }
}

// Keys / remote from the output window, the control socket and /dev/input.
void Engine::handle_actions()
{
#ifdef KESTREL_WITH_WAYLAND
    // Kodi draws at full rate only while its menus are on screen.
    if (kodi_host_)
        kodi_host_->set_active(source_ && open_input_.source == "kodi" && open_input_.kodi_host == "kestrel");
    kodi_window_ = kodi_host_ && kodi_host_->has_window();
#endif
    std::vector<RemoteKey> codes;
    std::vector<std::string> acts, names;
    for (std::string &a : sink_->take_actions()) {
        if (a.rfind("key:", 0) == 0)
            names.push_back(a.substr(4)); // window keys: to Kodi too, when its menus are shown
        else
            acts.push_back(std::move(a));
    }
    {
        std::lock_guard<std::mutex> lk(keys_m_);
        names.insert(names.end(), injected_keys_.begin(), injected_keys_.end());
        injected_keys_.clear();
        codes.swap(injected_codes_);
    }
    for (auto &k : names) {
        // The web remote and automation keys work Kodi's menus too.
        const int code = kodi_key_for_name(k);
        if (code && keys_to_kodi() && source_->send_key(code, true)) {
            source_->send_key(code, false);
            continue;
        }
        acts.push_back("key:" + k);
    }
    if (kodi_down_.size() && (!source_ || open_input_.source != "kodi"))
        kodi_down_.clear(); // Kodi's connection went with its source: nothing is held there now
    for (const RemoteKey &k : codes)
        route_remote_key(k);
    if (remote_)
        for (const RemoteKey &k : remote_->take())
            route_remote_key(k);
    for (const std::string &a : acts)
        do_action(a);
}

void Engine::do_action(const std::string &a)
{
    KLOGD("engine", "action %s", a.c_str());
    if (a.rfind("key:", 0) == 0) {
        std::string k = a.substr(4);
        // "osd": Kestrel's own menu, whatever is on screen. Kodi's menus get
        // every other key, Menu included, so this is how Kodi (its "Kestrel"
        // menu item, script.kestrel.osd) opens it. Once it is open the remote's
        // keys come here (keys_to_kodi), and Back or Menu hands them back.
        const bool osd = k == "osd";
        if (osd)
            k = "menu";
        // The menu takes the key when it is open (or being opened during playback).
        if (source_ || menu_.open() || osd) {
            json patch;
            json cur;
            {
                std::lock_guard<std::mutex> lk(settings_m_);
                cur = pending_;
            }
            json st;
            {
                std::lock_guard<std::mutex> lk(status_m_);
                st = {{"tracks", tracks_json_}};
            }
            {
                std::lock_guard<std::mutex> lk(settings_m_);
                add_saved_state_locked(st);
            }
            if (!menu_.open())
                profiles_settings_ = ~0ull; // read them again
            st["profiles"] = menu_profiles();
            if (menu_.key(k, cur, settings_schema(), st, &patch)) {
                osd_last_key_ = now();
                if (const std::string act = menu_.take_action(); !act.empty())
                    menu_action(act);
                if (!patch.is_null()) {
                    std::lock_guard<std::mutex> lk(settings_m_);
                    const Settings before = pending_;
                    set_doc_locked(edit_settings(doc_, patch));
                    note_compare_change(before);
                }
                return;
            }
        }
        if (source_ && open_input_.source == "patterns" && (k == "left" || k == "right")) {
            const auto &names = setup_pattern_names();
            const int n = int(names.size());
            std::string cur; // the one chosen last: it may not be on the screen yet
            {
                std::lock_guard<std::mutex> lk(settings_m_);
                cur = pending_.input.pattern;
            }
            const int i = int(std::find(names.begin(), names.end(), cur) - names.begin()) % n;
            show_pattern(names[size_t((i + (k == "left" ? n - 1 : 1)) % n)]);
            return;
        }
        static const std::map<std::string, std::string> playback = {
            {"left", "seek:-10"}, {"right", "seek:+10"}, {"up", "seek:+60"}, {"down", "seek:-60"},
            {"ok", "pause"},      {"back", "stop"}};
        auto it = playback.find(k);
        if (it != playback.end())
            do_action(it->second);
        return;
    }
    if (a == "aspect:hold") {
        // One button: lock the shape on the screen, or let go of any lock.
        std::lock_guard<std::mutex> lk(settings_m_);
        set_doc_locked(edit_settings(doc_, {{"aspect", {{"lock", pending_.aspect.lock == "auto" ? "hold" : "auto"}}}}));
    } else if (a == "pause") {
        pause_req_ = !pause_req_.load();
    } else if (a.rfind("seek:", 0) == 0) {
        seek_to_ = std::max(0.0, position_.load() + std::stod(a.substr(5)));
        seek_req_ = true;
    } else if ((a == "subs:next" || a == "audio:next") && source_) {
        // Cycle through the tracks; subtitles go round through "off".
        TrackList tl = source_->tracks();
        const bool subs = a == "subs:next";
        std::vector<int> ids;
        if (subs)
            ids.push_back(-2);
        for (const auto &t : subs ? tl.subtitles : tl.audio)
            ids.push_back(t.id);
        int cur = subs ? (tl.subtitle_current < 0 ? -2 : tl.subtitle_current) : tl.audio_current;
        auto it = std::find(ids.begin(), ids.end(), cur);
        if (ids.size() > 1) {
            int next = it == ids.end() || it + 1 == ids.end() ? ids.front() : *(it + 1);
            std::lock_guard<std::mutex> lk(settings_m_);
            set_shared_locked([&](Settings &s) { (subs ? s.subtitles.track : s.audio.track) = next; });
        }
    } else if (a == "stop") {
        // Back / Stop first clears an alignment pattern left on the screen;
        // only the next press stops playback.
        std::lock_guard<std::mutex> lk(settings_m_);
        if (pending_.geometry.pattern != "off") {
            set_shared_locked([](Settings &s) {
                s.geometry.pattern = "off";
                s.geometry.pattern_focus = -1;
            });
        } else if (pending_.input.source == "patterns") {
            leave_patterns_locked();
        } else {
            set_source_locked(home_source());
        }
    }
}

void Engine::message(const std::string &text, double seconds)
{
    toast_ = text;
    toast_until_ = now() + seconds;
}

// From test patterns to the input before them. A film does not go on by itself
// (kestrel-play has ended with it): home instead.
void Engine::leave_patterns_locked()
{
    const std::string &b = before_patterns_;
    set_source_locked(b.empty() || b == "file" || b == "patterns" ? home_source() : b);
}

void Engine::show_pattern(const std::string &name)
{
    {
        std::lock_guard<std::mutex> lk(settings_m_);
        set_doc_locked(edit_settings(doc_, {{"input", {{"source", "patterns"}, {"pattern", name}}}}));
    }
    message("← → other patterns · Back: end", 4.0);
}

// The saved settings as they would apply now, and what saving would keep.
void Engine::add_saved_state_locked(json &st) const
{
    // What is being watched is not a change to a setting here.
    Settings was = keep_watching(saved_, doc_);
    was.input.source = doc_.input.source;
    was.input.path = doc_.input.path;
    st["unsaved"] = json(persistable(doc_)) != json(was);
    st["saved"] = persistable(effective_settings(was));
    st["kept"] = persistable(pending_);
}

// The profiles the web UI keeps, read when the menu opens; "active" when
// loading one would change nothing.
json Engine::menu_profiles()
{
    const uint64_t v = settings_version_.load();
    if (profiles_settings_ == v)
        return profiles_json_;
    if (profiles_settings_ == ~0ull) {
        profiles_.clear();
        std::error_code ec;
        for (const auto &f : std::filesystem::directory_iterator(opt_.profiles_dir, ec)) {
            if (f.path().extension() != ".json")
                continue;
            std::ifstream in(f.path());
            json j = json::parse(in, nullptr, false);
            if (j.is_object())
                profiles_.push_back({f.path().stem().string(), std::move(j)});
            else
                KLOGW("engine", "profile %s is not readable", f.path().c_str());
        }
        std::sort(profiles_.begin(), profiles_.end(), [](auto &a, auto &b) { return a.first < b.first; });
    }
    Settings cur;
    {
        std::lock_guard<std::mutex> lk(settings_m_);
        cur = pending_;
    }
    const json now_j = cur;
    profiles_json_ = json::array();
    for (const auto &[name, patch] : profiles_) {
        bool same = false;
        try {
            same = json(merge_settings(cur, patch)) == now_j;
        } catch (const std::exception &) {
        }
        profiles_json_.push_back({{"name", name}, {"active", same}});
    }
    profiles_settings_ = v;
    return profiles_json_;
}

// What the on-screen menu asked for (Menu::take_action).
void Engine::menu_action(const std::string &a)
{
    if (a.rfind("pattern:", 0) == 0) {
        show_pattern(a.substr(8));
        return;
    }
    std::lock_guard<std::mutex> lk(settings_m_);
    if (a == "save") {
        // The box must not start with this film or test pattern after a restart.
        Settings keep = doc_;
        if (keep.input.source == "file" || keep.input.source == "patterns") {
            keep.input.source = saved_.input.source;
            keep.input.path = saved_.input.path;
        }
        std::string err = "no config path";
        if (!opt_.config_path.empty() && save_settings(opt_.config_path, keep, &err)) {
            saved_ = persistable(keep);
        } else {
            KLOGW("engine", "Save from the menu failed: %s", err.c_str());
            menu_.close();
            message("Could not save: see the log", 4.0);
        }
    } else if (a == "revert") {
        // The film goes on: only the settings go back.
        const std::string source = doc_.input.source, path = doc_.input.path;
        revert_locked();
        set_doc_locked(edit_settings(doc_, {{"input", {{"source", source}, {"path", path}}}}));
    } else if (a == "patterns:off") {
        leave_patterns_locked();
    } else if (a.rfind("profile:", 0) == 0) {
        const std::string name = a.substr(8);
        for (const auto &[n, patch] : profiles_)
            if (n == name) {
                try {
                    const Settings before = pending_;
                    set_doc_locked(edit_settings(doc_, patch));
                    note_compare_change(before);
                    KLOGI("engine", "profile %s loaded from the on-screen menu", name.c_str());
                } catch (const std::exception &e) {
                    KLOGW("engine", "profile %s: %s", name.c_str(), e.what());
                }
            }
    }
}

// Redraw the menu when it changed, the settings changed, or (information page)
// twice a second; close it after 30 s without a key.
void Engine::update_osd()
{
    const double t = now();
    if (menu_.open() && t - osd_last_key_ > 30.0)
        menu_.close();
    if (!menu_.open() && t < toast_until_ && !toast_.empty()) {
        if (!toast_shown_ || toast_drawn_ != toast_) {
            MenuView v;
            v.toast = toast_;
            pipeline_->set_osd(osd_.render(v, osd_area(), std::max(settings_.aspect.anamorphic_factor, 1.0f)));
            osd_shown_ = toast_shown_ = true;
            toast_drawn_ = toast_;
        }
        return;
    }
    if (toast_shown_) { // gone, or the menu takes its place
        toast_shown_ = false;
        toast_until_ = 0;
        pipeline_->set_osd({});
        osd_shown_ = false;
    }
    if (!menu_.open()) {
        if (osd_shown_) {
            pipeline_->set_osd({});
            osd_shown_ = false;
        }
        return;
    }
    if (osd_shown_ && menu_.revision() == osd_drawn_rev_ && settings_version_.load() == osd_drawn_settings_ &&
        t - osd_drawn_at_ < 0.5)
        return;
    json cur;
    json st = status_json();
    {
        std::lock_guard<std::mutex> lk(settings_m_);
        cur = pending_;
        add_saved_state_locked(st);
    }
    st["profiles"] = menu_profiles();
    MenuView v = menu_.view(cur, settings_schema(), st);
    pipeline_->set_osd(osd_.render(v, osd_area(), std::max(settings_.aspect.anamorphic_factor, 1.0f)));
    osd_shown_ = true;
    osd_drawn_rev_ = menu_.revision();
    osd_drawn_settings_ = settings_version_.load();
    osd_drawn_at_ = t;
}

// The part of the screen the menu may use: never under a mask.
RectF Engine::osd_area() const
{
    const DisplayMode m = sink_->mode();
    RectF area = placement_.visible;
    const auto &as = settings_.aspect;
    area.x0 = std::max({area.x0, 0.0f, as.mask_left * m.width});
    area.x1 = std::min({area.x1, float(m.width), m.width - as.mask_right * m.width});
    area.y0 = std::max({area.y0, 0.0f, as.mask_top * m.height});
    area.y1 = std::min({area.y1, float(m.height), m.height - as.mask_bottom * m.height});
    if (area.empty())
        area = {0, 0, float(m.width), float(m.height)};
    return area;
}

void Engine::show_black()
{
    pl_frame target{};
    if (sink_->begin(&target)) {
        pl_frame_clear_rgba(ctx_->gpu(), &target, (const float[4]){0, 0, 0, 1});
        sink_->present();
    }
}

bool Engine::generator_step()
{
    const double t = now();
    if (!gen_active_) {
        gen_active_ = true;
        gen_since_ = t;
        gen_drawn_seq_ = ~0ull;
        KLOGI("calib", "calibration mode: showing patches from %s:%d", settings_.calibration.generator_host.c_str(),
              settings_.calibration.generator_port);
        if (source_) { // hold the film (and its sound) where it is
            gen_saved_pause_ = pause_req_.load();
            pause_req_ = true;
            apply_transport();
        }
        menu_.close();
        sink_->set_active(true);
    }
    uint64_t seq = 0;
    Patch p = generator_.patch(&seq);
    const bool realtime = sink_->realtime();
    if (!p.valid) {
        // Waiting for the software: black on a screen; file outputs give up
        // after a while so a test run cannot hang.
        if (!realtime && t - gen_since_ > 20.0) {
            KLOGE("calib", "no patches received");
            return false;
        }
        if (realtime && gen_drawn_seq_ != 0) {
            show_black();
            gen_drawn_seq_ = 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return true;
    }
    // A screen keeps its last picture: redraw on a new patch (and now and
    // then); file outputs get a frame every step.
    if (realtime && seq == gen_drawn_seq_ && t - gen_drawn_at_ < 1.0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return true;
    }
    pl_frame target{};
    bool ok = sink_->begin(&target);
    if (ok && realtime)
        fit_target_color(target);
    ok = ok && pipeline_->render_patch(target, p.fg, p.bg, p.rect, settings_.calibration.lut_on_patterns);
    if (ok && tap_pending_ && tap_stage_ == "final")
        tap_final(target);
    ok = ok && sink_->present();
    if (!ok)
        counters_.render_errors++;
    counters_.presented++;
    gen_drawn_seq_ = seq;
    gen_drawn_at_ = t;
    if (!realtime && settings_.output.max_frames > 0 && counters_.presented >= settings_.output.max_frames)
        return false;
    return true;
}

void Engine::leave_generator()
{
    gen_active_ = false;
    KLOGI("calib", "calibration mode off");
    if (source_) {
        pause_req_ = gen_saved_pause_;
        apply_transport(); // the clock resumes where it was paused
    }
    idle_shown_ = false;
    placed_ = false;
}

bool Engine::show_pattern_if_due()
{
    if (settings_.geometry.pattern == "off" || !sink_->realtime()) {
        pattern_shown_version_ = 0;
        return false;
    }
    if (pattern_shown_version_ == applied_version_)
        return true;
    pl_frame target{};
    if (!sink_->begin(&target))
        return true;
    fit_target_color(target);
    PlacementInput pin;
    pin.src_w = pin.out_w = sink_->mode().width;
    pin.src_h = pin.out_h = sink_->mode().height;
    Placement p = compute_placement(pin, settings_.aspect, settings_.geometry);
    pipeline_->update_warp(p, settings_.geometry, pin.out_w, pin.out_h);
    placed_ = false; // the film's own placement is rebuilt when it starts
    if (!pipeline_->render_pattern(p, target))
        counters_.render_errors++;
    sink_->present();
    pattern_shown_version_ = applied_version_;
    return true;
}

void Engine::apply_transport()
{
    // Pause / resume.
    bool want = pause_req_.load();
    if (want != paused_.load()) {
        paused_ = want;
        frozen_ = want;
        source_->set_paused(want);
        if (want)
            clock_.pause(now());
        else
            clock_.resume(now());
        KLOGI("engine", "%s", want ? "paused" : "playing");
    }
    for (Pipeline *p : {pipeline_.get(), cmp_pipe_.get()})
        if (p)
            p->ai_set_held(frozen_);
    // Seek: drop everything in flight and start again at the target.
    if (seek_req_.exchange(false) && source_->can_seek()) {
        double to = seek_to_.load();
        KLOGI("engine", "seek to %.2f s", to);
        flush_frames();
        source_->seek(to);
        tracker_.reset();
        pipeline_->ai_settle();
        eof_ = false;
        ended_ = false;
        first_present_ = true;
        last_shown_ = -1;
        position_ = to;
    }
}

int Engine::run()
{
    // This thread is the present lane: the one with a deadline every refresh.
    if (sink_->realtime())
        make_thread_realtime(RtRole::Present);
    while (!stop_) {
        apply_settings_if_changed();
        // Keep the CPU out of deep sleep only while a picture is being shown.
        cpu_latency_.hold(source_ && sink_->realtime() ? opt_.cpu_latency_us : -1);
        // A failed input (capture card absent, driver missing) is retried every 2 s.
        const auto now = std::chrono::steady_clock::now();
        const bool given_up = settings_.input.source == "file" && settings_.input.path == failed_file_;
        if (reopen_ || (!source_ && settings_.input.source != "idle" && !given_up && now >= next_open_try_)) {
            next_open_try_ = now + std::chrono::seconds(2);
            restart_source();
            ended_ = false;
            idle_shown_ = false;
            if (source_)
                sink_->set_active(true);
        }
        handle_actions();
        // Calibration: patches from the calibration software replace everything.
        if (settings_.calibration.generator != "off") {
            if (!generator_step())
                break;
            continue;
        }
        if (gen_active_)
            leave_generator();
        if (!source_) {
            // Idle: black screen (a window hides, so Kodi is visible), wait for an
            // input. An alignment pattern, if one is selected, is shown instead.
            if (sink_->realtime()) {
                if (show_pattern_if_due()) {
                    sink_->set_active(true);
                    idle_shown_ = false;
                } else if (!idle_shown_) {
                    show_black();
                    sink_->set_active(false);
                }
            }
            idle_shown_ = idle_shown_ || settings_.geometry.pattern == "off";
            if (!sink_->realtime())
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        apply_transport();
        if (present_one())
            continue;
        if (!sink_->realtime() || (settings_.output.max_frames > 0 &&
                                   counters_.presented >= settings_.output.max_frames))
            break; // file outputs: done
        // On a display the box keeps running: loop the file, or wait for a new input.
        if (settings_.input.loop && settings_.input.source == "file") {
            reopen_ = true;
        } else {
            KLOGI("engine", "end of input; waiting for a new one");
            ended_ = true;
            while (!stop_ && !reopen_ && !seek_req_) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                handle_actions();
                apply_settings_if_changed();
                show_pattern_if_due(); // so alignment works with the film stopped
            }
            ended_ = false;
        }
    }
    pl_gpu_finish(ctx_->gpu());
    KLOGI("engine", "done: %lld presented, %lld synthesised, %lld flow late, %lld flow failed, %lld dropped, %lld cuts ignored, %lld uploads late, %lld blended",
          (long long)counters_.presented, (long long)counters_.synthesized,
          (long long)counters_.flow_late, (long long)counters_.flow_failed, (long long)counters_.dropped,
          (long long)counters_.cuts_ignored, (long long)counters_.uploads_late, (long long)counters_.blended);
    return counters_.render_errors > 0 ? 2 : 0;
}

// ---- debug ----------------------------------------------------------------------

bool Engine::read_tex(pl_tex tex, int w, int h, std::vector<float> *rgba)
{
    // Copy into a host-readable float texture without any conversion.
    pl_tex rb = ctx_->create_tex(w, h, ctx_->fmt_readback(), false, true, false);
    if (!rb)
        return false;
    WorkingFrame src{tex, w, h};
    pl_frame a = working_pl_frame(src), b = working_pl_frame({rb, w, h});
    a.color = b.color = pl_color_space{PL_COLOR_PRIM_BT_2020, PL_COLOR_TRC_PQ};
    pl_render_params rp = pl_render_default_params;
    rp.dither_params = nullptr;
    rp.deband_params = nullptr;
    rgba->resize(size_t(w) * h * 4);
    const bool ok = pl_render_image(ctx_->renderer(), &a, &b, &rp) && tex_download(ctx_->gpu(), rb, rgba->data());
    pl_tex_destroy(ctx_->gpu(), &rb);
    return ok;
}

bool Engine::save_tex(const std::string &path, pl_tex tex, int w, int h)
{
    std::vector<float> rgba;
    if (!read_tex(tex, w, h, &rgba))
        return false;
    std::vector<float> rgb(size_t(w) * h * 3);
    for (size_t i = 0; i < size_t(w) * h; i++)
        for (int c = 0; c < 3; c++)
            rgb[i * 3 + c] = rgba[i * 4 + c];
    return write_pfm(path, w, h, rgb);
}

nlohmann::json Engine::capture_command(const nlohmann::json &req)
{
#ifdef KESTREL_WITH_FFMPEG
    const std::string path = req.value("path", "");
    if (path.empty() || path[0] != '/')
        return {{"ok", false}, {"error", "a full path is needed"}};
    std::string mode;
    {
        std::lock_guard<std::mutex> lk(settings_m_);
        mode = pending_.compare.mode;
    }
    if (mode == "off")
        return {{"ok", false}, {"error", "turn Compare on first"}};
    std::lock_guard<std::mutex> lk(capture_.m);
    if (capture_.state == "writing" || (capture_.state == "waiting" && now() - capture_.asked < 5.0))
        return {{"ok", false}, {"error", "a picture is being saved already"}};
    if (capture_.writer.joinable())
        capture_.writer.join(); // finished: only its end is waited for
    capture_.state = "waiting";
    capture_.path = path;
    capture_.error.clear();
    capture_.asked = now();
    capture_wanted_ = true;
    return {{"ok", true}, {"state", "waiting"}};
#else
    return {{"ok", false}, {"error", "saving pictures needs an engine built with FFmpeg"}};
#endif
}

nlohmann::json Engine::capture_status()
{
    std::lock_guard<std::mutex> lk(capture_.m);
    if (capture_.state == "waiting" && now() - capture_.asked > 5.0) {
        capture_wanted_ = false;
        capture_.state = "failed";
        capture_.error = "no comparison on the screen: is a film playing?";
    }
    return {{"ok", true}, {"state", capture_.state}, {"path", capture_.path}, {"error", capture_.error},
            {"mode", capture_.mode}, {"hdr", capture_.hdr}};
}

// Present lane, right after a comparison was rendered.
void Engine::take_capture(const pl_frame &target)
{
#ifdef KESTREL_WITH_FFMPEG
    std::lock_guard<std::mutex> lk(capture_.m);
    capture_wanted_ = false;
    if (capture_.state != "waiting")
        return;
    pl_tex tex = pipeline_->compared();
    auto rgba = std::make_shared<std::vector<float>>();
    if (!tex || !read_tex(tex, tex->params.w, tex->params.h, rgba.get())) {
        capture_.state = "failed";
        capture_.error = "the picture could not be read back from the GPU";
        return;
    }
    CaptureColor c;
    c.pq = target.color.transfer == PL_COLOR_TRC_PQ;
    c.bt2020 = target.color.primaries == PL_COLOR_PRIM_BT_2020;
    c.gamma = target.color.transfer == PL_COLOR_TRC_GAMMA22 ? 2.2f : 2.4f;
    capture_.hdr = c.pq;
    capture_.mode = settings_.compare.mode;
    capture_.state = "writing";
    const int w = tex->params.w, h = tex->params.h;
    capture_.writer = std::thread([this, rgba, w, h, c, path = capture_.path] {
        std::string err;
        const bool ok = write_png(path, capture_image(*rgba, w, h, c), &err);
        if (ok)
            KLOGI("engine", "compare: saved the picture (%dx%d%s) -> %s", w, h, c.pq ? ", HDR10" : "", path.c_str());
        else
            KLOGW("engine", "compare: the picture was not saved: %s", err.c_str());
        std::lock_guard<std::mutex> l(capture_.m);
        capture_.state = ok ? "done" : "failed";
        capture_.error = err;
    });
#endif
}

// The picture as sent to the output. A display's swapchain images usually
// can't be sampled: copy (blit) into one that can. If even that isn't
// possible, say so rather than leave the request hanging.
void Engine::tap_final(const pl_frame &target)
{
    pl_tex tex = target.planes[0].texture;
    pl_gpu gpu = ctx_->gpu();
    const int w = tex->params.w, h = tex->params.h;
    if (tex->params.sampleable) {
        do_tap("final", tex, w, h);
        return;
    }
    pl_tex copy = nullptr;
    if (tex->params.blit_src) {
        pl_tex_params tp{};
        tp.w = w;
        tp.h = h;
        tp.format = tex->params.format;
        tp.sampleable = true;
        tp.blit_dst = true;
        copy = pl_tex_create(gpu, &tp);
    }
    if (copy) {
        pl_tex_blit_params bp{};
        bp.src = tex;
        bp.dst = copy;
        pl_tex_blit(gpu, &bp);
        do_tap("final", copy, w, h);
        pl_tex_destroy(gpu, &copy);
        return;
    }
    KLOGW("debug", "tap final: the %s output's picture can't be read back here; tap synth or working instead",
          sink_->name());
    tap_pending_ = false;
}

void Engine::do_tap(const std::string &stage, pl_tex tex, int w, int h)
{
    bool ok = save_tex(tap_path_, tex, w, h);
    KLOGI("debug", "tap %s (%dx%d) -> %s: %s", stage.c_str(), w, h, tap_path_.c_str(), ok ? "ok" : "failed");
    tap_pending_ = false;
}

void Engine::trace_frame(const CadenceStep &st, const ToneDecision &d, bool synth, bool flow_used,
                         float strength, const PairMotion *motion, const char *fallback,
                         bool cut_ignored, bool film_blend)
{
    json j = {{"out", counters_.presented},
              {"time", now()},
              {"a", st.a},
              {"b", st.b},
              {"t", st.t},
              {"synth", synth},
              {"flow", flow_used},
              {"blend", film_blend},
              {"peak", d.frame_peak_nits},
              {"target", d.target_peak_nits},
              {"cut", d.scene_cut},
              {"shot_return", d.shot_return},
              {"scene_floor", d.scene_floor_nits},
              {"scene_target", d.scene_target_nits},
              {"average", d.frame_average_nits},
              {"strength", strength},
              {"ms", {{"synth", times_.synth}, {"wait", times_.wait}, {"render", times_.render}, {"present", times_.present},
                      {"frame", times_.frame}, {"flow", times_.flow}}}};
    if (motion) {
        // Share of the motion estimate that failed its check; motion speed in
        // picture widths per second (90th percentile).
        j["inconsistent"] = motion->inconsistent;
        j["speed"] = motion->widths_per_frame * snap_frame_rate(src_info_.fps > 0 ? src_info_.fps : 24.0);
        // How well the pair matches once its motion is applied (null: can't tell).
        if (std::isfinite(motion->match))
            j["match"] = motion->match;
        else
            j["match"] = nullptr;
    }
    if (pt_on_) {
        const PresentTimings &p = pt_;
        j["pt"] = {{"between", p.between}, {"read", p.read}, {"map", p.map}, {"make_working", p.make_working},
                   {"starts", p.starts}, {"ingest", p.ingest}, {"ingested", p.ingested}, {"bytes", p.bytes},
                   {"queued", p.queued}, {"take", p.take}, {"measure", p.measure}, {"flow_rgba", p.flow_rgba},
                   {"analyse", p.analyse}, {"analysed", p.analysed}, {"wait_status", p.wait_status},
                   {"wait_flow", p.wait_flow}, {"wait_settings", p.wait_settings}, {"begin", p.begin},
                   {"render", p.render}, {"present", p.present}, {"upload_ahead", p.upload_ahead},
                   {"loop", p.loop}, {"late", p.late}, {"behind", p.behind}, {"phase", p.phase}};
    }
    if (cut_ignored)
        j["cut_ignored"] = true; // a brightness cut that was only light: interpolated
    if (fallback)
        j["fallback"] = fallback;
    const std::string line = j.dump();
    std::lock_guard<std::mutex> lk(status_m_);
    if (!trace_)
        return;
    std::fprintf(trace_, "%s\n", line.c_str());
    trace_bytes_ += (long long)line.size() + 1;
    if (trace_max_ > 0 && trace_bytes_ >= trace_max_) {
        std::fclose(trace_);
        trace_ = nullptr;
        trace_on_ = false;
        KLOGW("debug", "trace %s stopped at its size limit (%lld MB)", trace_path_.c_str(), trace_max_ >> 20);
    }
}

// GPU milliseconds per stage, and what they add up to per display refresh
// (source-frame stages spread over the refreshes each source frame covers),
// against the refresh's budget. Caller holds status_m_.
json Engine::gpu_timings() const
{
    json j;
    for (int i = 0; i < int(GpuStage::Count); i++)
        j[gpu_stage_name(GpuStage(i))] = times_.gpu[i];
    const double src_fps = src_info_.fps > 0 ? src_info_.fps : 24.0;
    const double share = out_hz_ > 0 ? std::min(1.0, src_fps / out_hz_) : 1.0;
    const double per_refresh = times_.gpu[int(GpuStage::Synth)] + times_.gpu[int(GpuStage::Render)] +
                               times_.gpu[int(GpuStage::Warp)] +
                               share * (times_.gpu[int(GpuStage::Upload)] + times_.gpu[int(GpuStage::Upscale)] +
                                        times_.gpu[int(GpuStage::Measure)]);
    j["per_refresh"] = per_refresh;
    j["budget"] = out_hz_ > 0 ? 1000.0 / out_hz_ : 0.0;
    return j;
}

// Source to display, for the status: the parts in order, adding up to the
// total. null: nothing new shown lately. Steps an input does not have are left out.
static json delay_json(const DelayMeter &m, DelayFrom from)
{
    DelayParts d;
    double worst = 0;
    if (!m.read(steady_seconds(), &d, &worst))
        return nullptr;
    struct Name { const char *id, *kind; bool estimated; };
    static const Name names[DelayParts::Count] = {
        {"receive", "wait", true}, {"capture", "work", false}, {"pickup", "wait", false}, {"intake", "work", false},
        {"hold", "wait", false},   {"draw", "work", false},    {"queue", "wait", true}};
    json parts = json::array();
    const int first = from == DelayFrom::Card ? DelayParts::Receive
                      : from == DelayFrom::Kodi ? DelayParts::Pickup : DelayParts::Intake;
    for (int i = first; i < DelayParts::Count; i++)
        parts.push_back({{"id", names[i].id}, {"ms", d.s[i] * 1000.0}, {"kind", names[i].kind},
                         {"estimated", names[i].estimated}});
    return {{"from", from == DelayFrom::Card ? "card" : from == DelayFrom::Kodi ? "kodi" : "film"},
            {"total_ms", d.total() * 1000.0}, {"worst_ms", worst * 1000.0}, {"parts", parts}};
}

json Engine::status_json()
{
    // null: no direct display output. `lit`: displays lit black for sound.
    json sound_ports = nullptr;
    if (sound_ports_) {
        const auto s = sound_ports_->state();
        json ports = json::array();
        for (auto &p : s.ports)
            ports.push_back({{"device", p.device}, {"screen", p.screen}});
        sound_ports = {{"ports", ports}, {"lit", s.lit}, {"screens", s.screens}};
    }
    std::lock_guard<std::mutex> lk(status_m_);
    const auto m = sink_ ? sink_->mode() : DisplayMode{};
    auto cs = clock_.status();
    json hist = json::array();
    for (auto v : last_stats_.coarse_hist(128)) // the UI draws 128 bins
        hist.push_back(v);
    return {
        {"source", {{"description", src_info_.description}, {"width", src_info_.width},
                    {"height", src_info_.height}, {"fps", src_info_.fps}, {"hdr", src_info_.hdr},
                    {"audio", src_info_.has_audio}, {"live", src_info_.live},
                    // HDR10 static metadata as the stream gives it (0: not given).
                    {"mastering_nits", src_info_.hdr ? src_meta_.max_luma : 0.0f},
                    {"max_cll", src_info_.hdr ? src_meta_.max_cll : 0.0f},
                    {"max_fall", src_info_.hdr ? src_meta_.max_fall : 0.0f},
                    // Capture only: "locked" or "none" (after input.signal_grace_s without frames).
                    {"signal", source_ && is_capture_source(open_input_.source)
                                   ? (signal_lost_ ? "none" : "locked") : ""}}},
        // The capture card and its signal; null for other inputs.
        {"capture", capture_json(card_stats_)},
        {"delay", delay_json(delay_, delay_from(open_input_.source))},
        // A DeckLink card in the box that is not the input; null: none, or in use.
        {"idle_card", !idle_card_ || card_stats_ ? json(nullptr)
                          : json{{"card", idle_card_->card},
                                 {"temp_c", idle_card_->temp_c >= 0 ? json(idle_card_->temp_c) : json(nullptr)},
                                 {"pcie_gen", idle_card_->pcie_gen}, {"pcie_lanes", idle_card_->pcie_lanes}}},
        {"output", {{"sink", sink_ ? sink_->name() : ""}, {"width", m.width}, {"height", m.height},
                    {"refresh", m.refresh}, {"gpu", ctx_ ? ctx_->device_name() : ""}, {"display", display_name_}}},
        {"sound_ports", sound_ports},
        {"clock", {{"mode", clock_name(cs.mode)}, {"drift_ppm", cs.drift_ppm}, {"latency", cs.latency}}},
        {"counters", {{"ingested", counters_.ingested}, {"presented", counters_.presented},
                      {"synthesized", counters_.synthesized}, {"blended", counters_.blended}, {"flow_late", counters_.flow_late},
                      {"flow_failed", counters_.flow_failed}, {"cuts_ignored", counters_.cuts_ignored}, {"uploads_late", counters_.uploads_late}, {"dropped", counters_.dropped}, {"late_refreshes", counters_.late_refreshes}, {"scene_cuts", counters_.scene_cuts},
                      {"render_errors", counters_.render_errors}, {"flow_skipped", flow_skipped_.load()}}},
        {"tone", {{"frame_peak_nits", last_tone_.frame_peak_nits},
                  {"target_peak_nits", last_tone_.target_peak_nits},
                  {"avg_pq", last_tone_.avg_pq}, {"scene_cut", last_tone_.scene_cut},
                  {"shot_return", last_tone_.shot_return}, {"scene_floor_nits", last_tone_.scene_floor_nits},
                  {"scene_target_nits", last_tone_.scene_target_nits},
                  {"frame_average_nits", last_tone_.frame_average_nits}}},
        {"aspect", {{"top", last_area_.top}, {"bottom", last_area_.bottom}, {"left", last_area_.left},
                    {"right", last_area_.right},
                    {"ratio", last_area_.aspect(src_info_.height ? float(src_info_.width) / src_info_.height : 1.78f)},
                    {"detected", detected_ratio_}, {"lock", shown_lock_mode_},
                    {"subtitles", last_area_.has_subtitles}}},
        {"cadence", {{"a", last_step_.a}, {"b", last_step_.b}, {"t", last_step_.t}}},
        {"timings_ms", {{"ingest", times_.ingest}, {"analysis", times_.analysis}, {"flow", times_.flow},
                        {"synth", times_.synth}, {"wait", times_.wait}, {"render", times_.render}, {"present", times_.present},
                        {"upload", times_.upload}, {"frame", times_.frame}, {"gpu", gpu_timings()},
                        {"render_parts", {{"lut", times_.render_lut}, {"shader", times_.render_shader},
                                          {"post", times_.render_post}}}}},
        {"bypass", {{"tonemap", bypass_.tonemap}, {"interp", bypass_.interp}, {"warp", bypass_.warp},
                    {"lut", bypass_.lut}, {"ai_limit", bypass_.ai_limit}}},
        {"frozen", frozen_.load()},
        {"game_mode", game_active_},
        {"lookahead_skipped", lookahead_skipped_.load()},
        {"ai_upscaling", pipeline_ ? pipeline_->ai_status() : json::object()},
        {"calibration", [&] {
             Patch p = generator_.patch();
             json j = {{"generator", settings_.calibration.generator}, {"connected", generator_.connected()},
                       {"patches", generator_.received()}, {"error", generator_.last_error()}};
             if (p.valid)
                 j["patch"] = {{"rgb", {p.fg_code[0], p.fg_code[1], p.fg_code[2]}}, {"bits", p.bits},
                               {"window", {p.rect[0], p.rect[1], p.rect[2], p.rect[3]}}};
             return j;
         }()},
        {"menu_open", menu_.open()},
        {"projector", {{"memory", projector_.last_sent()}, {"picture_mode", projector_.last_mode()},
                       {"error", projector_.last_error()}}},
        {"tracks", tracks_json_},
        {"playback", {{"state", !source_                       ? "idle"
                                : open_input_.source == "kodi" ? "menu"
                                : ended_                       ? "ended"
                                : paused_                      ? "paused"
                                                               : "playing"},
                      {"position", position_.load()},
                      {"duration", source_ ? source_->duration() : 0.0},
                      {"can_seek", source_ && source_->can_seek()},
                      {"path", source_ && open_input_.source == "file" ? open_input_.path : std::string()}}},
        {"histogram", hist},
    };
}

// Data for the UI's graphs: tone curve, waveform and a small preview picture.
static std::string base64(const std::vector<uint8_t> &d)
{
    static const char *T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    o.reserve((d.size() + 2) / 3 * 4);
    for (size_t i = 0; i < d.size(); i += 3) {
        uint32_t v = uint32_t(d[i]) << 16 | (i + 1 < d.size() ? uint32_t(d[i + 1]) << 8 : 0) |
                     (i + 2 < d.size() ? d[i + 2] : 0);
        o += T[v >> 18 & 63];
        o += T[v >> 12 & 63];
        o += i + 1 < d.size() ? T[v >> 6 & 63] : '=';
        o += i + 2 < d.size() ? T[v & 63] : '=';
    }
    return o;
}

json Engine::scopes_json(int pw, const WaveformParams &wfp, int analysis_w, int preview_every_ms)
{
    AnalysisImage img, pv;
    ToneDecision tone;
    Settings s;
    if (pw > 0) {
        preview_w_ = pw;
        preview_every_ms_ = preview_every_ms;
        preview_asked_ms_ = steady_ms();
    }
    {
        std::lock_guard<std::mutex> lk(status_m_);
        img = last_img_;
        pv = last_preview_;
        tone = last_tone_;
    }
    {
        std::lock_guard<std::mutex> lk(settings_m_);
        s = settings_;
    }
    json out = {{"ok", true}};

    // Tone curve: 64 log-spaced points from 0.01 nits to 10000 nits.
    std::vector<float> xs;
    for (int i = 0; i < 64; i++)
        xs.push_back(0.01f * std::pow(1e6f, i / 63.0f));
    float target = tone.target_peak_nits > 0 ? tone.target_peak_nits : 1000.0f;
    auto ys = Pipeline::sample_curve(s, target, tone.scene_target_nits, xs);
    out["curve"] = {{"in_nits", xs}, {"out_nits", ys}, {"target_peak_nits", target},
                    {"scene_target_nits", tone.scene_target_nits},
                    {"display_peak_nits", s.display.peak_nits}};

    if (img.width <= 0)
        return out;

    // Waveform scope (analysis/waveform.hpp), sent as base64 bytes.
    {
        WaveformParams wp = wfp;
        wp.display_peak_nits = s.display.peak_nits;
        if (wp.scale == "display") {
            // The same curve the tone-curve graph shows, sampled once.
            std::vector<float> xs(256);
            for (int i = 0; i < 256; i++)
                xs[i] = nits_from_pq(i / 255.0f);
            auto ys = Pipeline::sample_curve(s, target, tone.scene_target_nits, xs);
            wp.tone = [ys](float n) {
                float f = pq_from_nits(n) * 255.0f;
                int i = std::clamp(int(f), 0, 254);
                return ys[i] + (ys[i + 1] - ys[i]) * (f - i);
            };
        }
        Waveform w = compute_waveform(img, wp);
        json traces = json::array();
        for (auto &t : w.traces)
            traces.push_back(base64(t));
        out["waveform"] = {{"columns", w.columns}, {"levels", w.levels}, {"mode", w.mode}, {"scale", w.scale},
                           {"top_nits", w.top_nits}, {"traces", traces}, {"clipped", w.clipped},
                           {"black", w.black}, {"pixels_per_column", img.height * img.width / w.columns}};
        if (!w.colour.empty())
            out["waveform"]["colour"] = base64(w.colour);
    }

    // Preview: the picture through the current tone curve, shown as sRGB in
    // the browser (display nits / display peak). Drawn from its own larger
    // copy when there is one, else from the measurement copy.
    const AnalysisImage &src = pv.width > 0 ? pv : img;
    const int ph = std::max(2, pw * src.height / src.width);
    std::vector<uint8_t> rgb(size_t(pw) * ph * 3);
    {
        // The curve maps each pixel's brightest channel (as the tone mapper
        // measures it); the other channels are scaled with it, so hue and
        // saturation are kept. Both tables are over PQ codes (1024 points).
        constexpr int N = 1024;
        std::vector<float> xs(N);
        for (int i = 0; i < N; i++)
            xs[i] = nits_from_pq(i / float(N - 1));
        auto ys = Pipeline::sample_curve(s, target, tone.scene_target_nits, xs);
        const float peak = std::max(s.display.peak_nits, 1.0f);
        auto lerp = [&](const std::vector<float> &t, float pq) {
            float f = std::clamp(pq, 0.0f, 1.0f) * (N - 1);
            int i = std::min(int(f), N - 2);
            return t[i] + (t[i + 1] - t[i]) * (f - i);
        };
        // sRGB encoding table over linear 0..1.
        std::vector<uint8_t> enc(4096);
        for (int i = 0; i < 4096; i++) {
            float l = i / 4095.0f;
            float v = l <= 0.0031308f ? 12.92f * l : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f;
            enc[i] = uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
        }
        for (int y = 0; y < ph; y++)
            for (int x = 0; x < pw; x++) {
                // Bilinear sample (the copy is usually the same size or a bit larger).
                float fx = std::clamp((x + 0.5f) * src.width / pw - 0.5f, 0.0f, float(src.width - 1));
                float fy = std::clamp((y + 0.5f) * src.height / ph - 0.5f, 0.0f, float(src.height - 1));
                int x0 = int(fx), y0 = int(fy);
                int x1 = std::min(x0 + 1, src.width - 1), y1 = std::min(y0 + 1, src.height - 1);
                float ax = fx - x0, ay = fy - y0;
                const float *a = src.px(x0, y0), *b = src.px(x1, y0), *c = src.px(x0, y1), *d = src.px(x1, y1);
                float pq[3], lin[3];
                for (int k = 0; k < 3; k++)
                    pq[k] = (a[k] * (1 - ax) + b[k] * ax) * (1 - ay) + (c[k] * (1 - ax) + d[k] * ax) * ay;
                const float mpq = std::max({pq[0], pq[1], pq[2]});
                const float mn = lerp(xs, mpq);
                const float scale = mn > 1e-6f ? lerp(ys, mpq) / (mn * peak) : 0.0f;
                for (int k = 0; k < 3; k++)
                    lin[k] = lerp(xs, pq[k]) * scale;
                // BT.2020 -> BT.709 primaries.
                float r = 1.6605f * lin[0] - 0.5876f * lin[1] - 0.0728f * lin[2];
                float g = -0.1246f * lin[0] + 1.1329f * lin[1] - 0.0083f * lin[2];
                float bl = -0.0182f * lin[0] - 0.1006f * lin[1] + 1.1187f * lin[2];
                float v[3] = {r, g, bl};
                for (int k = 0; k < 3; k++)
                    rgb[(size_t(y) * pw + x) * 3 + k] = enc[std::clamp(int(v[k] * 4095.0f + 0.5f), 0, 4095)];
            }
    }
    out["preview"] = {{"width", pw}, {"height", ph}, {"rgb_b64", base64(rgb)}, {"source_width", src.width}};
    // Optionally the measured source picture itself (PQ, BT.2020, 8 bits per
    // channel), for tools that draw their own scopes (and the web demo).
    if (analysis_w > 0) {
        const int aw = std::min(analysis_w, img.width), ah = std::max(2, aw * img.height / img.width);
        std::vector<uint8_t> a(size_t(aw) * ah * 3);
        for (int y = 0; y < ah; y++)
            for (int x = 0; x < aw; x++) {
                const float *p = img.px(x * img.width / aw, y * img.height / ah);
                for (int c = 0; c < 3; c++)
                    a[(size_t(y) * aw + x) * 3 + c] = uint8_t(std::lround(std::clamp(p[c], 0.0f, 1.0f) * 255.0f));
            }
        out["analysis"] = {{"width", aw}, {"height", ah}, {"pq_rgb", base64(a)}};
    }
    return out;
}

json Engine::handle(const json &req)
{
    const std::string cmd = req.value("cmd", "");
    // A tool acting for someone else (kestrel-debug) says so in "via"; it goes
    // to the log under "remote", which the web UI lists on its Security page.
    if (req.contains("via") && req["via"].is_string()) {
        std::string via = req["via"].get<std::string>().substr(0, 300);
        for (char &c : via)
            if (static_cast<unsigned char>(c) < 0x20)
                c = ' ';
        KLOGI("remote", "%s", via.c_str());
    }
    if (cmd == "log") {
        // Recent log lines for the web UI: those after `after` (a seq), newest last.
        const uint64_t after = req.value("after", uint64_t(0));
        const size_t max = std::min<size_t>(req.value("max", size_t(500)), 2000);
        json lines = json::array();
        for (const auto &e : recent_log(after, max))
            lines.push_back({{"seq", e.seq}, {"time", e.time}, {"level", log_level_name(e.level)},
                             {"module", e.module}, {"message", e.message}});
        return {{"ok", true}, {"lines", lines}, {"last", last_log_seq()},
                {"level", log_level_name(log_level())}};
    }
    if (cmd == "status") {
        json st = status_json();
        std::lock_guard<std::mutex> lk(settings_m_);
        st["unsaved"] = unsaved_locked();
        auto vi = doc_.input.virtual_inputs.find(doc_.input.selected);
        const bool any = vi != doc_.input.virtual_inputs.end();
        st["virtual_input"] = {{"id", any ? vi->first : ""}, {"name", any ? vi->second.name : ""}};
        // As chosen (aspect.lock is as applied to the frame on the screen).
        st["aspect_lock"] = {{"lock", pending_.aspect.lock}, {"ratio", pending_.aspect.lock_ratio}};
        return {{"ok", true}, {"status", st}};
    }
    if (cmd == "inputs") {
        // Capture inputs on this box with the user's names; the one in use is
        // marked (its signal comes from the engine, not from probing the device).
        Settings cur;
        std::string active_id;
        {
            std::lock_guard<std::mutex> lk(settings_m_);
            cur = settings_;
        }
        if (cur.input.source == "decklink")
            active_id = "decklink:" + std::to_string(cur.input.decklink_device);
        else if (cur.input.source == "v4l2")
            active_id = "v4l2:" + cur.input.v4l2_device;
        std::vector<CapturePort> ports;
#ifdef KESTREL_WITH_DECKLINK
        for (auto &p : list_decklink_ports())
            ports.push_back(p);
#endif
#ifdef KESTREL_WITH_V4L2
        for (auto &p : list_v4l2_ports())
            ports.push_back(p);
#endif
        json list = json::array();
        for (auto &p : ports) {
            const bool active = p.id == active_id;
            auto nm = cur.input.port_names.find(p.id);
            int signal = p.signal;
            std::string format = p.format;
            if (active) {
                std::lock_guard<std::mutex> lk(status_m_);
                if (source_) {
                    signal = signal_lost_ ? 0 : 1;
                    if (signal) {
                        char f[96];
                        std::snprintf(f, sizeof f, "%dx%d %.3f %s", src_info_.width, src_info_.height, src_info_.fps,
                                      src_info_.hdr ? "HDR" : "SDR");
                        format = f;
                    }
                }
            }
            list.push_back({{"id", p.id}, {"kind", p.kind}, {"device", p.kind == "decklink" ? json(std::stoi(p.device)) : json(p.device)},
                            {"hw_name", p.hw_name}, {"name", nm != cur.input.port_names.end() ? nm->second : ""},
                            {"signal", signal == 1 ? "locked" : signal == 0 ? "none" : "unknown"},
                            {"format", format}, {"active", active}});
        }
        json built = json::array();
#ifdef KESTREL_WITH_DECKLINK
        built.push_back("decklink");
#endif
#ifdef KESTREL_WITH_V4L2
        built.push_back("v4l2");
#endif
        return {{"ok", true}, {"inputs", {{"ports", list}, {"kinds", built}}}};
    }
    if (cmd == "get_settings") {
        std::lock_guard<std::mutex> lk(settings_m_);
        // shared: without the selected virtual input's own values.
        return {{"ok", true}, {"settings", pending_}, {"shared", doc_}, {"unsaved", unsaved_locked()}};
    }
    if (cmd == "get_saved") {
        std::lock_guard<std::mutex> lk(settings_m_);
        return {{"ok", true}, {"settings", saved_}};
    }
    if (cmd == "revert") {
        std::lock_guard<std::mutex> lk(settings_m_);
        revert_locked();
        return {{"ok", true}, {"settings", pending_}, {"unsaved", unsaved_locked()}};
    }
    if (cmd == "scopes") {
        WaveformParams wp;
        wp.mode = req.value("waveform", std::string("max"));
        wp.scale = req.value("scale", std::string("source"));
        wp.colour = req.value("colour", false);
        wp.columns = std::clamp(req.value("columns", 192), 32, 384);
        wp.levels = std::clamp(req.value("levels", 128), 32, 256);
        return scopes_json(std::clamp(req.value("preview_width", 320), 64, 1280), wp,
                           std::clamp(req.value("analysis_width", 0), 0, 384),
                           std::clamp(req.value("preview_every_ms", 200), 0, 2000));
    }
    if (cmd == "schema")
        return {{"ok", true}, {"schema", settings_schema()}};
    if (cmd == "set_settings") {
        if (!req.contains("patch") || !req["patch"].is_object())
            return {{"ok", false}, {"error", "missing patch object"}};
        std::lock_guard<std::mutex> lk(settings_m_);
        const Settings before = pending_;
        // shared: for the shared settings, not the selected input's own
        // (restoring a backup or the base).
        set_doc_locked(edit_settings(doc_, req["patch"], req.value("shared", false)));
        note_compare_change(before);
        return {{"ok", true}, {"settings", pending_}};
    }
    if (cmd == "compare_hold") {
        // Hold the settings as they are now as the comparison's side B, and
        // show the comparison if it is off.
        std::lock_guard<std::mutex> lk(settings_m_);
        held_ = pending_;
        held_valid_ = true;
        if (pending_.compare.mode != "held")
            doc_.compare.mode = pending_.compare.mode = "held";
        settings_version_++;
        KLOGI("engine", "compare: current settings held as B");
        return {{"ok", true}, {"compare", json(pending_)["compare"]}};
    }
    if (cmd == "compare_capture")
        return capture_command(req);
    if (cmd == "compare_capture_status")
        return capture_status();
    if (cmd == "home") {
        // Back to the home input (input.home; auto = Kodi's menus when Kodi
        // is connected): what kestrel-play does when its film ends.
        std::lock_guard<std::mutex> lk(settings_m_);
        set_source_locked(home_source());
        return {{"ok", true}, {"source", pending_.input.source}};
    }
    if (cmd == "save") {
        std::string err;
        std::lock_guard<std::mutex> lk(settings_m_);
        const std::string scope = req.value("scope", std::string("input"));
        if (scope != "input" && scope != "all")
            return {{"ok", false}, {"error", "scope: input | all"}};
        if (!save_locked(scope, &err))
            return {{"ok", false}, {"error", err}};
        return {{"ok", true}};
    }
    if (cmd == "timings") {
        auto s = status_json();
        return {{"ok", true}, {"timings_ms", s["timings_ms"]}, {"counters", s["counters"]}};
    }
    if (cmd == "key" && req.contains("code")) {
        // A raw key (Linux input key code), as if pressed on the remote or a
        // keyboard: state press, release or tap (press + release). Routed like
        // the remote: to Kodi while its menus are shown.
        const int code = req.value("code", 0);
        const std::string st = req.value("state", std::string("tap"));
        if (code <= 0 || code >= 0x300 || (st != "press" && st != "release" && st != "tap"))
            return {{"ok", false}, {"error", "code 1-767, state press | release | tap"}};
        std::lock_guard<std::mutex> lk(keys_m_);
        if (st != "release")
            injected_codes_.push_back({code, 1});
        if (st != "press")
            injected_codes_.push_back({code, 0});
        return {{"ok", true}};
    }
    if (cmd == "key") {
        // Remote keys from outside (web page, CEC bridge, home automation):
        // menu, info, up, down, left, right, ok, back; profiles, patterns (that
        // page of the menu); save, undo (in the menu); osd opens Kestrel's menu
        // even over Kodi's menus (which otherwise get every key).
        static const std::vector<std::string> ok = {"menu", "info", "up", "down", "left", "right", "ok", "back", "osd",
                                                    "profiles", "patterns", "save", "undo"};
        std::string k = req.value("name", "");
        if (std::find(ok.begin(), ok.end(), k) == ok.end())
            return {{"ok", false}, {"error", "unknown key"}};
        std::lock_guard<std::mutex> lk(keys_m_);
        injected_keys_.push_back(k);
        return {{"ok", true}};
    }
    if (cmd == "projector") {
        // Recall a lens memory now (setting up / testing), or just report.
        int mem = req.value("memory", 0);
        if (mem > 0)
            projector_.recall(mem);
        std::string pm = req.value("picture_mode", std::string());
        if (!pm.empty()) {
            std::string type;
            {
                std::lock_guard<std::mutex> lk(settings_m_);
                type = pending_.projector.type;
            }
            for (char &c : pm)
                c = char(std::toupper(uint8_t(c)));
            if (!picture_mode_valid(type, pm))
                return {{"ok", false}, {"error", type == "sony" ? "Sony presets are numbers" : "JVC modes are two hex characters"}};
            projector_.picture_mode(pm);
        }
        return {{"ok", true}, {"memory", projector_.last_sent()}, {"picture_mode", projector_.last_mode()},
                {"error", projector_.last_error()}};
    }
    if (cmd == "bypass") {
        {
            std::lock_guard<std::mutex> lk(status_m_);
            bypass_.tonemap = req.value("tonemap", bypass_.tonemap);
            bypass_.interp = req.value("interp", bypass_.interp);
            bypass_.warp = req.value("warp", bypass_.warp);
            bypass_.lut = req.value("lut", bypass_.lut);
            bypass_.ai_limit = req.value("ai_limit", bypass_.ai_limit);
        }
        settings_version_++;
        return {{"ok", true}};
    }
    if (cmd == "trace") {
        // One line per output frame (~40 MB an hour at 120 Hz): it stops by
        // itself at max_mb (default 256, at most 4096) so it cannot fill the disk.
        std::string path = req.value("path", "");
        const double max_mb = std::clamp(req.value("max_mb", 256.0), 0.01, 4096.0);
        std::lock_guard<std::mutex> lk(status_m_);
        if (trace_) {
            std::fclose(trace_);
            trace_ = nullptr;
        }
        trace_on_ = false;
        if (!path.empty()) {
            trace_ = std::fopen(path.c_str(), "w");
            if (!trace_)
                return {{"ok", false}, {"error", "cannot write " + path}};
            trace_path_ = path;
            trace_bytes_ = 0;
            trace_max_ = (long long)(max_mb * 1024 * 1024);
            KLOGI("debug", "trace to %s (stops at %.0f MB)", path.c_str(), max_mb);
        }
        trace_on_ = trace_ != nullptr;
        return {{"ok", true}, {"tracing", trace_ != nullptr}};
    }
    if (cmd == "tap") {
        std::string stage = req.value("stage", "final");
        if (stage != "working" && stage != "synth" && stage != "flow" && stage != "final" && stage != "synthset")
            return {{"ok", false}, {"error", "stage must be working, synth, synthset, flow or final"}};
        tap_stage_ = stage;
        tap_path_ = req.value("path", "/tmp/kestrel-" + stage + ".pfm");
        tap_pending_ = true;
        return {{"ok", true}, {"path", tap_path_}};
    }
    if (cmd == "freeze") {
        frozen_ = req.value("on", true);
        // None while a film loops, the input changes or nothing plays.
        std::lock_guard<std::mutex> lk(status_m_);
        if (source_)
            source_->set_paused(frozen_);
        return {{"ok", true}, {"frozen", frozen_.load()}};
    }
    if (cmd == "step") {
        step_requests_ += std::max(1, req.value("n", 1));
        return {{"ok", true}};
    }
    if (cmd == "pause") {
        pause_req_ = req.value("on", !pause_req_.load());
        return {{"ok", true}, {"paused", pause_req_.load()}};
    }
    if (cmd == "seek") {
        double to = req.contains("to") ? req["to"].get<double>() : position_.load() + req.value("by", 0.0);
        seek_to_ = std::max(0.0, to);
        seek_req_ = true;
        return {{"ok", true}, {"to", seek_to_.load()}};
    }
    if (cmd == "stop") {
        stop_ = true;
        return {{"ok", true}};
    }
    return {{"ok", false}, {"error", "unknown command '" + cmd + "'"}};
}

} // namespace kestrel
