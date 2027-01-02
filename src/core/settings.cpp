// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/settings.hpp"

#include "control/projector.hpp"
#include "io/setup_patterns.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <sstream>
#include <stdexcept>

namespace kestrel {

using json = nlohmann::json;

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(DisplaySettings, peak_nits, black_nits, output,
                                                gamma, primaries, width, height, refresh_hz)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ToneMapSettings, enabled, curve, percentile,
                                                min_peak_nits, max_peak_nits, smoothing_frames,
                                                scene_low, scene_high, scene_window_frames, lookahead_frames, lookahead_auto, scene_memory_s,
                                                contrast_recovery, knee_offset, brightness, knee, steepness,
                                                scene_target, bright_area_limit, target_speed, target_hold)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(LookSettings, shadows, contrast, saturation, highlight_desat,
                                                gamut_compress)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AspectSettings, auto_detect, screen_aspect, projector_zoom, mode,
                                                nls_strength, nls_center, nls_squeeze, nls_crop, anamorphic_factor,
                                                vertical_anchor, mask_top, mask_bottom, mask_left,
                                                mask_right, detect_threshold, detect_hold_frames,
                                                dark_frame_nits, keep_subtitles, lock, lock_ratio, lock_keep)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ScalingSettings, upscale, upscaler, downscaler, antiringing,
                                                deband, ai_upscaler, ai_shader_path)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(InterpSettings, enabled, mode, flow_backend,
                                                model_path, ncnn_model_path, flow_width, target_hz, strength,
                                                confidence, scene_cut, still_px, flow_fail, cut_match, adapt_seconds,
                                                adapt_whole, even_motion, even_film, occlusion_mask)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CalibrationSettings, enabled, lut3d_path, lut3d_path_hdr,
                                                generator, generator_host, generator_port, lut_on_patterns)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(VirtualInput, name, port, settings)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(InputSettings, source, path, decklink_device, v4l2_device,
                                                capture_signal, signal_grace_s, port_names, virtual_inputs, selected, kodi_host, kodi_socket, kodi_display, home, remote, loop, hwdec,
                                                game_mode, pattern, pattern_signal, pattern_level)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AudioSettings, device, screen, light_ports, passthrough, delay_ms, languages, track)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ProjectorSettings, type, host, port, password, follow,
                                                hold_seconds, memory_narrow, memory_medium, memory_wide, picture_mode_sdr, picture_mode_hdr)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SubtitleSettings, mode, languages, track, scale, nits,
                                                placement, margin)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(OutputSettings, sink, path, display_index, display_name,
                                                max_frames, queue_frames)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CompareSettings, mode, layout, split, line)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ServerSettings, enabled, bind, port)

bool GeometrySettings::any_correction() const
{
    if (!enabled)
        return false;
    for (auto &p : points)
        if (p[0] != 0 || p[1] != 0)
            return true;
    for (float f : grid)
        if (f != 0)
            return true;
    for (float f : conv)
        if (f != 0)
            return true;
    return barrel != 0 || barrel_k2 != 0 || curve_edge_height != 0 || curve_smile != 0 ||
           red_x != 0 || red_y != 0 || blue_x != 0 || blue_y != 0;
}

// Resample a grid of offsets (rows x cols x comps) to a new size with bilinear
// interpolation, so changing the grid density keeps the shape already set.
std::vector<float> resample_grid_n(const std::vector<float> &g, int comps, int cols, int rows, int ncols, int nrows)
{
    std::vector<float> out(size_t(std::max(ncols, 0)) * std::max(nrows, 0) * comps, 0.0f);
    if (cols < 2 || rows < 2 || g.size() != size_t(cols) * rows * comps || ncols < 2 || nrows < 2)
        return out;
    for (int j = 0; j < nrows; j++)
        for (int i = 0; i < ncols; i++) {
            float x = float(i) / (ncols - 1) * (cols - 1), y = float(j) / (nrows - 1) * (rows - 1);
            int x0 = std::min(int(x), cols - 2), y0 = std::min(int(y), rows - 2);
            float fx = x - x0, fy = y - y0;
            for (int c = 0; c < comps; c++) {
                auto at = [&](int xx, int yy) { return g[(size_t(yy) * cols + xx) * comps + c]; };
                float top = at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx;
                float bot = at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx;
                out[(size_t(j) * ncols + i) * comps + c] = top * (1 - fy) + bot * fy;
            }
        }
    return out;
}

std::vector<float> resample_grid(const std::vector<float> &g, int cols, int rows, int ncols, int nrows)
{
    return resample_grid_n(g, 2, cols, rows, ncols, nrows);
}

// A rows x cols grid of `comps`-value points as nested JSON arrays.
static json grid_to_json(const std::vector<float> &g, int comps, int cols, int rows)
{
    json out = json::array();
    for (int r = 0; r < rows; r++) {
        json row = json::array();
        for (int c = 0; c < cols; c++) {
            json pt = json::array();
            for (int k = 0; k < comps; k++) {
                size_t i = (size_t(r) * cols + c) * comps + k;
                pt.push_back(i < g.size() ? g[i] : 0.0f);
            }
            row.push_back(pt);
        }
        out.push_back(row);
    }
    return out;
}

