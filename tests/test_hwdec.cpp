// SPDX-License-Identifier: GPL-3.0-or-later
// File playback through the hardware decoder. A separate binary from
// kestrel_tests: it needs FFmpeg and, to mean anything, an NVDEC GPU. Without
// one the CUDA cases are skipped (reported, not failed).
#include "core/log.hpp"
#include "core/settings.hpp"
#include "io/dolby_vision.hpp"
#include "io/source.hpp"
#include "test.hpp"

extern "C" {
#include <libavutil/dovi_meta.h>
#include <libavutil/mem.h>
}

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <unistd.h>

using namespace kestrel;

namespace {

const std::string kData = KESTREL_TEST_DATA_DIR;

bool log_has(uint64_t after, const std::string &needle)
{
    for (const LogEntry &e : recent_log(after))
        if (e.message.find(needle) != std::string::npos)
            return true;
    return false;
}

struct Played {
    int frames = 0;
    bool eof = false;
    bool pts_ascending = true;
    bool hardware = false; // the source said it decodes on the GPU
    bool audio = false;    // the sound track was opened
};

// Read the whole file as the engine would, giving up after `budget` so that a
// decoder that never hands over a frame fails instead of hanging the run.
// With `paused_audio`, the sound is decoded (to ALSA's "null" device) and held
// paused, as the engine holds it until its first picture is on screen.
Played play(const std::string &path, const std::string &hwdec, std::chrono::seconds budget,
            bool paused_audio = false)
{
    Played r;
    const uint64_t before = last_log_seq();
    AudioSettings au;
    au.device = "null";
    au.passthrough = false;
    auto src = make_ffmpeg_source(path, /*loop=*/false, paused_audio ? &au : nullptr, hwdec);
    if (!src->open())
        return r;
    if (paused_audio) {
        r.audio = src->info().has_audio;
        src->set_paused(true);
    }
    r.hardware = log_has(before, "hardware decoding: cuda");
    double last = -1e9;
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
        bool eof = false;
        auto f = src->read(100, &eof);
        if (f) {
            r.pts_ascending = r.pts_ascending && f->pts > last;
            last = f->pts;
            r.frames++;
        } else if (eof) {
            r.eof = true;
            break;
        }
    }
    return r;
}

bool cuda_present()
{
    const uint64_t before = last_log_seq();
    auto src = make_ffmpeg_source(kData + "/sdr_h264_1080p.mkv", false, nullptr, "cuda");
    return src->open() && log_has(before, "hardware decoding: cuda");
}

} // namespace

// 1080p 8-bit H.264 (NVDEC: NV12 on surfaces 1088 lines tall) with a TrueHD
// track, like a Blu-ray remux.
// Made-up Dolby Vision data, as FFmpeg hands it over.
TEST(dolby_vision_second_layer_only_when_it_carries_a_picture)
{
    AVDOVIMetadata *m = av_dovi_metadata_alloc(nullptr);
    AVDOVIRpuDataHeader *h = av_dovi_get_header(m);
    AVDOVIDataMapping *map = av_dovi_get_mapping(m);
    h->bl_bit_depth = 10;
    h->coef_log2_denom = 23;
    for (auto &c : map->curves)
        c.num_pivots = 2;

    // Profile 5 and 8: one layer.
    h->disable_residual_flag = 1;
    map->nlq_method_idc = AV_DOVI_NLQ_NONE;
    CHECK(!dovi_needs_second_layer(m));

    // Profile 7, minimal layer: there, but adds nothing.
    h->disable_residual_flag = 0;
    map->nlq_method_idc = AV_DOVI_NLQ_LINEAR_DZ;
    for (auto &n : map->nlq) {
        n = {};
        n.vdr_in_max = 1ull << h->coef_log2_denom;
    }
    CHECK(!dovi_needs_second_layer(m));

    // Profile 7, full layer.
    map->nlq[0].nlq_offset = 512;
    map->nlq[0].linear_deadzone_slope = 2048;
    CHECK(dovi_needs_second_layer(m));
    av_free(m);
}

TEST(hwdec_cuda_plays_8bit_h264)
{
    const std::string clip = kData + "/sdr_h264_1080p.mkv"; // 48 frames 1920x1080 yuv420p, TrueHD 5.1
    if (!cuda_present()) {
        std::fprintf(stderr, "  skip: no CUDA decoder on this machine\n");
        return;
    }
    Played sw = play(clip, "no", std::chrono::seconds(20));
    Played hw = play(clip, "cuda", std::chrono::seconds(20));
    CHECK(sw.frames == 48);
    CHECK(sw.eof);
    CHECK(hw.hardware);
    CHECK(hw.frames == sw.frames);
    CHECK(hw.eof);
    CHECK(hw.pts_ascending);
}

// The engine keeps the sound paused until its first picture, and needs several
// frames (the tone lookahead) to make that picture. TrueHD comes in ~1200
// packets a second: a paused audio track used to fill its packet queue within
// a second, the demuxer blocked on it, and no further video ever arrived
// (Blu-ray remuxes: black screen, nothing ingested; 4K DTS-HD files played).
TEST(hwdec_cuda_8bit_h264_video_flows_while_audio_paused)
{
#ifndef KESTREL_WITH_ALSA
    std::fprintf(stderr, "  skip: built without ALSA\n");
    return;
#endif
    if (!cuda_present()) {
        std::fprintf(stderr, "  skip: no CUDA decoder on this machine\n");
        return;
    }
    const std::string clip = kData + "/sdr_h264_1080p.mkv";
    Played hw = play(clip, "cuda", std::chrono::seconds(20), /*paused_audio=*/true);
    if (!hw.audio) {
        std::fprintf(stderr, "  skip: ALSA \"null\" device not available\n");
        return;
    }
    CHECK(hw.hardware);
    CHECK(hw.frames == 48);
    CHECK(hw.eof);
    CHECK(hw.pts_ascending);
    // And the same without the hardware decoder.
    Played sw = play(clip, "no", std::chrono::seconds(20), /*paused_audio=*/true);
    CHECK(sw.frames == 48);
    CHECK(sw.eof);
}

