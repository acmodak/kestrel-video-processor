// SPDX-License-Identifier: GPL-3.0-or-later
#include "control/projector.hpp"

#include "core/log.hpp"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace kestrel {

namespace {

struct Sock {
    int fd = -1;
    ~Sock() { if (fd >= 0) close(fd); }
};

std::string connect_to(Sock &s, const std::string &host, int port, int timeout_ms)
{
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
        return "cannot resolve " + host;
    std::string err = "cannot connect to " + host + ":" + std::to_string(port);
    for (addrinfo *a = res; a; a = a->ai_next) {
        int fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
        if (fd < 0)
            continue;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        int r = connect(fd, a->ai_addr, a->ai_addrlen);
        if (r < 0 && errno == EINPROGRESS) {
            pollfd p{fd, POLLOUT, 0};
            int soerr = 0;
            socklen_t len = sizeof soerr;
            if (poll(&p, 1, timeout_ms) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len) == 0 && soerr == 0)
                r = 0;
        }
        if (r == 0) {
            s.fd = fd;
            freeaddrinfo(res);
            return "";
        }
        close(fd);
    }
    freeaddrinfo(res);
    return err;
}

bool send_all(Sock &s, const void *data, size_t n, int timeout_ms)
{
    const char *p = static_cast<const char *>(data);
    while (n > 0) {
        pollfd pf{s.fd, POLLOUT, 0};
        if (poll(&pf, 1, timeout_ms) != 1)
            return false;
        ssize_t w = send(s.fd, p, n, MSG_NOSIGNAL);
        if (w <= 0)
            return false;
        p += w;
        n -= size_t(w);
    }
    return true;
}

// Read exactly n bytes (or fail on timeout / close).
bool recv_n(Sock &s, std::vector<uint8_t> &out, size_t n, int timeout_ms)
{
    out.clear();
    while (out.size() < n) {
        pollfd pf{s.fd, POLLIN, 0};
        if (poll(&pf, 1, timeout_ms) != 1)
            return false;
        uint8_t buf[64];
        ssize_t r = recv(s.fd, buf, std::min(sizeof buf, n - out.size()), 0);
        if (r <= 0)
            return false;
        out.insert(out.end(), buf, buf + r);
    }
    return true;
}

bool starts(const std::vector<uint8_t> &v, const char *s)
{
    return v.size() >= strlen(s) && memcmp(v.data(), s, strlen(s)) == 0;
}

} // namespace

// Connect and do the JVC handshake (greeting, PJREQ, PJACK).
static std::string jvc_session(Sock &s, const std::string &host, int port, const std::string &password,
                               int timeout_ms)
{
    std::string e = connect_to(s, host, port > 0 ? port : 20554, timeout_ms);
    if (!e.empty())
        return e;
    std::vector<uint8_t> in;
    if (!recv_n(s, in, 5, timeout_ms))
        return "no greeting from the projector";
    if (starts(in, "PJ_NG"))
        return "the projector is busy with another controller";
    if (!starts(in, "PJ_OK"))
        return "unexpected greeting (not a JVC projector?)";
    std::string req = "PJREQ";
    if (!password.empty()) {
        req += "_" + password.substr(0, 16);
        req.resize(6 + std::max<size_t>(16, std::min<size_t>(password.size(), 16)), '\0');
    }
    if (!send_all(s, req.data(), req.size(), timeout_ms) || !recv_n(s, in, 5, timeout_ms))
        return "no answer to PJREQ";
    if (starts(in, "PJNAK"))
        return "the projector refused the network password";
    if (!starts(in, "PJACK"))
        return "unexpected answer to PJREQ";
    return "";
}

