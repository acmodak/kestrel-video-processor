// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/settings.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <sstream>

namespace kestrel {

using json = nlohmann::json;

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(DisplaySettings, peak_nits, black_nits, output,
                                                gamma, primaries, width, height, refresh_hz)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ToneMapSettings, enabled, curve, percentile,
                                                min_peak_nits, max_peak_nits, smoothing_frames,
                                                scene_low, scene_high, lookahead_frames,
                                                contrast_recovery, knee_offset, brightness)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AspectSettings, auto_detect, screen_aspect, mode,
                                                nls_strength, nls_center, anamorphic_factor,
                                                vertical_anchor, mask_top, mask_bottom, mask_left,
                                                mask_right, detect_threshold, detect_hold_frames,
                                                keep_subtitles)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ScalingSettings, upscaler, downscaler, antiringing,
                                                deband)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(InterpSettings, enabled, mode, flow_backend,
                                                model_path, flow_width, target_hz, strength,
                                                confidence, scene_cut)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CalibrationSettings, enabled, lut3d_path)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(InputSettings, source, path, decklink_device, loop, hwdec)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AudioSettings, device, passthrough, delay_ms)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(OutputSettings, sink, path, display_index,
                                                max_frames)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ServerSettings, enabled, bind, port)

static void to_json(json &j, const GeometrySettings &g)
{
    json pts = json::array();
    for (auto &p : g.points)
        pts.push_back({p[0], p[1]});
    j = json{{"enabled", g.enabled}, {"points", pts}, {"barrel", g.barrel}};
}

static void from_json(const json &j, GeometrySettings &g)
{
    g.enabled = j.value("enabled", g.enabled);
    g.barrel = j.value("barrel", g.barrel);
    if (j.contains("points") && j["points"].is_array()) {
        const auto &pts = j["points"];
        for (size_t i = 0; i < 8 && i < pts.size(); i++) {
            if (pts[i].is_array() && pts[i].size() == 2) {
                g.points[i][0] = pts[i][0].get<float>();
                g.points[i][1] = pts[i][1].get<float>();
            }
        }
    }
}

void to_json(json &j, const Settings &s)
{
    j = json{{"display", s.display},   {"tonemap", s.tonemap},         {"aspect", s.aspect},
             {"geometry", s.geometry}, {"scaling", s.scaling},         {"interp", s.interp},
             {"calibration", s.calibration}, {"input", s.input},       {"audio", s.audio},
             {"output", s.output},
             {"server", s.server},     {"log_level", s.log_level}};
}

void from_json(const json &j, Settings &s)
{
    Settings d;
    s.display = j.value("display", d.display);
    s.tonemap = j.value("tonemap", d.tonemap);
    s.aspect = j.value("aspect", d.aspect);
    if (j.contains("geometry"))
        from_json(j.at("geometry"), s.geometry);
    s.scaling = j.value("scaling", d.scaling);
    s.interp = j.value("interp", d.interp);
    s.calibration = j.value("calibration", d.calibration);
    s.input = j.value("input", d.input);
    s.audio = j.value("audio", d.audio);
    s.output = j.value("output", d.output);
    s.server = j.value("server", d.server);
    s.log_level = j.value("log_level", d.log_level);
}

// ---- ranges -------------------------------------------------------------------

