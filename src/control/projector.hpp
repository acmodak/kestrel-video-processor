// SPDX-License-Identifier: GPL-3.0-or-later
// Projector control over the network: recall lens memories when the film's
// shape changes (constant-height scope screens with a motorised lens).
//
//   JVC D-ILA:  TCP 20554. Projector sends "PJ_OK"; we send "PJREQ" (or
//               "PJREQ_" + network password, 2021+ models); it answers
//               "PJACK"; then Installation Mode Load: 21 89 01 'I' 'N' 'M' 'L'
//               '0'..'9' 0A (memories 1-10), acknowledged 06 89 01 'I' 'N' 0A.
//   Sony (PJ Talk / SDCP v2): TCP 53484. 02 0A, community (4 bytes, "SONY"
//               by default), 00 (set), item 00 66 (Picture Position), 02, value
//               (0 = 1.85:1, 1 = 2.35:1, 2.. = Custom 1..). Reply byte 6 is 01 for OK.
//
// Picture modes, switched when the content changes between SDR and HDR:
//   JVC: Picture Mode 21 89 01 'P' 'M' 'P' 'M' d1 d2 0A, two ASCII hex
//        characters ("00" Film, "01" Cinema, "03" Natural, "04" HDR10, "0B"
//        Frame Adapt HDR, "0C".."11" User 1..6, "14" HLG), acknowledged
//        06 89 01 'P' 'M' 0A.
//   Sony: item 00 02 (Calib. Preset), 2-byte value; the numbering depends on
//        the model (e.g. 0 Cinema Film 1, 1 Cinema Film 2, ...): see its
//        protocol manual.
#pragma once

#include "core/settings.hpp"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kestrel {

// The raw exchanges, for tests and the API. Return "" on success, else an error.
std::string jvc_load_memory(const std::string &host, int port, const std::string &password, int memory,
                            int timeout_ms = 5000);
std::string sony_picture_position(const std::string &host, int port, const std::string &community, int memory,
                                  int timeout_ms = 5000);
// code: JVC two hex characters ("0C"); Sony a decimal preset number ("2").
std::string jvc_picture_mode(const std::string &host, int port, const std::string &password, const std::string &code,
                             int timeout_ms = 5000);
std::string sony_calib_preset(const std::string &host, int port, const std::string &community, int value,
                              int timeout_ms = 5000);
// A picture-mode code is valid for this projector type ("" is always valid: leave it).
bool picture_mode_valid(const std::string &type, const std::string &code);

// Which memory the film's shape asks for (0: leave the lens alone).
int lens_memory_for(const ProjectorSettings &p, float aspect);

// Decides when to move the lens. Pure logic, driven by the present lane.
class LensFollower {
public:
    // Call when a new film or input starts.
    void reset();
    // Called every frame with the picture's shape. Returns a memory to recall
    // now, or 0.
    int update(const ProjectorSettings &p, float aspect, double now_s);
    int current() const { return current_; }

private:
    int current_ = 0;        // memory recalled last (0: none since reset)
    int candidate_ = 0;
    double since_ = 0;
    float widest_ = 0;       // "film" mode: widest shape acted on
};

// Sends commands on its own thread so the picture never waits on the network.
class ProjectorClient {
public:
    ProjectorClient();
    ~ProjectorClient();
    void configure(const ProjectorSettings &p);
    void recall(int memory);          // queued; a newer request replaces an older one
    void picture_mode(const std::string &code); // queued the same way
    std::string last_mode() const;
    std::string last_error() const;
    int last_sent() const { return last_sent_; }

private:
    void loop();
    mutable std::mutex m_;
    std::condition_variable cv_;
    ProjectorSettings p_;
    int pending_ = 0;
    std::string pending_mode_, last_mode_;
    std::string err_;
    std::atomic<int> last_sent_{0};
    bool stop_ = false;
    std::thread t_;
};

} // namespace kestrel
