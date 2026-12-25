// SPDX-License-Identifier: GPL-3.0-or-later
// Lens-memory control against fake JVC and Sony projectors, and when to move.
#include "control/projector.hpp"
#include "test.hpp"

#include <arpa/inet.h>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

using namespace kestrel;

// A one-connection TCP server on 127.0.0.1 running `fn(fd)`.
struct FakeServer {
    int lfd = -1, port = 0;
    std::thread t;
    std::vector<uint8_t> got;
    template <typename F> explicit FakeServer(F fn)
    {
        lfd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(lfd, (sockaddr *)&a, sizeof a);
        socklen_t len = sizeof a;
        getsockname(lfd, (sockaddr *)&a, &len);
        port = ntohs(a.sin_port);
        listen(lfd, 1);
        t = std::thread([this, fn] {
            int fd = accept(lfd, nullptr, nullptr);
            if (fd >= 0) {
                fn(fd, got);
                close(fd);
            }
        });
    }
    ~FakeServer()
    {
        t.join();
        close(lfd);
    }
};

static std::vector<uint8_t> rd(int fd, size_t n)
{
    std::vector<uint8_t> v;
    while (v.size() < n) {
        uint8_t b[64];
        ssize_t r = recv(fd, b, std::min(sizeof b, n - v.size()), 0);
        if (r <= 0) break;
        v.insert(v.end(), b, b + r);
    }
    return v;
}

TEST(jvc_handshake_and_installation_memory_bytes)
{
    FakeServer s([](int fd, std::vector<uint8_t> &) {
        send(fd, "PJ_OK", 5, 0);
        auto req = rd(fd, 5);
        bool plain = memcmp(req.data(), "PJREQ", 5) == 0;
        send(fd, plain ? "PJACK" : "PJNAK", 5, 0);
        rd(fd, 9);
        const uint8_t ack[] = {0x06, 0x89, 0x01, 'I', 'N', 0x0A};
        send(fd, ack, sizeof ack, 0);
    });
    CHECK(jvc_load_memory("127.0.0.1", s.port, "", 3, 2000).empty());
}

TEST(jvc_sends_exactly_the_documented_bytes)
{
    std::vector<uint8_t> got;
    {
        FakeServer s([&got](int fd, std::vector<uint8_t> &) {
            send(fd, "PJ_OK", 5, 0);
            auto req = rd(fd, 5 + 1 + 16); // with a password: PJREQ_ + 16 bytes
            got.insert(got.end(), req.begin(), req.end());
            send(fd, "PJACK", 5, 0);
            auto cmd = rd(fd, 9);
            got.insert(got.end(), cmd.begin(), cmd.end());
            const uint8_t ack[] = {0x06, 0x89, 0x01, 'I', 'N', 0x0A};
            send(fd, ack, sizeof ack, 0);
        });
        CHECK(jvc_load_memory("127.0.0.1", s.port, "secret12", 10, 2000).empty());
    }
    CHECK(got.size() == 22 + 9);
    CHECK(memcmp(got.data(), "PJREQ_secret12", 14) == 0);
    CHECK(got[14] == 0 && got[21] == 0); // padded with NUL to 16 characters
    const uint8_t cmd[] = {0x21, 0x89, 0x01, 'I', 'N', 'M', 'L', '9', 0x0A}; // memory 10
    CHECK(memcmp(got.data() + 22, cmd, 9) == 0);
}

TEST(jvc_reports_a_wrong_password_and_a_busy_projector)
{
    {
        FakeServer s([](int fd, std::vector<uint8_t> &) {
            send(fd, "PJ_OK", 5, 0);
            rd(fd, 5);
            send(fd, "PJNAK", 5, 0);
        });
        CHECK(jvc_load_memory("127.0.0.1", s.port, "", 1, 2000).find("password") != std::string::npos);
    }
    {
        FakeServer s([](int fd, std::vector<uint8_t> &) { send(fd, "PJ_NG", 5, 0); });
        CHECK(jvc_load_memory("127.0.0.1", s.port, "", 1, 2000).find("busy") != std::string::npos);
    }
}

TEST(sony_picture_position_packet)
{
    std::vector<uint8_t> got;
    {
        FakeServer s([&got](int fd, std::vector<uint8_t> &) {
            got = rd(fd, 12);
            const uint8_t ok[] = {0x02, 0x0A, 'S', 'O', 'N', 'Y', 0x01, 0x00, 0x66, 0x00};
            send(fd, ok, sizeof ok, 0);
        });
        CHECK(sony_picture_position("127.0.0.1", s.port, "", 2, 2000).empty());
    }
    const uint8_t want[] = {0x02, 0x0A, 'S', 'O', 'N', 'Y', 0x00, 0x00, 0x66, 0x02, 0x00, 0x01}; // 2.35:1
    CHECK(got.size() == 12 && memcmp(got.data(), want, 12) == 0);
    {
        FakeServer s([](int fd, std::vector<uint8_t> &) {
            rd(fd, 12);
            const uint8_t ng[] = {0x02, 0x0A, 'S', 'O', 'N', 'Y', 0x00, 0x00, 0x66, 0x02, 0x01, 0x04};
            send(fd, ng, sizeof ng, 0);
        });
        CHECK(sony_picture_position("127.0.0.1", s.port, "SONY", 7, 2000).find("no such") != std::string::npos);
    }
}

TEST(unreachable_projector_fails_quickly)
{
    // Port 1 on localhost: refused straight away.
    CHECK(!jvc_load_memory("127.0.0.1", 1, "", 1, 500).empty());
}

