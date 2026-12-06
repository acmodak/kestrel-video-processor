// SPDX-License-Identifier: GPL-3.0-or-later
#include "control/control_socket.hpp"

#include "core/log.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace kestrel {

bool ControlServer::start(const std::string &path, Handler h)
{
    path_ = path;
    handler_ = std::move(h);
    listen_fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0)
        return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        KLOGE("control", "socket path too long: %s", path.c_str());
        return false;
    }
    std::strcpy(addr.sun_path, path.c_str());
    unlink(path.c_str());
    if (bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 ||
        listen(listen_fd_, 8) < 0) {
        KLOGE("control", "cannot listen on %s: %s", path.c_str(), std::strerror(errno));
        close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    chmod(path.c_str(), 0660); // owner + group (the UI service's group)
    accept_thread_ = std::thread([this] { accept_loop(); });
    KLOGI("control", "listening on %s", path.c_str());
    return true;
}

void ControlServer::stop()
{
    if (stop_.exchange(true))
        return;
    if (listen_fd_ >= 0) {
        shutdown(listen_fd_, SHUT_RDWR);
        close(listen_fd_);
        listen_fd_ = -1;
    }
    if (accept_thread_.joinable())
        accept_thread_.join();
    for (auto &t : clients_)
        if (t.joinable())
            t.join();
    if (!path_.empty())
        unlink(path_.c_str());
}

void ControlServer::accept_loop()
{
    while (!stop_) {
        pollfd p{listen_fd_, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0)
            continue;
        int fd = accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0)
            continue;
        clients_.emplace_back([this, fd] { client_loop(fd); });
    }
}

void ControlServer::client_loop(int fd)
{
    std::string buf;
    char tmp[4096];
    while (!stop_) {
        pollfd p{fd, POLLIN, 0};
        int r = poll(&p, 1, 200);
        if (r == 0)
            continue;
        ssize_t n = r > 0 ? read(fd, tmp, sizeof(tmp)) : -1;
        if (n <= 0)
            break;
        buf.append(tmp, size_t(n));
        if (buf.size() > (1u << 20)) // 1 MiB without a newline: drop the client
            break;
        size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            nlohmann::json resp;
            try {
                resp = handler_(nlohmann::json::parse(line));
            } catch (const std::exception &e) {
                resp = {{"ok", false}, {"error", e.what()}};
            }
            std::string out = resp.dump() + "\n";
            size_t off = 0;
            while (off < out.size()) {
                ssize_t w = write(fd, out.data() + off, out.size() - off);
                if (w <= 0)
                    break;
                off += size_t(w);
            }
        }
    }
    close(fd);
}

} // namespace kestrel
