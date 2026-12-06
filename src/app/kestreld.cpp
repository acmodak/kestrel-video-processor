// SPDX-License-Identifier: GPL-3.0-or-later
// kestreld: the Kestrel video processor service.
#include "app/engine.hpp"
#include "control/control_socket.hpp"
#include "core/log.hpp"

#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>

using namespace kestrel;

static Engine *g_engine = nullptr;

static void on_signal(int)
{
    if (g_engine)
        g_engine->stop();
}

static void usage()
{
    std::fprintf(stderr,
                 "kestreld - real-time HDR video processor\n\n"
                 "usage: kestreld [options]\n"
                 "  -c, --config FILE      settings (JSON); default /etc/kestrel/kestrel.json\n"
                 "  -i, --input SPEC       testpattern | file:PATH | decklink[:N]\n"
                 "  -o, --output SPEC      display[:N] | window | y4m:PATH | null | null-paced\n"
                 "  -n, --frames N         stop after N output frames\n"
                 "  -s, --set JSON         settings patch, e.g. '{\"interp\":{\"enabled\":true}}'\n"
                 "      --socket PATH      control socket (default /run/kestrel/kestreld.sock, '' = off)\n"
                 "      --gpu NAME         Vulkan device name to use\n"
                 "      --no-software      refuse software Vulkan drivers\n"
                 "  -v, --verbose          debug logging\n"
                 "      --print-settings   print the effective settings and exit\n");
}

int main(int argc, char **argv)
{
    std::string config = "/etc/kestrel/kestrel.json";
    std::string socket_path = "/run/kestrel/kestreld.sock";
    std::string input, output, patch;
    int frames = -1;
    bool verbose = false, print = false;
    EngineOptions eo;

    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", a.c_str());
                std::exit(1);
            }
            return argv[++i];
        };
        if (a == "-c" || a == "--config") config = next();
        else if (a == "-i" || a == "--input") input = next();
        else if (a == "-o" || a == "--output") output = next();
        else if (a == "-n" || a == "--frames") frames = std::stoi(next());
        else if (a == "-s" || a == "--set") patch = next();
        else if (a == "--socket") socket_path = next();
        else if (a == "--gpu") eo.gpu_name = next();
        else if (a == "--no-software") eo.allow_software_gpu = false;
        else if (a == "-v" || a == "--verbose") verbose = true;
        else if (a == "--print-settings") print = true;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else { usage(); return 1; }
    }

    Settings s;
    std::string err;
    if (!config.empty()) {
        if (load_settings(config, s, &err))
            KLOGI("main", "settings from %s", config.c_str());
        else
            KLOGW("main", "%s (using defaults)", err.c_str());
    }
    eo.config_path = config;

    // Command-line overrides.
    if (!input.empty()) {
        if (input == "testpattern") s.input.source = "testpattern";
        else if (input.rfind("file:", 0) == 0) { s.input.source = "file"; s.input.path = input.substr(5); }
        else if (input.rfind("decklink", 0) == 0) {
            s.input.source = "decklink";
            if (input.size() > 9) s.input.decklink_device = std::stoi(input.substr(9));
        } else { std::fprintf(stderr, "bad --input\n"); return 1; }
    }
    if (!output.empty()) {
        if (output.rfind("display", 0) == 0) {
            s.output.sink = "display";
            if (output.size() > 8) s.output.display_index = std::stoi(output.substr(8));
        } else if (output.rfind("y4m:", 0) == 0) { s.output.sink = "y4m"; s.output.path = output.substr(4); }
        else if (output == "null") s.output.sink = "null";
        else if (output == "null-paced") s.output.sink = "null-paced";
        else if (output == "window") s.output.sink = "window";
        else { std::fprintf(stderr, "bad --output\n"); return 1; }
    }
    if (frames >= 0)
        s.output.max_frames = frames;
    if (!patch.empty()) {
        try {
            s = merge_settings(s, nlohmann::json::parse(patch));
        } catch (const std::exception &e) {
            std::fprintf(stderr, "bad --set: %s\n", e.what());
            return 1;
        }
    }
    if (verbose)
        s.log_level = "debug";
    for (auto &f : s.sanitize())
        KLOGW("main", "setting %s was out of range and was corrected", f.c_str());
    if (print) {
        std::printf("%s\n", nlohmann::json(s).dump(2).c_str());
        return 0;
    }

    Engine engine(s, eo);
    g_engine = &engine;
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    if (!engine.init()) {
        KLOGE("main", "initialisation failed");
        return 1;
    }

    ControlServer ctl;
    if (!socket_path.empty())
        ctl.start(socket_path, [&](const nlohmann::json &req) { return engine.handle(req); });

    int rc = engine.run();
    ctl.stop();
    return rc;
}
