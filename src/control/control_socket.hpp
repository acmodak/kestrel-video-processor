// SPDX-License-Identifier: GPL-3.0-or-later
// Local control interface: newline-delimited JSON over a Unix socket.
//
// Request:  {"cmd": "status"} | {"cmd": "get_settings"} | {"cmd": "schema"}
//           {"cmd": "set_settings", "patch": {...}} | {"cmd": "save"}
// Response: {"ok": true, ...} or {"ok": false, "error": "..."}
//
// The web service (kestrel-ui) talks to this socket and serves the web UI.
// Each client has its own thread, so the handler must be thread-safe
// (Engine::handle is).
#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace kestrel {

class ControlServer {
public:
    using Handler = std::function<nlohmann::json(const nlohmann::json &)>;
    ~ControlServer() { stop(); }
    bool start(const std::string &path, Handler h);
    void stop();

private:
    void accept_loop();
    void client_loop(int fd);
    std::string path_;
    Handler handler_;
    int listen_fd_ = -1;
    std::atomic<bool> stop_{false};
    std::thread accept_thread_;
    std::vector<std::thread> clients_;
};

} // namespace kestrel
