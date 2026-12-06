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
    std::string last_error() const;
    int last_sent() const { return last_sent_; }

private:
    void loop();
    mutable std::mutex m_;
    std::condition_variable cv_;
    ProjectorSettings p_;
    int pending_ = 0;
    std::string err_;
    std::atomic<int> last_sent_{0};
    bool stop_ = false;
    std::thread t_;
};

} // namespace kestrel