// Reads a grid stored as rows of points. If its own size differs from the
// wanted cols x rows (the user changed the density), it is resampled.
static std::vector<float> grid_from_json(const json &j, const char *key, int comps, int want_c, int want_r,
                                         std::vector<float> have, int have_c, int have_r)
{
    if (j.contains(key) && j[key].is_array()) {
        const auto &rows = j[key];
        have_r = int(rows.size());
        have_c = have_r && rows[0].is_array() ? int(rows[0].size()) : 0;
        have.assign(size_t(have_c) * have_r * comps, 0.0f);
        for (int r = 0; r < have_r; r++) {
            if (!rows[r].is_array())
                continue;
            for (int c = 0; c < have_c && c < int(rows[r].size()); c++) {
                const auto &pt = rows[r][c];
                if (!pt.is_array() || int(pt.size()) != comps)
                    continue;
                for (int k = 0; k < comps; k++)
                    if (pt[k].is_number())
                        have[(size_t(r) * have_c + c) * comps + k] = pt[k].get<float>();
            }
        }
    }
    if (have_c == want_c && have_r == want_r)
        return have;
    return resample_grid_n(have, comps, have_c, have_r, want_c, want_r);
}

static void to_json(json &j, const GeometrySettings &g)
{
    json pts = json::array();
    for (auto &p : g.points)
        pts.push_back({p[0], p[1]});
    j = json{{"enabled", g.enabled},
             {"points", pts},
             {"barrel", g.barrel},
             {"barrel_k2", g.barrel_k2},
             {"lens_center_y", g.lens_center_y},
             {"curve_edge_height", g.curve_edge_height},
             {"curve_smile", g.curve_smile},
             {"grid_cols", g.grid_cols},
             {"grid_rows", g.grid_rows},
             {"grid", grid_to_json(g.grid, 2, g.grid_cols, g.grid_rows)},
             {"red_x", g.red_x}, {"red_y", g.red_y},
             {"blue_x", g.blue_x}, {"blue_y", g.blue_y},
             {"conv_cols", g.conv_cols},
             {"conv_rows", g.conv_rows},
             {"conv", grid_to_json(g.conv, 4, g.conv_cols, g.conv_rows)},
             {"pattern", g.pattern},
             {"pattern_focus", g.pattern_focus}};
}

static void from_json(const json &j, GeometrySettings &g)
{
    g.enabled = j.value("enabled", g.enabled);
    g.barrel = j.value("barrel", g.barrel);
    g.barrel_k2 = j.value("barrel_k2", g.barrel_k2);
    g.lens_center_y = j.value("lens_center_y", g.lens_center_y);
    g.curve_edge_height = j.value("curve_edge_height", g.curve_edge_height);
    g.curve_smile = j.value("curve_smile", g.curve_smile);
    g.red_x = j.value("red_x", g.red_x);
    g.red_y = j.value("red_y", g.red_y);
    g.blue_x = j.value("blue_x", g.blue_x);
    g.blue_y = j.value("blue_y", g.blue_y);
    g.pattern = j.value("pattern", g.pattern);
    g.pattern_focus = j.value("pattern_focus", g.pattern_focus);
    if (j.contains("points") && j["points"].is_array()) {
        const auto &pts = j["points"];
        for (size_t i = 0; i < 8 && i < pts.size(); i++) {
            if (pts[i].is_array() && pts[i].size() == 2) {
                g.points[i][0] = pts[i][0].get<float>();
                g.points[i][1] = pts[i][1].get<float>();
            }
        }
    }
    // Grids are stored as rows of points; a changed density resamples them.
    int want_c = j.value("grid_cols", g.grid_cols), want_r = j.value("grid_rows", g.grid_rows);
    g.grid = grid_from_json(j, "grid", 2, want_c, want_r, g.grid, g.grid_cols, g.grid_rows);
    g.grid_cols = want_c;
    g.grid_rows = want_r;
    int conv_c = j.value("conv_cols", g.conv_cols), conv_r = j.value("conv_rows", g.conv_rows);
    g.conv = grid_from_json(j, "conv", 4, conv_c, conv_r, g.conv, g.conv_cols, g.conv_rows);
    g.conv_cols = conv_c;
    g.conv_rows = conv_r;
}

void to_json(json &j, const Settings &s)
{
    j = json{{"display", s.display},   {"tonemap", s.tonemap},         {"look", s.look},  {"aspect", s.aspect},
             {"geometry", s.geometry}, {"scaling", s.scaling},         {"interp", s.interp},
             {"calibration", s.calibration}, {"input", s.input},       {"audio", s.audio},
             {"subtitles", s.subtitles},       {"projector", s.projector},
             {"output", s.output},     {"compare", s.compare},
             {"server", s.server},     {"log_level", s.log_level},
             {"log_debug_hours", s.log_debug_hours}};
}