// One operation command (21 89 01 c1 c2 ... 0A) and its ACK (06 89 01 c1 c2 0A).
static std::string jvc_operate(const std::string &host, int port, const std::string &password,
                               const std::vector<uint8_t> &body, int timeout_ms)
{
    Sock s;
    std::string e = jvc_session(s, host, port, password, timeout_ms);
    if (!e.empty())
        return e;
    std::vector<uint8_t> cmd = {0x21, 0x89, 0x01};
    cmd.insert(cmd.end(), body.begin(), body.end());
    cmd.push_back(0x0A);
    if (!send_all(s, cmd.data(), cmd.size(), timeout_ms))
        return "cannot send the command";
    // The ACK comes when the command is accepted; nothing comes otherwise
    // (for example when the projector is in standby).
    std::vector<uint8_t> in;
    if (!recv_n(s, in, 6, timeout_ms))
        return "no acknowledgement (is the projector on?)";
    const uint8_t ack[] = {0x06, 0x89, 0x01, body[0], body[1], 0x0A};
    if (memcmp(in.data(), ack, sizeof ack) != 0)
        return "unexpected acknowledgement";
    return "";
}

std::string jvc_load_memory(const std::string &host, int port, const std::string &password, int memory,
                            int timeout_ms)
{
    if (memory < 1 || memory > 10)
        return "JVC memories are 1 to 10";
    return jvc_operate(host, port, password, {'I', 'N', 'M', 'L', uint8_t('0' + memory - 1)}, timeout_ms);
}

std::string jvc_picture_mode(const std::string &host, int port, const std::string &password, const std::string &code,
                             int timeout_ms)
{
    if (!picture_mode_valid("jvc", code) || code.empty())
        return "JVC picture modes are two hex characters, e.g. 0C";
    return jvc_operate(host, port, password, {'P', 'M', 'P', 'M', uint8_t(code[0]), uint8_t(code[1])}, timeout_ms);
}

bool picture_mode_valid(const std::string &type, const std::string &code)
{
    if (code.empty())
        return true;
    if (type == "jvc")
        return code.size() == 2 && std::isxdigit(uint8_t(code[0])) && std::isxdigit(uint8_t(code[1])) &&
               !std::islower(uint8_t(code[0])) && !std::islower(uint8_t(code[1]));
    if (type == "sony") {
        if (code.size() > 5)
            return false;
        for (char c : code)
            if (!std::isdigit(uint8_t(c)))
                return false;
        return std::stoi(code) <= 0xFFFF;
    }
    return false;
}

// One SDCP set request: item, 2-byte value. Returns "" or an error.
static std::string sony_set(const std::string &host, int port, const std::string &community, uint16_t item,
                            int value, const char *what, int timeout_ms)
{
    Sock s;
    std::string e = connect_to(s, host, port > 0 ? port : 53484, timeout_ms);
    if (!e.empty())
        return e;
    std::string comm = community.empty() ? "SONY" : community;
    comm.resize(4, ' ');
    uint8_t pkt[] = {0x02, 0x0A, uint8_t(comm[0]), uint8_t(comm[1]), uint8_t(comm[2]), uint8_t(comm[3]),
                     0x00, uint8_t(item >> 8), uint8_t(item & 0xFF), 0x02, uint8_t(value >> 8), uint8_t(value & 0xFF)};
    if (!send_all(s, pkt, sizeof pkt, timeout_ms))
        return "cannot send the command";
    std::vector<uint8_t> in;
    if (!recv_n(s, in, 10, timeout_ms))
        return "no answer (is PJ Talk enabled on the projector?)";
    if (in[0] != 0x02 || in[1] != 0x0A)
        return "unexpected answer (not a Sony projector?)";
    if (in[6] != 0x01) {
        std::vector<uint8_t> code;
        recv_n(s, code, 2, 200);
        if (code.size() == 2 && code[0] == 0x01 && code[1] == 0x04)
            return std::string("the projector has no such ") + what;
        return "the projector refused the command (wrong community, or in standby?)";
    }
    return "";
}

std::string sony_calib_preset(const std::string &host, int port, const std::string &community, int value,
                              int timeout_ms)
{
    if (value < 0 || value > 0xFFFF)
        return "Sony preset numbers are 0 to 65535";
    return sony_set(host, port, community, 0x0002, value, "picture preset", timeout_ms);
}

std::string sony_picture_position(const std::string &host, int port, const std::string &community, int memory,
                                  int timeout_ms)
{
    if (memory < 1 || memory > 7)
        return "Sony picture positions are 1 to 7";
    // 0 = 1.85:1, 1 = 2.35:1, 2.. = Custom 1..
    return sony_set(host, port, community, 0x0066, memory - 1, "picture position", timeout_ms);
}