TEST(lens_follows_the_film_only_wider)
{
    ProjectorSettings p;
    p.type = "jvc";
    p.memory_narrow = 1;
    p.memory_wide = 2;
    p.hold_seconds = 5;
    LensFollower f;
    // 16:9 logo for 3 s: too short to act on... then held: memory 1.
    CHECK(f.update(p, 1.78f, 0) == 0);
    CHECK(f.update(p, 1.78f, 3) == 0);
    CHECK(f.update(p, 1.78f, 5.5) == 1);
    // The scope film starts: after the hold, memory 2.
    CHECK(f.update(p, 2.39f, 10) == 0);
    CHECK(f.update(p, 2.39f, 16) == 2);
    // An IMAX section (1.90) for a minute: the lens stays put.
    CHECK(f.update(p, 1.85f, 100) == 0);
    CHECK(f.update(p, 1.85f, 160) == 0);
    CHECK(f.current() == 2);
    // "always" follows it back.
    p.follow = "always";
    CHECK(f.update(p, 1.85f, 161) == 0);
    CHECK(f.update(p, 1.85f, 167) == 1);
    // A new film starts from scratch.
    f.reset();
    p.follow = "film";
    CHECK(f.update(p, 2.39f, 0) == 0);
    CHECK(f.update(p, 2.39f, 6) == 2);
    // Off, or no projector: never.
    p.follow = "off";
    f.reset();
    CHECK(f.update(p, 1.78f, 0) == 0 && f.update(p, 1.78f, 60) == 0);
}

TEST(lens_memory_bands)
{
    ProjectorSettings p;
    p.memory_narrow = 1;
    p.memory_wide = 3;
    CHECK(lens_memory_for(p, 1.78f) == 1);
    CHECK(lens_memory_for(p, 2.0f) == 3);  // no medium memory: use the wide one
    p.memory_medium = 2;
    CHECK(lens_memory_for(p, 2.0f) == 2);
    CHECK(lens_memory_for(p, 2.39f) == 3);
    CHECK(lens_memory_for(p, 0) == 0);
}

TEST(jvc_picture_mode_bytes)
{
    std::vector<uint8_t> got;
    {
        FakeServer s([&got](int fd, std::vector<uint8_t> &) {
            send(fd, "PJ_OK", 5, 0);
            rd(fd, 5);
            send(fd, "PJACK", 5, 0);
            got = rd(fd, 10);
            const uint8_t ack[] = {0x06, 0x89, 0x01, 'P', 'M', 0x0A};
            send(fd, ack, sizeof ack, 0);
        });
        CHECK(jvc_picture_mode("127.0.0.1", s.port, "", "0C", 2000).empty());
    }
    const uint8_t want[] = {0x21, 0x89, 0x01, 'P', 'M', 'P', 'M', '0', 'C', 0x0A}; // User 1
    CHECK(got.size() == 10 && memcmp(got.data(), want, 10) == 0);
    CHECK(!jvc_picture_mode("127.0.0.1", 1, "", "user1", 200).empty());
}

TEST(sony_calib_preset_packet)
{
    std::vector<uint8_t> got;
    {
        FakeServer s([&got](int fd, std::vector<uint8_t> &) {
            got = rd(fd, 12);
            const uint8_t ok[] = {0x02, 0x0A, 'S', 'O', 'N', 'Y', 0x01, 0x00, 0x02, 0x00};
            send(fd, ok, sizeof ok, 0);
        });
        CHECK(sony_calib_preset("127.0.0.1", s.port, "", 1, 2000).empty());
    }
    const uint8_t want[] = {0x02, 0x0A, 'S', 'O', 'N', 'Y', 0x00, 0x00, 0x02, 0x02, 0x00, 0x01};
    CHECK(got.size() == 12 && memcmp(got.data(), want, 12) == 0);
}

TEST(picture_mode_codes_checked_per_projector)
{
    CHECK(picture_mode_valid("jvc", "0C") && picture_mode_valid("jvc", "") && !picture_mode_valid("jvc", "0c"));
    CHECK(!picture_mode_valid("jvc", "C") && !picture_mode_valid("jvc", "0G"));
    CHECK(picture_mode_valid("sony", "3") && !picture_mode_valid("sony", "0C") && !picture_mode_valid("sony", "70000"));
    CHECK(!picture_mode_valid("none", "1"));
    Settings s = merge_settings(Settings{}, {{"projector", {{"type", "jvc"}, {"picture_mode_hdr", "0b"},
                                                           {"picture_mode_sdr", "xyz"}}}});
    CHECK(s.projector.picture_mode_hdr == "0B"); // made upper case
    CHECK(s.projector.picture_mode_sdr.empty()); // invalid: leave the projector alone
}

TEST(lens_follows_a_locked_shape_and_back)
{
    ProjectorSettings p;
    p.type = "jvc";
    p.memory_narrow = 1;
    p.memory_wide = 2;
    p.hold_seconds = 0;
    LensFollower f;
    f.update(p, 2.39f, 0);
    CHECK(f.update(p, 2.39f, 1) == 2);
    p.follow = "always"; // what the engine passes while a ratio is locked
    f.update(p, 1.85f, 2);
    CHECK(f.update(p, 1.85f, 3) == 1);
    p.follow = "film"; // unlocked: the film is wider than where the lens is
    f.update(p, 2.39f, 4);
    CHECK(f.update(p, 2.39f, 5) == 2);
}