void from_json(const json &j, Settings &s)
{
    Settings d;
    s.display = j.value("display", d.display);
    s.tonemap = j.value("tonemap", d.tonemap);
    s.look = j.value("look", d.look);
    s.aspect = j.value("aspect", d.aspect);
    if (j.contains("geometry"))
        from_json(j.at("geometry"), s.geometry);
    s.scaling = j.value("scaling", d.scaling);
    s.interp = j.value("interp", d.interp);
    s.calibration = j.value("calibration", d.calibration);
    s.input = j.value("input", d.input);
    s.audio = j.value("audio", d.audio);
    s.subtitles = j.value("subtitles", d.subtitles);
    s.projector = j.value("projector", d.projector);
    s.output = j.value("output", d.output);
    s.compare = j.value("compare", d.compare);
    s.server = j.value("server", d.server);
    s.log_level = j.value("log_level", d.log_level);
    s.log_debug_hours = j.value("log_debug_hours", d.log_debug_hours);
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
        {"tonemap.scene_window_frames", 1, 240, [](Settings &s) { return &s.tonemap.scene_window_frames; }},
        {"tonemap.contrast_recovery", 0, 2, [](Settings &s) { return &s.tonemap.contrast_recovery; }},
        {"tonemap.knee_offset", 0.5f, 2, [](Settings &s) { return &s.tonemap.knee_offset; }},
        {"tonemap.knee", 0.2f, 0.9f, [](Settings &s) { return &s.tonemap.knee; }},
        {"tonemap.steepness", 0, 1, [](Settings &s) { return &s.tonemap.steepness; }},
        {"tonemap.scene_target", 0, 100, [](Settings &s) { return &s.tonemap.scene_target; }},
        {"tonemap.bright_area_limit", 0, 5, [](Settings &s) { return &s.tonemap.bright_area_limit; }},
        {"tonemap.target_speed", 0.05f, 4, [](Settings &s) { return &s.tonemap.target_speed; }},
        {"tonemap.target_hold", 0, 1, [](Settings &s) { return &s.tonemap.target_hold; }},
        {"tonemap.brightness", -2, 2, [](Settings &s) { return &s.tonemap.brightness; }},
        {"compare.split", 0.05f, 0.95f, [](Settings &s) { return &s.compare.split; }},
        {"tonemap.scene_memory_s", 0, 120, [](Settings &s) { return &s.tonemap.scene_memory_s; }},
        {"look.shadows", -1, 1, [](Settings &s) { return &s.look.shadows; }},
        {"look.contrast", -1, 1, [](Settings &s) { return &s.look.contrast; }},
        {"look.saturation", -1, 1, [](Settings &s) { return &s.look.saturation; }},
        {"look.highlight_desat", 0, 1, [](Settings &s) { return &s.look.highlight_desat; }},
        {"look.gamut_compress", 0, 1, [](Settings &s) { return &s.look.gamut_compress; }},
        {"input.signal_grace_s", 0.2f, 10, [](Settings &s) { return &s.input.signal_grace_s; }},
        {"aspect.screen_aspect", 1.0f, 3.0f, [](Settings &s) { return &s.aspect.screen_aspect; }},
        {"aspect.nls_strength", 0, 1, [](Settings &s) { return &s.aspect.nls_strength; }},
        {"aspect.nls_center", 0, 1, [](Settings &s) { return &s.aspect.nls_center; }},
        {"aspect.nls_squeeze", 0, 1, [](Settings &s) { return &s.aspect.nls_squeeze; }},
        {"aspect.nls_crop", 0, 0.25f, [](Settings &s) { return &s.aspect.nls_crop; }},
        {"aspect.anamorphic_factor", 1, 2, [](Settings &s) { return &s.aspect.anamorphic_factor; }},
        {"aspect.mask_top", 0, 0.45f, [](Settings &s) { return &s.aspect.mask_top; }},
        {"aspect.mask_bottom", 0, 0.45f, [](Settings &s) { return &s.aspect.mask_bottom; }},
        {"aspect.mask_left", 0, 0.45f, [](Settings &s) { return &s.aspect.mask_left; }},
        {"aspect.mask_right", 0, 0.45f, [](Settings &s) { return &s.aspect.mask_right; }},
        {"aspect.detect_threshold", 0.005f, 0.2f, [](Settings &s) { return &s.aspect.detect_threshold; }},
        {"aspect.dark_frame_nits", 0, 50, [](Settings &s) { return &s.aspect.dark_frame_nits; }},
        {"aspect.lock_ratio", 1.0f, 3.0f, [](Settings &s) { return &s.aspect.lock_ratio; }},
        {"geometry.barrel", -0.5f, 0.5f, [](Settings &s) { return &s.geometry.barrel; }},
        {"subtitles.scale", 0.5f, 2.0f, [](Settings &s) { return &s.subtitles.scale; }},
        {"projector.hold_seconds", 0, 120, [](Settings &s) { return &s.projector.hold_seconds; }},
        {"subtitles.nits", 20, 400, [](Settings &s) { return &s.subtitles.nits; }},
        {"subtitles.margin", 0, 0.3f, [](Settings &s) { return &s.subtitles.margin; }},
        {"geometry.barrel_k2", -0.5f, 0.5f, [](Settings &s) { return &s.geometry.barrel_k2; }},
        {"geometry.lens_center_y", -0.5f, 0.5f, [](Settings &s) { return &s.geometry.lens_center_y; }},
        {"geometry.curve_edge_height", -0.15f, 0.15f, [](Settings &s) { return &s.geometry.curve_edge_height; }},
        {"geometry.curve_smile", -0.15f, 0.15f, [](Settings &s) { return &s.geometry.curve_smile; }},
        {"geometry.red_x", -4, 4, [](Settings &s) { return &s.geometry.red_x; }},
        {"geometry.red_y", -4, 4, [](Settings &s) { return &s.geometry.red_y; }},
        {"geometry.blue_x", -4, 4, [](Settings &s) { return &s.geometry.blue_x; }},
        {"geometry.blue_y", -4, 4, [](Settings &s) { return &s.geometry.blue_y; }},
        {"scaling.antiringing", 0, 1, [](Settings &s) { return &s.scaling.antiringing; }},
        {"interp.target_hz", 0, 240, [](Settings &s) { return &s.interp.target_hz; }},
        {"interp.strength", 0, 1, [](Settings &s) { return &s.interp.strength; }},
        {"interp.confidence", 0, 1, [](Settings &s) { return &s.interp.confidence; }},
        {"interp.scene_cut", 0.5f, 50, [](Settings &s) { return &s.interp.scene_cut; }},
        {"interp.still_px", 0, 4, [](Settings &s) { return &s.interp.still_px; }},
        {"interp.flow_fail", 5, 100, [](Settings &s) { return &s.interp.flow_fail; }},
        {"interp.cut_match", 0, 1, [](Settings &s) { return &s.interp.cut_match; }},
        {"interp.adapt_seconds", 0, 30, [](Settings &s) { return &s.interp.adapt_seconds; }},
        {"log_debug_hours", 0, 168, [](Settings &s) { return &s.log_debug_hours; }},
        {"audio.delay_ms", -500, 500, [](Settings &s) { return &s.audio.delay_ms; }},
        {"input.pattern_level", 0, 100, [](Settings &s) { return &s.input.pattern_level; }},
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
        {"output.queue_frames", 2, 8, [](Settings &s) { return &s.output.queue_frames; }},
        {"input.decklink_device", 0, 15, [](Settings &s) { return &s.input.decklink_device; }},
        {"subtitles.track", -2, 1 << 20, [](Settings &s) { return &s.subtitles.track; }},
        {"audio.track", -1, 1 << 20, [](Settings &s) { return &s.audio.track; }},
        {"projector.port", 0, 65535, [](Settings &s) { return &s.projector.port; }},
        {"calibration.generator_port", 1, 65535, [](Settings &s) { return &s.calibration.generator_port; }},
        {"projector.memory_narrow", 0, 10, [](Settings &s) { return &s.projector.memory_narrow; }},
        {"projector.memory_medium", 0, 10, [](Settings &s) { return &s.projector.memory_medium; }},
        {"projector.memory_wide", 0, 10, [](Settings &s) { return &s.projector.memory_wide; }},
        {"geometry.pattern_focus", -1, 1000 + 9 * 9 - 1, [](Settings &s) { return &s.geometry.pattern_focus; }},
    };
    return r;
}

