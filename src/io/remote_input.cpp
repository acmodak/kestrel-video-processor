// SPDX-License-Identifier: GPL-3.0-or-later
#include "io/remote_input.hpp"

#include "core/log.hpp"
#include "io/remote_keys.hpp"

#include <linux/input.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace kestrel {

namespace {

bool test_bit(const unsigned long *bits, int n)
{
    constexpr int W = 8 * sizeof(unsigned long);
    return (bits[n / W] >> (n % W)) & 1UL;
}

} // namespace

RemoteInput::RemoteInput()
{
    thread_ = std::thread([this] { run(); });
}

RemoteInput::~RemoteInput()
{
    stop_ = true;
    if (thread_.joinable())
        thread_.join();
    while (!devs_.empty())
        close_device(devs_.size() - 1);
}

std::vector<RemoteKey> RemoteInput::take()
{
    std::lock_guard<std::mutex> lk(m_);
    std::vector<RemoteKey> out;
    out.swap(q_);
    return out;
}

void RemoteInput::close_device(size_t i)
{
    ioctl(devs_[i].fd, EVIOCGRAB, 0);
    ::close(devs_[i].fd);
    devs_.erase(devs_.begin() + long(i));
}

void RemoteInput::scan()
{
    DIR *d = opendir("/dev/input");
    if (!d)
        return;
    while (dirent *e = readdir(d)) {
        if (std::strncmp(e->d_name, "event", 5) != 0)
            continue;
        const std::string path = std::string("/dev/input/") + e->d_name;
        if (std::any_of(devs_.begin(), devs_.end(), [&](const Device &x) { return x.path == path; }) ||
            std::find(refused_.begin(), refused_.end(), path) != refused_.end())
            continue;
        int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            if ((errno == EACCES || errno == EPERM) && !denied_logged_) {
                KLOGW("remote", "cannot read %s: %s (add the kestrel user to group input)", path.c_str(),
                      std::strerror(errno));
                denied_logged_ = true;
            }
            continue;
        }
        unsigned long keys[KEY_MAX / (8 * sizeof(unsigned long)) + 1] = {};
        char name[128] = "?";
        ioctl(fd, EVIOCGNAME(sizeof name), name);
        char phys[128] = "";
        ioctl(fd, EVIOCGPHYS(sizeof phys - 1), phys);
        const std::string receiver = receiver_of(phys);
        const auto has = [&](int c) { return test_bit(keys, c); };
        const bool keys_ok = ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) >= 0;
        const bool remote = keys_ok && looks_like_remote(has);
        const bool part = keys_ok && !remote && !receiver.empty() && belongs_to_remote(has) &&
                          std::any_of(devs_.begin(), devs_.end(),
                                      [&](const Device &x) { return x.remote && x.receiver == receiver; });
        if (!remote && !part) {
            ::close(fd);
            refused_.push_back(path); // not a remote; not looked at again until it is unplugged
            continue;
        }
        // Grabbed: the console (and anything else) no longer sees its keys.
        const bool grabbed = ioctl(fd, EVIOCGRAB, 1) == 0;
        KLOGI("remote", "reading %s (%s)%s", name, path.c_str(), grabbed ? "" : ", not grabbed");
        devs_.push_back({fd, path, name, receiver, remote});
        if (remote)
            refused_.clear(); // its other parts may have been looked at before it
    }
    closedir(d);
}

void RemoteInput::run()
{
    auto next_scan = std::chrono::steady_clock::time_point{};
    while (!stop_) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_scan) {
            // Forget refused paths that are gone, so a new device on that node is looked at.
            refused_.erase(std::remove_if(refused_.begin(), refused_.end(),
                                          [](const std::string &p) { return access(p.c_str(), F_OK) != 0; }),
                           refused_.end());
            scan();
            next_scan = now + std::chrono::seconds(2);
        }
        std::vector<pollfd> pf;
        for (auto &d : devs_)
            pf.push_back({d.fd, POLLIN, 0});
        if (pf.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        if (poll(pf.data(), pf.size(), 200) <= 0)
            continue;
        for (size_t i = pf.size(); i-- > 0;) {
            if (pf[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                KLOGI("remote", "%s went away", devs_[i].name.c_str());
                close_device(i);
                continue;
            }
            if (!(pf[i].revents & POLLIN))
                continue;
            input_event ev[64];
            ssize_t n;
            while ((n = ::read(devs_[i].fd, ev, sizeof ev)) > 0) {
                std::lock_guard<std::mutex> lk(m_);
                for (size_t k = 0; k < size_t(n) / sizeof(input_event); k++)
                    if (ev[k].type == EV_KEY && q_.size() < 256)
                        q_.push_back({ev[k].code, ev[k].value});
            }
            if (n < 0 && errno == ENODEV) {
                KLOGI("remote", "%s went away", devs_[i].name.c_str());
                close_device(i);
            }
        }
    }
}

} // namespace kestrel