int lens_memory_for(const ProjectorSettings &p, float aspect)
{
    if (aspect <= 0)
        return 0;
    if (aspect < 1.9f)
        return p.memory_narrow;
    if (aspect < 2.2f)
        return p.memory_medium ? p.memory_medium : p.memory_wide;
    return p.memory_wide;
}

void LensFollower::reset()
{
    current_ = candidate_ = 0;
    since_ = 0;
    widest_ = 0;
}

int LensFollower::update(const ProjectorSettings &p, float aspect, double now)
{
    if (p.type == "none" || p.follow == "off")
        return 0;
    const int want = lens_memory_for(p, aspect);
    if (want == 0 || want == current_) {
        candidate_ = 0;
        return 0;
    }
    // "film": only ever widen within one film, so an IMAX section or a 16:9
    // logo does not send the lens back and forth.
    if (p.follow == "film" && current_ != 0 && aspect <= widest_ + 0.02f) {
        candidate_ = 0;
        return 0;
    }
    if (want != candidate_) {
        candidate_ = want;
        since_ = now;
        return 0;
    }
    if (now - since_ < p.hold_seconds)
        return 0;
    current_ = want;
    candidate_ = 0;
    // Moved narrower (a locked shape): widening again starts from there.
    widest_ = aspect;
    return want;
}

ProjectorClient::ProjectorClient() : t_([this] { loop(); }) {}

ProjectorClient::~ProjectorClient()
{
    {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
    }
    cv_.notify_all();
    t_.join();
}

void ProjectorClient::configure(const ProjectorSettings &p)
{
    std::lock_guard<std::mutex> lk(m_);
    p_ = p;
}

void ProjectorClient::recall(int memory)
{
    {
        std::lock_guard<std::mutex> lk(m_);
        pending_ = memory;
    }
    cv_.notify_all();
}

void ProjectorClient::picture_mode(const std::string &code)
{
    {
        std::lock_guard<std::mutex> lk(m_);
        pending_mode_ = code;
    }
    cv_.notify_all();
}

std::string ProjectorClient::last_mode() const
{
    std::lock_guard<std::mutex> lk(m_);
    return last_mode_;
}

std::string ProjectorClient::last_error() const
{
    std::lock_guard<std::mutex> lk(m_);
    return err_;
}

void ProjectorClient::loop()
{
    std::unique_lock<std::mutex> lk(m_);
    for (;;) {
        cv_.wait(lk, [&] { return stop_ || pending_ != 0 || !pending_mode_.empty(); });
        if (stop_)
            return;
        if (!pending_mode_.empty()) {
            std::string code = pending_mode_;
            pending_mode_.clear();
            ProjectorSettings p = p_;
            lk.unlock();
            std::string e = p.type == "jvc"    ? jvc_picture_mode(p.host, p.port, p.password, code)
                            : p.type == "sony" ? sony_calib_preset(p.host, p.port, p.password, std::stoi(code))
                                               : "no projector set up";
            if (e.empty())
                KLOGI("projector", "picture mode %s", code.c_str());
            else
                KLOGW("projector", "picture mode %s: %s", code.c_str(), e.c_str());
            lk.lock();
            err_ = e;
            if (e.empty())
                last_mode_ = code;
            continue;
        }
        int mem = pending_;
        pending_ = 0;
        ProjectorSettings p = p_;
        lk.unlock();
        std::string e;
        if (p.type == "jvc")
            e = jvc_load_memory(p.host, p.port, p.password, mem);
        else if (p.type == "sony")
            e = sony_picture_position(p.host, p.port, p.password, mem);
        else
            e = "no projector set up";
        if (e.empty()) {
            KLOGI("projector", "lens memory %d recalled", mem);
            last_sent_ = mem;
        } else {
            KLOGW("projector", "lens memory %d: %s", mem, e.c_str());
        }
        lk.lock();
        err_ = e;
    }
}

} // namespace kestrel