const std::vector<Choice> &choices()
{
    static const std::vector<Choice> c = {
        {"display.output", {"sdr_bt709", "sdr_bt2020", "hdr10"}, [](Settings &s) { return &s.display.output; }},
        {"display.gamma", {"bt1886", "2.2", "2.4"}, [](Settings &s) { return &s.display.gamma; }},
        {"display.primaries", {"bt709", "p3", "bt2020"}, [](Settings &s) { return &s.display.primaries; }},
        {"tonemap.curve", {"kestrel", "spline", "bt2390", "bt2446a", "st2094_40", "reinhard", "mobius", "hable", "clip"},
         [](Settings &s) { return &s.tonemap.curve; }},
        {"aspect.mode", {"fit", "fill_height", "fill_width", "nls", "crop_fill"}, [](Settings &s) { return &s.aspect.mode; }},
        {"aspect.lock", {"auto", "hold", "widen", "ratio"}, [](Settings &s) { return &s.aspect.lock; }},
        {"aspect.vertical_anchor", {"center", "top", "bottom"}, [](Settings &s) { return &s.aspect.vertical_anchor; }},
        {"scaling.upscaler", {"ewa_lanczossharp", "ewa_lanczos", "lanczos", "spline36", "bicubic", "mitchell", "bilinear"},
         [](Settings &s) { return &s.scaling.upscaler; }},
        {"scaling.downscaler", {"mitchell", "hermite", "lanczos", "ewa_lanczos", "bicubic", "bilinear"},
         [](Settings &s) { return &s.scaling.downscaler; }},
        {"scaling.ai_upscaler", {"off", "artcnn_c4f16", "artcnn_c4f32", "file"},
         [](Settings &s) { return &s.scaling.ai_upscaler; }},
        {"interp.mode", {"repeat", "blend", "flow"}, [](Settings &s) { return &s.interp.mode; }},
        {"interp.flow_backend", {"auto", "cpu", "tensorrt", "ncnn", "nvof"}, [](Settings &s) { return &s.interp.flow_backend; }},
        {"input.source", {"testpattern", "file", "decklink", "v4l2", "kodi", "idle", "patterns", "testcapture"}, [](Settings &s) { return &s.input.source; }},
        {"input.hwdec", {"auto", "cuda", "vaapi", "vulkan", "v4l2request", "no"}, [](Settings &s) { return &s.input.hwdec; }},
        {"output.sink", {"display", "window", "y4m", "null", "null-paced"}, [](Settings &s) { return &s.output.sink; }},
        {"log_level", {"debug", "info", "warn", "error"}, [](Settings &s) { return &s.log_level; }},
        {"geometry.pattern", {"off", "grid", "points", "convergence"}, [](Settings &s) { return &s.geometry.pattern; }},
        {"subtitles.mode", {"auto", "off", "forced", "on"}, [](Settings &s) { return &s.subtitles.mode; }},
        {"subtitles.placement", {"screen", "picture"}, [](Settings &s) { return &s.subtitles.placement; }},
        {"input.game_mode", {"auto", "off", "on"}, [](Settings &s) { return &s.input.game_mode; }},
        {"projector.type", {"none", "jvc", "sony"}, [](Settings &s) { return &s.projector.type; }},
        {"calibration.generator", {"off", "resolve"}, [](Settings &s) { return &s.calibration.generator; }},
        {"projector.follow", {"film", "always", "off"}, [](Settings &s) { return &s.projector.follow; }},
        {"input.pattern", setup_pattern_names(), [](Settings &s) { return &s.input.pattern; }},
        {"input.pattern_signal", {"sdr", "hdr10"}, [](Settings &s) { return &s.input.pattern_signal; }},
        {"input.capture_signal", {"auto", "sdr", "hdr10", "hlg"}, [](Settings &s) { return &s.input.capture_signal; }},
        {"input.home", {"auto", "idle", "kodi"}, [](Settings &s) { return &s.input.home; }},
        {"input.kodi_host", {"kestrel", "sway"}, [](Settings &s) { return &s.input.kodi_host; }},
        {"input.remote", {"auto", "on", "off"}, [](Settings &s) { return &s.input.remote; }},
        {"compare.mode", {"off", "original", "held", "motion", "upscaler"}, [](Settings &s) { return &s.compare.mode; }},
        {"compare.layout", {"whole", "split"}, [](Settings &s) { return &s.compare.layout; }},
    };
    return c;
}

} // namespace

