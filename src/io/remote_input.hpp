// SPDX-License-Identifier: GPL-3.0-or-later
// The remote control, read straight from the kernel's input devices
// (/dev/input/event*): USB IR receivers (FLIRC and the like), MCE remotes
// through the kernel's IR drivers, keyboards. With the direct display output
// there is no desktop to deliver keys, so Kestrel reads them itself.
//
// Devices that look like remotes (arrows + select, io/remote_keys.hpp) are
// opened and grabbed, so the console does not also get the keys. Devices
// plugged in later are found within 2 seconds. Needs read access to
// /dev/input/event* (group input).
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kestrel {

struct RemoteKey {
    int code = 0;  // Linux input key code (KEY_*)
    int value = 0; // 1 pressed, 0 released, 2 auto-repeat
};

class RemoteInput {
public:
    RemoteInput();
    ~RemoteInput();
    RemoteInput(const RemoteInput &) = delete;
    RemoteInput &operator=(const RemoteInput &) = delete;

    // Keys since the last call, oldest first.
    std::vector<RemoteKey> take();

private:
    struct Device {
        int fd = -1;
        std::string path, name;
        std::string receiver; // the USB receiver it is part of, "" if unknown
        bool remote = false;  // has the arrows; otherwise another part of one that has
    };
    void run();
    void scan();
    void close_device(size_t i);

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::vector<Device> devs_; // reader thread only
    std::vector<std::string> refused_;
    bool denied_logged_ = false;
    std::mutex m_;
    std::vector<RemoteKey> q_;
};

} // namespace kestrel