namespace {

template <typename T>
struct Range {
    const char *path;
    T min, max;
    std::function<T *(Settings &)> get;
};

struct Choice {
    const char *path;
    std::vector<std::string> options;
    std::function<std::string *(Settings &)> get;
};

const std::vector<Range<float>> &float_ranges()
{
    static const std::vector<Range<float>> r = {
        {"display.peak_nits", 20, 10000, [](Settings &s) { return &s.display.peak_nits; }},
        {"display.black_nits", 0, 5, [](Settings &s) { return &s.display.black_nits; }},
        {"display.refresh_hz", 0, 240, [](Settings &s) { return &s.display.refresh_hz; }},
        {"tonemap.percentile", 90, 100, [](Settings &s) { return &s.tonemap.percentile; }},
        {"tonemap.min_peak_nits", 50, 1000, [](Settings &s) { return &s.tonemap.min_peak_nits; }},
        {"tonemap.max_peak_nits", 400, 10000, [](Settings &s) { return &s.tonemap.max_peak_nits; }},
        {"tonemap.smoothing_frames", 1, 500, [](Settings &s) { return &s.tonemap.smoothing_frames; }},
        {"tonemap.scene_low", 0, 20, [](Settings &s) { return &s.tonemap.scene_low; }},
        {"tonemap.scene_high", 0, 20, [](Settings &s) { return &s.tonemap.scene_high; }},
        {"tonemap.contrast_recovery", 0, 2, [](Settings &s) { return &s.tonemap.contrast_recovery; }},
        {"tonemap.knee_offset", 0.5f, 2, [](Settings &s) { return &s.tonemap.knee_offset; }},
        {"tonemap.brightness", -2, 2, [](Settings &s) { return &s.tonemap.brightness; }},
        {"aspect.screen_aspect", 1.0f, 3.0f, [](Settings &s) { return &s.aspect.screen_aspect; }},
        {"aspect.nls_strength", 0, 1, [](Settings &s) { return &s.aspect.nls_strength; }},
        {"aspect.nls_center", 0, 1, [](Settings &s) { return &s.aspect.nls_center; }},
        {"aspect.anamorphic_factor", 1, 2, [](Settings &s) { return &s.aspect.anamorphic_factor; }},
        {"aspect.mask_top", 0, 0.45f, [](Settings &s) { return &s.aspect.mask_top; }},
        {"aspect.mask_bottom", 0, 0.45f, [](Settings &s) { return &s.aspect.mask_bottom; }},
        {"aspect.mask_left", 0, 0.45f, [](Settings &s) { return &s.aspect.mask_left; }},
        {"aspect.mask_right", 0, 0.45f, [](Settings &s) { return &s.aspect.mask_right; }},
        {"aspect.detect_threshold", 0.005f, 0.2f, [](Settings &s) { return &s.aspect.detect_threshold; }},
        {"geometry.barrel", -0.5f, 0.5f, [](Settings &s) { return &s.geometry.barrel; }},
        {"scaling.antiringing", 0, 1, [](Settings &s) { return &s.scaling.antiringing; }},
        {"interp.target_hz", 0, 240, [](Settings &s) { return &s.interp.target_hz; }},
        {"interp.strength", 0, 1, [](Settings &s) { return &s.interp.strength; }},
        {"interp.confidence", 0, 1, [](Settings &s) { return &s.interp.confidence; }},
        {"interp.scene_cut", 0.5f, 50, [](Settings &s) { return &s.interp.scene_cut; }},
        {"audio.delay_ms", -500, 500, [](Settings &s) { return &s.audio.delay_ms; }},
    };
    return r;
}

const std::vector<Range<int>> &int_ranges()
{
    static const std::vector<Range<int>> r = {
        {"display.width", 640, 7680, [](Settings &s) { return &s.display.width; }},
        {"display.height", 360, 4320, [](Settings &s) { return &s.display.height; }},
        {"tonemap.lookahead_frames", 0, 16, [](Settings &s) { return &s.tonemap.lookahead_frames; }},
        {"aspect.detect_hold_frames", 1, 240, [](Settings &s) { return &s.aspect.detect_hold_frames; }},
        {"interp.flow_width", 128, 3840, [](Settings &s) { return &s.interp.flow_width; }},
        {"server.port", 1, 65535, [](Settings &s) { return &s.server.port; }},
        {"output.max_frames", 0, 1 << 30, [](Settings &s) { return &s.output.max_frames; }},
    };
    return r;
}

const std::vector<Choice> &choices()
{
    static const std::vector<Choice> c = {
        {"display.output", {"sdr_bt709", "sdr_bt2020", "hdr10"}, [](Settings &s) { return &s.display.output; }},
        {"display.gamma", {"bt1886", "2.2", "2.4"}, [](Settings &s) { return &s.display.gamma; }},
        {"display.primaries", {"bt709", "p3", "bt2020"}, [](Settings &s) { return &s.display.primaries; }},
        {"tonemap.curve", {"spline", "bt2390", "bt2446a", "st2094_40", "reinhard", "mobius", "hable", "clip"},
         [](Settings &s) { return &s.tonemap.curve; }},
        {"aspect.mode", {"fit", "fill_height", "fill_width", "nls", "crop_fill"}, [](Settings &s) { return &s.aspect.mode; }},
        {"aspect.vertical_anchor", {"center", "top", "bottom"}, [](Settings &s) { return &s.aspect.vertical_anchor; }},
        {"scaling.upscaler", {"ewa_lanczossharp", "ewa_lanczos", "lanczos", "spline36", "bicubic", "mitchell", "bilinear"},
         [](Settings &s) { return &s.scaling.upscaler; }},
        {"scaling.downscaler", {"mitchell", "hermite", "lanczos", "ewa_lanczos", "bicubic", "bilinear"},
         [](Settings &s) { return &s.scaling.downscaler; }},
        {"interp.mode", {"repeat", "blend", "flow"}, [](Settings &s) { return &s.interp.mode; }},
        {"interp.flow_backend", {"cpu", "tensorrt", "nvof"}, [](Settings &s) { return &s.interp.flow_backend; }},
        {"input.source", {"testpattern", "file", "decklink", "idle"}, [](Settings &s) { return &s.input.source; }},
        {"input.hwdec", {"auto", "cuda", "vaapi", "vulkan", "no"}, [](Settings &s) { return &s.input.hwdec; }},
        {"output.sink", {"display", "window", "y4m", "null", "null-paced"}, [](Settings &s) { return &s.output.sink; }},
        {"log_level", {"debug", "info", "warn", "error"}, [](Settings &s) { return &s.log_level; }},
    };
    return c;
}

} // namespace