const std::vector<std::string> &per_input_paths()
{
    static const std::vector<std::string> paths = {
        "tonemap.enabled", "tonemap.curve", "tonemap.percentile", "tonemap.min_peak_nits", "tonemap.max_peak_nits",
        "tonemap.smoothing_frames", "tonemap.scene_low", "tonemap.scene_high", "tonemap.scene_window_frames",
        "tonemap.lookahead_frames", "tonemap.lookahead_auto", "tonemap.scene_memory_s", "tonemap.contrast_recovery", "tonemap.knee_offset",
        "tonemap.brightness", "tonemap.knee", "tonemap.steepness", "tonemap.scene_target",
        "tonemap.bright_area_limit", "tonemap.target_speed", "tonemap.target_hold",
        "look.shadows", "look.contrast", "look.saturation", "look.highlight_desat", "look.gamut_compress",
        // Not the screen's shape, lens, position or masks: those are the room's.
        "aspect.auto_detect", "aspect.mode", "aspect.nls_strength", "aspect.nls_center", "aspect.nls_squeeze",
        "aspect.nls_crop", "aspect.detect_threshold", "aspect.detect_hold_frames", "aspect.dark_frame_nits",
        "aspect.keep_subtitles",
        "scaling.upscale", "scaling.upscaler", "scaling.downscaler", "scaling.antiringing", "scaling.deband",
        "scaling.ai_upscaler", "scaling.ai_shader_path",
        // Not the estimator and its model files: those go with the GPU.
        "interp.enabled", "interp.mode", "interp.target_hz", "interp.strength", "interp.confidence",
        "interp.scene_cut", "interp.still_px", "interp.flow_fail", "interp.cut_match", "interp.adapt_seconds",
        "interp.adapt_whole", "interp.even_motion", "interp.even_film", "interp.occlusion_mask",
        "input.capture_signal", "input.game_mode",
    };
    return paths;
}

// A user's name: at most 40 bytes (never half a UTF-8 character, which could
// not be written as JSON), no control characters.
static std::string clean_name(const std::string &v)
{
    size_t n = std::min<size_t>(v.size(), 40);
    while (n > 0 && n < v.size() && (static_cast<unsigned char>(v[n]) & 0xC0) == 0x80)
        n--;
    std::string out = v.substr(0, n);
    for (char &ch : out)
        if (static_cast<unsigned char>(ch) < 0x20)
            ch = ' ';
    return out;
}

static bool valid_port(const std::string &p)
{
    if (p == "kodi" || p == "testcapture") // testcapture: for tests only
        return true;
    if (p.rfind("decklink:", 0) == 0)
        return p.size() > 9 && p.size() < 12 && std::all_of(p.begin() + 9, p.end(), [](char c) { return c >= '0' && c <= '9'; });
    return p.rfind("v4l2:/dev/", 0) == 0 && p.size() > 10 && p.size() <= 128;
}

