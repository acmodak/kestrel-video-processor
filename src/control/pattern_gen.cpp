// SPDX-License-Identifier: GPL-3.0-or-later
#include "control/pattern_gen.hpp"

#include "core/log.hpp"

#include <algorithm>
#include <cstring>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace kestrel {

// Value of attribute `name` inside the element starting at `pos`.
static bool attr(const std::string &xml, size_t pos, const char *name, double *v)
{
    size_t end = xml.find('>', pos);
    std::string key = std::string(" ") + name + "=";
    size_t a = xml.find(key, pos);
    if (a == std::string::npos || a > end)
        return false;
    a += key.size();
    if (a >= xml.size())
        return false;
    char q = xml[a];
    if (q == '"' || q == '\'')
        a++;
    try {
        *v = std::stod(xml.substr(a, 32));
    } catch (...) {
        return false;
    }
    return true;
}

static bool colour(const std::string &xml, const char *tag, float out[3], int codes[3], int *bits)
{
    size_t p = xml.find(std::string("<") + tag);
    if (p == std::string::npos)
        return false;
    double r, g, b, d = 8;
    if (!attr(xml, p, "red", &r) || !attr(xml, p, "green", &g) || !attr(xml, p, "blue", &b))
        return false;
    attr(xml, p, "bits", &d);
    const int depth = std::clamp(int(d), 1, 16);
    const double full = double((1 << depth) - 1);
    const double v[3] = {r, g, b};
    for (int i = 0; i < 3; i++) {
        out[i] = float(std::clamp(v[i] / full, 0.0, 1.0));
        if (codes)
            codes[i] = int(v[i]);
    }
    if (bits)
        *bits = depth;
    return true;
}

bool parse_resolve_patch(const std::string &xml, Patch *out)
{
    Patch p;
    if (!colour(xml, "color", p.fg, p.fg_code, &p.bits))
        return false;
    colour(xml, "background", p.bg, nullptr, nullptr); // optional: black
    size_t g = xml.find("<geometry");
    double x, y, cx, cy;
    if (g != std::string::npos && attr(xml, g, "x", &x) && attr(xml, g, "y", &y) && attr(xml, g, "cx", &cx) &&
        attr(xml, g, "cy", &cy) && cx > 0 && cy > 0) {
        p.rect[0] = float(std::clamp(x, 0.0, 1.0));
        p.rect[1] = float(std::clamp(y, 0.0, 1.0));
        p.rect[2] = float(std::clamp(cx, 0.0, 1.0));
        p.rect[3] = float(std::clamp(cy, 0.0, 1.0));
    }
    p.valid = true;
    *out = p;
    return true;
}

PatternGenerator::PatternGenerator() : t_([this] { loop(); }) {}

PatternGenerator::~PatternGenerator()
{
    {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
        cfg_gen_++;
    }
    if (fd_ >= 0)
        shutdown(fd_, SHUT_RDWR);
    cv_.notify_all();
    t_.join();
}

void PatternGenerator::configure(bool enabled, const std::string &host, int port)
{
    {
        std::lock_guard<std::mutex> lk(m_);
        if (enabled == enabled_ && host == host_ && port == port_)
            return;
        enabled_ = enabled;
        host_ = host;
        port_ = port;
        cfg_gen_++;
        if (!enabled)
            patch_ = {};
    }
    if (fd_ >= 0)
        shutdown(fd_, SHUT_RDWR); // drop the old connection
    cv_.notify_all();
}

Patch PatternGenerator::patch(uint64_t *seq) const
{
    std::lock_guard<std::mutex> lk(m_);
    if (seq)
        *seq = seq_;
    return patch_;
}

std::string PatternGenerator::last_error() const
{
    std::lock_guard<std::mutex> lk(m_);
    return err_;
}

static bool recv_n(int fd, void *buf, size_t n)
{
    char *p = static_cast<char *>(buf);
    while (n > 0) {
        pollfd pf{fd, POLLIN, 0};
        int r = poll(&pf, 1, 1000);
        if (r < 0)
            return false;
        if (r == 0)
            continue; // idle between patches is normal
        ssize_t got = recv(fd, p, n, 0);
        if (got <= 0)
            return false;
        p += got;
        n -= size_t(got);
    }
    return true;
}

void PatternGenerator::loop()
{
    std::unique_lock<std::mutex> lk(m_);
    while (!stop_) {
        cv_.wait(lk, [&] { return stop_ || (enabled_ && !host_.empty()); });
        if (stop_)
            return;
        const uint64_t gen = cfg_gen_;
        const std::string host = host_;
        const int port = port_;
        lk.unlock();

        std::string err;
        addrinfo hints{}, *res = nullptr;
        hints.ai_socktype = SOCK_STREAM;
        int fd = -1;
        if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) == 0 && res) {
            for (addrinfo *a = res; a && fd < 0; a = a->ai_next) {
                fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
                if (fd >= 0 && connect(fd, a->ai_addr, a->ai_addrlen) != 0) {
                    close(fd);
                    fd = -1;
                }
            }
            freeaddrinfo(res);
            if (fd < 0)
                err = "cannot connect to " + host + ":" + std::to_string(port) + " (is the calibration software waiting for a generator?)";
        } else {
            err = "cannot resolve " + host;
        }
        if (fd >= 0) {
            fd_ = fd;
            connected_ = true;
            KLOGI("calib", "pattern generator connected to %s:%d", host.c_str(), port);
            {
                std::lock_guard<std::mutex> g(m_);
                err_.clear();
            }
            for (;;) {
                uint8_t len_be[4];
                if (!recv_n(fd, len_be, 4))
                    break;
                uint32_t n = uint32_t(len_be[0]) << 24 | uint32_t(len_be[1]) << 16 | uint32_t(len_be[2]) << 8 | len_be[3];
                if (n == 0 || n > (1u << 20)) {
                    err = "unexpected message (not the Resolve protocol?)";
                    break;
                }
                std::string xml(n, '\0');
                if (!recv_n(fd, xml.data(), n))
                    break;
                Patch p;
                if (parse_resolve_patch(xml, &p)) {
                    std::lock_guard<std::mutex> g(m_);
                    patch_ = p;
                    seq_++;
                }
            }
            connected_ = false;
            fd_ = -1;
            close(fd);
            KLOGI("calib", "pattern generator disconnected");
        }
        lk.lock();
        if (!err.empty())
            err_ = err;
        // Retry every 2 s while enabled (the software may not be listening yet).
        cv_.wait_for(lk, std::chrono::seconds(2), [&] { return stop_ || cfg_gen_ != gen; });
    }
}

} // namespace kestrel
