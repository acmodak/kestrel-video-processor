// SPDX-License-Identifier: GPL-3.0-or-later
// ALSA PCM output (multichannel LPCM, e.g. 7.1 to an AV receiver over HDMI).
//
// Bitstream passthrough (TrueHD/Atmos, DTS-HD as IEC 61937) is a later step; for
// now lossless tracks are decoded to PCM, which keeps every channel but not the
// Atmos objects.
#include "core/log.hpp"
#include "io/audio.hpp"
#include "io/sound_ports.hpp"

#include <alsa/asoundlib.h>

#include <atomic>
#include <mutex>

namespace kestrel {

namespace {

void quiet_alsa(const char *, int, const char *, int, const char *, ...) {}

// An HDMI port can be muted in the driver, and is on a fresh system: then
// everything plays, and nothing is heard.
static void unmute_hdmi(const std::string &device)
{
    std::string card;
    unsigned number = 0;
    snd_ctl_t *ctl = nullptr;
    if (!parse_hdmi_device(device, &card, &number) || snd_ctl_open(&ctl, ("hw:" + card).c_str(), SND_CTL_NONBLOCK) < 0)
        return;
    snd_ctl_elem_value_t *v;
    snd_ctl_elem_value_alloca(&v);
    snd_ctl_elem_value_set_interface(v, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_value_set_name(v, "IEC958 Playback Switch");
    snd_ctl_elem_value_set_index(v, number);
    if (snd_ctl_elem_read(ctl, v) >= 0 && !snd_ctl_elem_value_get_boolean(v, 0)) {
        snd_ctl_elem_value_set_boolean(v, 0, 1);
        const int err = snd_ctl_elem_write(ctl, v);
        if (err < 0)
            KLOGW("audio", "'%s' is muted and cannot be unmuted: %s", device.c_str(), snd_strerror(err));
        else
            KLOGI("audio", "'%s' was muted: unmuted", device.c_str());
    }
    snd_ctl_close(ctl);
}

class AlsaSink final : public AudioSink {
public:
    explicit AlsaSink(std::string dev) : dev_(std::move(dev)) {}
    ~AlsaSink() override
    {
        if (pcm_) {
            snd_pcm_drop(pcm_);
            snd_pcm_close(pcm_);
        }
    }

    bool open(int rate, int channels, bool bitstream) override
    {
        // ALSA prints configuration noise to stderr on systems without a card; we log ourselves.
        snd_lib_error_set_handler(quiet_alsa);
        if (pcm_) { // opened again (a fallback format): start clean
            snd_pcm_drop(pcm_);
            snd_pcm_close(pcm_);
            pcm_ = nullptr;
        }
        unmute_hdmi(dev_);
        // Bitstreams need the IEC 958 "non-audio" flag on HDMI / S/PDIF devices.
        std::string dev = dev_;
        if (bitstream && (dev.rfind("hdmi", 0) == 0 || dev.rfind("iec958", 0) == 0))
            dev += (dev.find(':') == std::string::npos ? ":" : ",") + std::string("AES0=6");
        int err = snd_pcm_open(&pcm_, dev.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
        if (err < 0) {
            KLOGW("audio", "cannot open ALSA device '%s': %s", dev_.c_str(), snd_strerror(err));
            pcm_ = nullptr;
            return false;
        }
        err = snd_pcm_set_params(pcm_, bitstream ? SND_PCM_FORMAT_S16_LE : SND_PCM_FORMAT_S32_LE,
                                 SND_PCM_ACCESS_RW_INTERLEAVED, channels, rate, bitstream ? 0 : 1,
                                 100000 /* 100 ms */);
        if (err < 0) {
            KLOGW("audio", "ALSA %d Hz x %d: %s", rate, channels, snd_strerror(err));
            snd_pcm_close(pcm_);
            pcm_ = nullptr;
            return false;
        }
        rate_ = rate;
        channels_ = channels;
        frame_bytes_ = channels * (bitstream ? 2 : 4);
        KLOGI("audio", "ALSA '%s': %d Hz, %d channels%s", dev.c_str(), rate, channels,
              bitstream ? ", bitstream" : "");
        return true;
    }

    bool write(const void *samples, int frames, double pts) override
    {
        if (!pcm_)
            return false;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (!started_) {
                base_pts_ = pts;
                written_ = 0;
                started_ = true;
            } else if (std::abs(pts - (base_pts_ + double(written_) / rate_)) > 0.2) {
                // Discontinuity: re-anchor.
                base_pts_ = pts - double(written_) / rate_;
            }
        }
        const uint8_t *pcm = static_cast<const uint8_t *>(samples);
        while (frames > 0) {
            snd_pcm_sframes_t n = snd_pcm_writei(pcm_, pcm, frames);
            if (n < 0) {
                n = snd_pcm_recover(pcm_, int(n), 1);
                if (n < 0) {
                    KLOGW("audio", "write failed: %s", snd_strerror(int(n)));
                    return false;
                }
                continue;
            }
            pcm += size_t(n) * frame_bytes_;
            frames -= int(n);
            std::lock_guard<std::mutex> lk(m_);
            written_ += n;
        }
        return true;
    }

    double clock() const override
    {
        std::lock_guard<std::mutex> lk(m_);
        if (!pcm_ || !started_)
            return -1;
        snd_pcm_sframes_t delay = 0;
        if (snd_pcm_delay(pcm_, &delay) < 0)
            delay = 0;
        return base_pts_ + double(written_ - delay) / rate_;
    }

    void pause(bool on) override
    {
        std::lock_guard<std::mutex> lk(m_);
        if (!pcm_)
            return;
        // Hardware pause keeps the buffered audio (and so the clock) in place.
        if (snd_pcm_pause(pcm_, on ? 1 : 0) < 0 && on) {
            snd_pcm_drop(pcm_);
            snd_pcm_prepare(pcm_);
            started_ = false;
        }
    }

    void drop() override
    {
        std::lock_guard<std::mutex> lk(m_);
        if (pcm_) {
            snd_pcm_drop(pcm_);
            snd_pcm_prepare(pcm_);
        }
        started_ = false;
    }

private:
    std::string dev_;
    snd_pcm_t *pcm_ = nullptr;
    int rate_ = 48000, channels_ = 2, frame_bytes_ = 8;
    mutable std::mutex m_;
    bool started_ = false;
    double base_pts_ = 0;
    int64_t written_ = 0;
};

} // namespace

std::unique_ptr<AudioSink> make_alsa_sink(const std::string &device)
{
    return std::make_unique<AlsaSink>(device.empty() ? "default" : device);
}

std::vector<SoundPort> list_sound_ports()
{
    std::vector<SoundPort> out;
    int card = -1;
    while (snd_card_next(&card) >= 0 && card >= 0) {
        snd_ctl_t *ctl = nullptr;
        if (snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), SND_CTL_READONLY | SND_CTL_NONBLOCK) < 0)
            continue;
        snd_ctl_card_info_t *ci;
        snd_ctl_card_info_alloca(&ci);
        const std::string id = snd_ctl_card_info(ctl, ci) >= 0 ? snd_ctl_card_info_get_id(ci) : "";
        int dev = -1;
        while (snd_ctl_pcm_next_device(ctl, &dev) >= 0 && dev >= 0) {
            snd_pcm_info_t *pi;
            snd_pcm_info_alloca(&pi);
            snd_pcm_info_set_device(pi, unsigned(dev));
            snd_pcm_info_set_subdevice(pi, 0);
            snd_pcm_info_set_stream(pi, SND_PCM_STREAM_PLAYBACK);
            if (snd_ctl_pcm_info(ctl, pi) < 0)
                continue;
            // The name is the screen's own when one is active, else the id again.
            const std::string pcm = snd_pcm_info_get_id(pi), name = snd_pcm_info_get_name(pi);
            if (const std::string d = hdmi_device(id, pcm); !d.empty())
                out.push_back({d, name == pcm ? "" : name});
        }
        snd_ctl_close(ctl);
    }
    return out;
}

} // namespace kestrel