// Keep only well-formed virtual inputs, and of their settings only those an
// input may have, with the right type (ranges are applied when they are used).
static bool sanitize_virtual_inputs(InputSettings &in)
{
    static const json defaults = Settings{};
    std::map<std::string, VirtualInput> keep;
    for (auto &[id, v] : in.virtual_inputs) {
        const bool good_id = !id.empty() && id.size() <= 16 && std::all_of(id.begin(), id.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        });
        if (!good_id || !valid_port(v.port) || keep.size() >= 16)
            continue;
        VirtualInput n;
        n.name = clean_name(v.name);
        if (n.name.find_first_not_of(' ') == std::string::npos)
            n.name = id;
        n.port = v.port;
        for (auto &path : per_input_paths()) {
            const size_t dot = path.find('.');
            const std::string sec = path.substr(0, dot), key = path.substr(dot + 1);
            if (!v.settings.is_object() || !v.settings.contains(sec) || !v.settings[sec].is_object() ||
                !v.settings[sec].contains(key))
                continue;
            const json &val = v.settings[sec][key], &def = defaults[sec][key];
            if (def.is_number() ? val.is_number() : val.type() == def.type())
                n.settings[sec][key] = val;
        }
        keep[id] = std::move(n);
    }
    bool changed = json(keep) != json(in.virtual_inputs);
    in.virtual_inputs = std::move(keep);
    if (!in.selected.empty() && !in.virtual_inputs.count(in.selected)) {
        in.selected.clear();
        changed = true;
    }
    return changed;
}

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
    {
        // Port names: only for capture input ids, short, not empty.
        std::map<std::string, std::string> keep;
        for (auto &[k, v] : input.port_names) {
            if (keep.size() >= 32 || v.empty() || k.size() > 128 ||
                (k.rfind("decklink:", 0) != 0 && k.rfind("v4l2:", 0) != 0))
                continue;
            keep[k] = clean_name(v);
        }
        if (keep != input.port_names) {
            input.port_names = std::move(keep);
            changed.emplace_back("input.port_names");
        }
    }
    if (sanitize_virtual_inputs(input))
        changed.emplace_back("input.virtual_inputs");
    for (auto &p : geometry.points)
        for (float &f : p)
            f = std::isfinite(f) ? std::clamp(f, -0.25f, 0.25f) : 0.0f;
    {
        auto &g = geometry;
        // Grid density: 0 x 0 (off) or 3..17 on each axis.
        bool off = g.grid_cols <= 0 || g.grid_rows <= 0;
        int c = off ? 0 : std::clamp(g.grid_cols, 3, 17), r = off ? 0 : std::clamp(g.grid_rows, 3, 17);
        if (c != g.grid_cols || r != g.grid_rows || g.grid.size() != size_t(c) * r * 2) {
            if (g.grid.size() == size_t(g.grid_cols) * g.grid_rows * 2 && !off)
                g.grid = resample_grid(g.grid, g.grid_cols, g.grid_rows, c, r);
            else
                g.grid.assign(size_t(c) * r * 2, 0.0f);
            g.grid_cols = c;
            g.grid_rows = r;
            changed.emplace_back("geometry.grid");
        }
        for (float &f : g.grid)
            f = std::isfinite(f) ? std::clamp(f, -0.1f, 0.1f) : 0.0f;
    }
    {
        auto &g = geometry;
        // Zone convergence: 0 x 0 (off) or 3..9 on each axis.
        bool off = g.conv_cols <= 0 || g.conv_rows <= 0;
        int c = off ? 0 : std::clamp(g.conv_cols, 3, 9), r = off ? 0 : std::clamp(g.conv_rows, 3, 9);
        if (c != g.conv_cols || r != g.conv_rows || g.conv.size() != size_t(c) * r * 4) {
            if (g.conv.size() == size_t(g.conv_cols) * g.conv_rows * 4 && !off)
                g.conv = resample_grid_n(g.conv, 4, g.conv_cols, g.conv_rows, c, r);
            else
                g.conv.assign(size_t(c) * r * 4, 0.0f);
            g.conv_cols = c;
            g.conv_rows = r;
            changed.emplace_back("geometry.conv");
        }
        for (float &f : g.conv)
            f = std::isfinite(f) ? std::clamp(f, -4.0f, 4.0f) : 0.0f;
    }
    for (std::string *pm : {&projector.picture_mode_sdr, &projector.picture_mode_hdr}) {
        for (char &c : *pm)
            c = char(std::toupper(uint8_t(c)));
        if (!picture_mode_valid(projector.type, *pm)) {
            pm->clear();
            changed.emplace_back("projector.picture_mode");
        }
    }
    if (tonemap.scene_high < tonemap.scene_low)
        std::swap(tonemap.scene_high, tonemap.scene_low);
    if (tonemap.max_peak_nits < tonemap.min_peak_nits)
        tonemap.max_peak_nits = tonemap.min_peak_nits;
    return changed;
}

// ---- virtual inputs ---------------------------------------------------------------

static json::json_pointer pointer(const std::string &path)
{
    std::string p = "/" + path;
    std::replace(p.begin(), p.end(), '.', '/');
    return json::json_pointer(p);
}

static void erase_path(json &j, const std::string &path)
{
    const size_t dot = path.find('.');
    const std::string sec = path.substr(0, dot);
    if (!j.contains(sec))
        return;
    j[sec].erase(path.substr(dot + 1));
    if (j[sec].empty())
        j.erase(sec);
}

