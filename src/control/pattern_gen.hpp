// SPDX-License-Identifier: GPL-3.0-or-later
// Network pattern generator for display calibration.
//
// Speaks the "Resolve" protocol that Calman, ColourSpace (LightSpace), HCFR
// and DisplayCAL all offer: Kestrel connects to the calibration computer
// (TCP 20002 by default); the software sends one message per patch, a 4-byte
// big-endian length followed by XML:
//   <calibration>
//     <color red="512" green="512" blue="512" bits="10"/>
//     <background red="168" green="168" blue="168" bits="10"/>
//     <geometry x="0.35" y="0.20" cx="0.33" cy="0.51"/>
//   </calibration>
// Values are code values at `bits` depth; geometry is the patch window as
// fractions of the frame (missing: full field).
#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace kestrel {

struct Patch {
    float fg[3] = {0, 0, 0};       // 0..1 of full scale
    float bg[3] = {0, 0, 0};
    float rect[4] = {0, 0, 1, 1};  // x, y, w, h (fractions of the frame)
    int bits = 8;
    int fg_code[3] = {0, 0, 0};    // as sent, for status
    bool valid = false;
};

// Parse one message's XML. Returns false if it holds no <color>.
bool parse_resolve_patch(const std::string &xml, Patch *out);

class PatternGenerator {
public:
    PatternGenerator();
    ~PatternGenerator();
    // host empty or enabled false: disconnect and stay idle.
    void configure(bool enabled, const std::string &host, int port);
    bool connected() const { return connected_; }
    // Latest patch and a counter that increases with every one received.
    Patch patch(uint64_t *seq = nullptr) const;
    uint64_t received() const { return seq_; }
    std::string last_error() const;

private:
    void loop();
    mutable std::mutex m_;
    std::condition_variable cv_;
    bool enabled_ = false, stop_ = false;
    std::string host_;
    int port_ = 20002;
    uint64_t cfg_gen_ = 0;
    Patch patch_;
    std::atomic<uint64_t> seq_{0};
    std::atomic<bool> connected_{false};
    std::string err_;
    std::atomic<int> fd_{-1};
    std::thread t_;
};

} // namespace kestrel