// The 10-bit path (P010) must keep working too.
TEST(hwdec_cuda_plays_10bit_hevc)
{
    if (!cuda_present()) {
        std::fprintf(stderr, "  skip: no CUDA decoder on this machine\n");
        return;
    }
    const std::string clip = kData + "/hdr10_cut.mkv";
    Played sw = play(clip, "no", std::chrono::seconds(20));
    Played hw = play(clip, "cuda", std::chrono::seconds(20));
    CHECK(sw.frames > 0);
    CHECK(hw.hardware);
    CHECK(hw.frames == sw.frames);
    CHECK(hw.eof);
}

#ifdef KESTREL_WITH_BLURAY
namespace {

// Times of every picture from `from` seconds on.
std::vector<double> disc_times(const std::string &path, double from = -1, TrackList *tracks = nullptr,
                               double *duration = nullptr)
{
    std::vector<double> t;
    auto src = make_ffmpeg_source(path, false, nullptr, "no");
    if (!src->open())
        return t;
    if (tracks)
        *tracks = src->tracks();
    if (duration)
        *duration = src->duration();
    if (from >= 0)
        src->seek(from);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        bool eof = false;
        if (auto f = src->read(100, &eof))
            t.push_back(f->pts);
        else if (eof)
            break;
    }
    return t;
}

// Frames `first`..119 of the test disc's film, none missing, doubled or late.
bool whole_film(const std::vector<double> &t, int first)
{
    if (int(t.size()) != 120 - first)
        return false;
    for (size_t i = 0; i < t.size(); i++)
        if (std::abs(t[i] - double(first + int(i)) / 24) > 0.002)
            return false;
    return true;
}

} // namespace

// tools/make_test_disc.py says what is on it.
TEST(bluray_film_runs_on_across_its_clips)
{
    const std::string disc = kData + "/disc";
    double length = 0;
    TrackList tr;
    CHECK(whole_film(disc_times(disc, -1, &tr, &length), 0));
    CHECK_NEAR(length, 5.0, 0.001);
    CHECK(tr.audio.size() == 2);
    CHECK(tr.audio.size() == 2 && tr.audio[0].lang == "eng" && tr.audio[1].lang != "eng" && !tr.audio[1].lang.empty());
    CHECK(whole_film(disc_times(disc + "/BDMV/index.bdmv"), 0));
    CHECK(whole_film(disc_times(disc + "/BDMV/PLAYLIST/00800.mpls"), 0));
    CHECK(disc_times(disc + "/BDMV/PLAYLIST/00801.mpls").size() == 96);
    CHECK(disc_times(disc + "/BDMV/PLAYLIST/00999.mpls").empty());
}

// Sound through ALSA's "null" device: opened, and the pictures still all come.
TEST(bluray_sound)
{
    const Played r = play(kData + "/disc", "no", std::chrono::seconds(20), /*paused_audio=*/true);
    CHECK(r.audio);
    CHECK(r.frames > 0 && r.pts_ascending);
}

TEST(bluray_refuses_an_encrypted_disc)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("kestrel-enc-" + std::to_string(::getpid()));
    fs::copy(kData + "/disc", dir, fs::copy_options::recursive);
    for (const char *clip : {"00001", "00002"}) {
        // All but the first 16 bytes of each 6144-byte unit scrambled.
        std::fstream f(dir / "BDMV/STREAM" / (std::string(clip) + ".m2ts"), std::ios::in | std::ios::out | std::ios::binary);
        std::string d((std::istreambuf_iterator<char>(f)), {});
        for (size_t i = 0; i < d.size(); i++)
            if (i % 6144 >= 16)
                d[i] = char(d[i] ^ (0x5a + i * 7));
        f.seekp(0);
        f.write(d.data(), std::streamsize(d.size()));
    }
    const uint64_t before = last_log_seq();
    CHECK(disc_times(dir.string()).empty());
    CHECK(log_has(before, "encrypted"));
    fs::remove_all(dir);
}

// tests/data/video.iso: a UDF image with film/clip.mkv (48 frames at 24 fps,
// grey), a smaller other.mkv and a text file.
TEST(image_with_a_video_file_in_it)
{
    const std::string iso = kData + "/video.iso";
    const uint64_t before = last_log_seq();
    double length = 0;
    CHECK(disc_times(iso, -1, nullptr, &length).size() == 48);
    CHECK_NEAR(length, 2.0, 0.05);
    CHECK(log_has(before, "film/clip.mkv"));
    const auto t = disc_times(iso, 1.0);
    CHECK(t.size() == 24 && std::abs(t.front() - 1.0) < 0.002);
}

TEST(bluray_seeks_within_and_across_clips)
{
    const std::string disc = kData + "/disc";
    for (int frame : {0, 12, 47, 48, 60, 107}) // the player stays half a second off the end
        CHECK(whole_film(disc_times(disc, frame / 24.0), frame));
}
#endif