static bool port_fits(const std::string &port, const InputSettings &in)
{
    if (port == "kodi") // films are started from Kodi
        return in.source == "kodi" || in.source == "file";
    if (in.source == "decklink")
        return port == "decklink:" + std::to_string(in.decklink_device);
    if (in.source == "v4l2")
        return port == "v4l2:" + in.v4l2_device;
    return in.source == "testcapture" && port == "testcapture";
}

static void use_port(const std::string &port, InputSettings &in)
{
    if (port_fits(port, in))
        return; // also: a film keeps playing when its own input is chosen
    if (port.rfind("decklink:", 0) == 0) {
        in.source = "decklink";
        in.decklink_device = std::stoi(port.substr(9));
    } else if (port.rfind("v4l2:", 0) == 0) {
        in.source = "v4l2";
        in.v4l2_device = port.substr(5);
    } else {
        in.source = port; // kodi, testcapture
    }
}

Settings effective_settings(const Settings &doc)
{
    auto it = doc.input.virtual_inputs.find(doc.input.selected);
    if (it == doc.input.virtual_inputs.end() || it->second.settings.empty())
        return doc;
    return merge_settings(doc, it->second.settings);
}

void follow_source(Settings &doc)
{
    auto &in = doc.input;
    if (in.source == "idle" || in.source == "patterns" || in.source == "testpattern")
        return; // nothing playing, or a test picture: the input stays chosen
    auto sel = in.virtual_inputs.find(in.selected);
    if (sel != in.virtual_inputs.end() && port_fits(sel->second.port, in))
        return;
    in.selected.clear();
    int fits = 0;
    std::string id;
    for (auto &[k, v] : in.virtual_inputs)
        if (port_fits(v.port, in) && fits++ == 0)
            id = k;
    if (fits == 1)
        in.selected = id;
}

Settings edit_settings(const Settings &doc, const json &patch, bool shared)
{
    // First what is being watched, then the settings for it.
    json rest = patch, watch = json::object();
    if (rest.contains("input") && rest["input"].is_object()) {
        for (const char *k : {"virtual_inputs", "selected", "source", "decklink_device", "v4l2_device"})
            if (rest["input"].contains(k)) {
                watch[k] = rest["input"][k];
                rest["input"].erase(k);
            }
        if (rest["input"].empty())
            rest.erase("input");
    }
    Settings s = doc;
    if (!watch.empty()) {
        json j = doc;
        if (shared && watch.contains("virtual_inputs") && watch["virtual_inputs"].is_object())
            for (auto &[id, v] : watch["virtual_inputs"].items())
                j["input"]["virtual_inputs"].erase(id);
        j["input"].merge_patch(watch);
        s = j.get<Settings>();
        s.sanitize();
        auto &in = s.input;
        auto sel = in.virtual_inputs.find(in.selected);
        const bool chosen = sel != in.virtual_inputs.end();
        if (watch.contains("selected")) {
            if (watch["selected"].is_string() && !watch["selected"].get_ref<const std::string &>().empty() && !chosen)
                throw std::invalid_argument("no such input: " + watch["selected"].get<std::string>());
            if (chosen)
                use_port(sel->second.port, in);
        } else if (watch.contains("source") || watch.contains("decklink_device") || watch.contains("v4l2_device")) {
            follow_source(s);
        } else if (chosen) {
            // The input in use moved to another port: go with it.
            auto old = doc.input.virtual_inputs.find(in.selected);
            if (old != doc.input.virtual_inputs.end() && old->second.port != sel->second.port &&
                port_fits(old->second.port, in))
                use_port(sel->second.port, in);
        }
    }
    if (rest.empty())
        return s;
    if (shared || s.input.selected.empty())
        return merge_settings(s, rest);

    const Settings before = effective_settings(s);
    const json base = s, was = before, now = merge_settings(before, rest);
    json out = now;
    json &own = out["input"]["virtual_inputs"][s.input.selected]["settings"];
    for (auto &path : per_input_paths()) {
        const auto p = pointer(path);
        out[p] = base[p];
        if (now[p] == was[p])
            continue;
        if (now[p] == base[p])
            erase_path(own, path); // back to the shared value
        else
            own[p] = now[p];
    }
    Settings r = out.get<Settings>();
    r.sanitize();
    return r;
}

Settings share_input_changes(const Settings &doc, const Settings &saved)
{
    auto it = doc.input.virtual_inputs.find(doc.input.selected);
    if (it == doc.input.virtual_inputs.end())
        return doc;
    auto old = saved.input.virtual_inputs.find(doc.input.selected);
    const json before = old == saved.input.virtual_inputs.end() ? json::object() : old->second.settings;
    json out = doc;
    json &own = out["input"]["virtual_inputs"][doc.input.selected]["settings"];
    for (auto &path : per_input_paths()) {
        const auto p = pointer(path);
        if (!own.contains(p) || (before.contains(p) && before[p] == own[p]))
            continue;
        out[p] = own[p];
        erase_path(own, path);
    }
    Settings r = out.get<Settings>();
    r.sanitize();
    return r;
}