std::vector<std::string> Settings::sanitize()
{
    std::vector<std::string> changed;
    for (auto &r : float_ranges()) {
        float *v = r.get(*this);
        float c = std::isfinite(*v) ? std::clamp(*v, r.min, r.max) : r.min;
        if (c != *v) { *v = c; changed.emplace_back(r.path); }
    }
    for (auto &r : int_ranges()) {
        int *v = r.get(*this);
        int c = std::clamp(*v, r.min, r.max);
        if (c != *v) { *v = c; changed.emplace_back(r.path); }
    }
    for (auto &c : choices()) {
        std::string *v = c.get(*this);
        if (std::find(c.options.begin(), c.options.end(), *v) == c.options.end()) {
            *v = c.options.front();
            changed.emplace_back(c.path);
        }
    }
    for (auto &p : geometry.points)
        for (float &f : p)
            f = std::isfinite(f) ? std::clamp(f, -0.25f, 0.25f) : 0.0f;
    if (tonemap.scene_high < tonemap.scene_low)
        std::swap(tonemap.scene_high, tonemap.scene_low);
    if (tonemap.max_peak_nits < tonemap.min_peak_nits)
        tonemap.max_peak_nits = tonemap.min_peak_nits;
    return changed;
}

Settings merge_settings(const Settings &base, const json &patch)
{
    json j = base;
    j.merge_patch(patch);
    Settings out = j.get<Settings>();
    out.sanitize();
    return out;
}

bool load_settings(const std::string &path, Settings &out, std::string *err)
{
    std::ifstream f(path);
    if (!f) {
        if (err) *err = "cannot open " + path;
        return false;
    }
    try {
        json j = json::parse(f, nullptr, true, /*ignore_comments=*/true);
        out = j.get<Settings>();
        out.sanitize();
        return true;
    } catch (const std::exception &e) {
        if (err) *err = e.what();
        return false;
    }
}

bool save_settings(const std::string &path, const Settings &s, std::string *err)
{
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) {
            if (err) *err = "cannot write " + tmp;
            return false;
        }
        f << json(s).dump(2) << "\n";
        if (!f.good()) {
            if (err) *err = "write failed";
            return false;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (err) *err = "rename failed";
        return false;
    }
    return true;
}

json settings_schema()
{
    json out = json::object();
    for (auto &r : float_ranges())
        out[r.path] = {{"type", "float"}, {"min", r.min}, {"max", r.max}};
    for (auto &r : int_ranges())
        out[r.path] = {{"type", "int"}, {"min", r.min}, {"max", r.max}};
    for (auto &c : choices())
        out[c.path] = {{"type", "choice"}, {"options", c.options}};
    for (const char *b : {"tonemap.enabled", "aspect.auto_detect", "aspect.keep_subtitles",
                          "geometry.enabled", "scaling.deband", "interp.enabled",
                          "calibration.enabled", "input.loop", "server.enabled", "audio.passthrough"})
        out[b] = {{"type", "bool"}};
    for (const char *s : {"input.path", "output.path", "interp.model_path", "calibration.lut3d_path",
                          "audio.device"})
        out[s] = {{"type", "string"}};
    out["geometry.points"] = {{"type", "points8"}, {"min", -0.25}, {"max", 0.25}};
    return out;
}

} // namespace kestrel