Settings keep_watching(Settings saved, const Settings &now)
{
    if (now.input.virtual_inputs.empty())
        return saved;
    saved.input.source = now.input.source;
    saved.input.path = now.input.path;
    saved.input.decklink_device = now.input.decklink_device;
    saved.input.v4l2_device = now.input.v4l2_device;
    saved.input.selected = saved.input.virtual_inputs.count(now.input.selected) ? now.input.selected : std::string();
    return saved;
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

Settings persistable(const Settings &s)
{
    Settings keep = s;
    // Alignment patterns are a live aid only: never start up with one.
    keep.geometry.pattern = "off";
    keep.geometry.pattern_focus = -1;
    // Calibration sessions are live: never start up showing patches.
    keep.calibration.generator = "off";
    // Track numbers belong to one film.
    keep.audio.track = -1;
    keep.subtitles.track = -1;
    // A comparison is a live look: never start up split.
    keep.compare = CompareSettings{};
    // An aspect lock is for one film, unless it is to stay.
    if (!keep.aspect.lock_keep || keep.aspect.lock == "auto" || keep.aspect.lock == "hold") {
        keep.aspect.lock = "auto";
        keep.aspect.lock_ratio = AspectSettings{}.lock_ratio;
    }
    return keep;
}

Settings compare_side_b(const Settings &applied, const Settings &held)
{
    Settings b = applied;
    const ToneMapSettings &h = held.tonemap;
    b.tonemap.enabled = h.enabled;
    b.tonemap.curve = h.curve;
    b.tonemap.knee = h.knee;
    b.tonemap.steepness = h.steepness;
    b.tonemap.knee_offset = h.knee_offset;
    b.tonemap.contrast_recovery = h.contrast_recovery;
    b.look = held.look;
    b.scaling = held.scaling;
    b.calibration.enabled = held.calibration.enabled;
    b.calibration.lut3d_path = held.calibration.lut3d_path;
    b.calibration.lut3d_path_hdr = held.calibration.lut3d_path_hdr;
    return b;
}

Settings compare_original(const Settings &applied)
{
    Settings b = applied;
    b.tonemap.enabled = false;
    b.tonemap.contrast_recovery = 0.0f;
    b.look = LookSettings{};
    b.scaling.upscaler = b.scaling.downscaler = "bicubic"; // it still has to fit the screen
    b.scaling.antiringing = 0.0f;
    b.scaling.deband = false;
    b.scaling.ai_upscaler = "off";
    b.calibration.enabled = false;
    return b;
}

Settings compare_upscaler(const Settings &applied)
{
    Settings b = applied;
    b.scaling.ai_upscaler = "off";
    b.scaling.upscaler = "ewa_lanczossharp";
    return b;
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
        f << json(persistable(s)).dump(2) << "\n";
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
    for (auto &c : choices()) {
        auto opts = c.options;
        // testcapture is for tests (kestreld -i testcapture), not offered in the UI.
        opts.erase(std::remove(opts.begin(), opts.end(), "testcapture"), opts.end());
        out[c.path] = {{"type", "choice"}, {"options", opts}};
    }
    for (const char *b : {"tonemap.enabled", "tonemap.lookahead_auto", "aspect.auto_detect", "aspect.keep_subtitles", "aspect.lock_keep", "aspect.projector_zoom",
                          "geometry.enabled", "scaling.upscale", "scaling.deband", "interp.enabled", "interp.adapt_whole", "interp.even_motion", "interp.even_film", "interp.occlusion_mask", "calibration.lut_on_patterns",
                          "calibration.enabled", "input.loop", "server.enabled", "audio.passthrough", "audio.light_ports", "compare.line"})
        out[b] = {{"type", "bool"}};
    for (const char *s : {"input.path", "input.v4l2_device", "input.kodi_display", "input.kodi_socket", "output.path", "output.display_name", "audio.screen", "interp.model_path", "interp.ncnn_model_path", "scaling.ai_shader_path", "calibration.lut3d_path",
                          "audio.device", "audio.languages", "subtitles.languages", "projector.host",
                          "projector.password", "calibration.lut3d_path_hdr", "calibration.generator_host",
                          "projector.picture_mode_sdr", "projector.picture_mode_hdr"})
        out[s] = {{"type", "string"}};
    out["input.port_names"] = {{"type", "names"}, {"note", "capture input id -> name, max 40 characters"}};
    out["input.virtual_inputs"] = {{"type", "virtual_inputs"}, {"paths", per_input_paths()},
                                   {"note", "id -> {name, port, settings that differ from the shared ones}, at most 16"}};
    out["input.selected"] = {{"type", "string"}, {"note", "id of the virtual input in use, empty for none"}};
    out["geometry.points"] = {{"type", "points8"}, {"min", -0.25}, {"max", 0.25}};
    out["geometry.grid_cols"] = {{"type", "int"}, {"min", 0}, {"max", 17}, {"note", "0 or 3..17"}};
    out["geometry.grid_rows"] = {{"type", "int"}, {"min", 0}, {"max", 17}, {"note", "0 or 3..17"}};
    out["geometry.grid"] = {{"type", "grid"}, {"min", -0.1}, {"max", 0.1}};
    out["geometry.conv_cols"] = {{"type", "int"}, {"min", 0}, {"max", 9}, {"note", "0 or 3..9"}};
    out["geometry.conv_rows"] = {{"type", "int"}, {"min", 0}, {"max", 9}, {"note", "0 or 3..9"}};
    out["geometry.conv"] = {{"type", "conv_grid"}, {"min", -4}, {"max", 4}};
    return out;
}

} // namespace kestrel
