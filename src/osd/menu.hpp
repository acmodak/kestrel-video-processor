// SPDX-License-Identifier: GPL-3.0-or-later
// The on-screen menu: pages of settings driven by remote keys.
//
// Pure logic: it reads the current settings, schema and status as JSON and
// answers each key with a settings patch (or nothing). Drawing is separate
// (osd/osd_render.hpp), so this is unit tested without a GPU.
#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace kestrel {

// One line on the screen.
struct MenuLine {
    std::string label, value;
    bool selected = false;
    bool link = false;      // opens a page
    bool info = false;      // read-only
};

struct MenuView {
    std::string title;
    std::string hint;       // bottom line: what the keys do here
    std::vector<MenuLine> lines;
    std::string toast;      // not empty: only this short message, no menu
};

class Menu {
public:
    Menu();
    bool open() const { return open_; }
    void close();
    // Keys: menu, up, down, left, right, ok, back. Returns true when the key
    // was used by the menu (otherwise the caller acts on it, e.g. seeking).
    // *patch receives a settings change to apply, if any.
    bool key(const std::string &k, const nlohmann::json &settings, const nlohmann::json &schema,
             const nlohmann::json &status, nlohmann::json *patch);
    MenuView view(const nlohmann::json &settings, const nlohmann::json &schema,
                  const nlohmann::json &status) const;
    // Changes whenever what is drawn may change (for redraw decisions).
    uint64_t revision() const { return rev_; }

    enum class Kind { Link, Bool, Choice, Number, Presets, SubTrack, AudioTrack, Input, Lock, Info, Close };
    struct Item {
        std::string label;
        Kind kind;
        std::string path;            // settings path ("tonemap.brightness"), or page id for links
        double step = 0;             // Number
        std::vector<double> presets; // Presets
        std::string unit;
        int decimals = 2;
    };
    struct Page {
        std::string id, title;
        std::vector<Item> items;
    };

private:
    const Page &page() const;
    std::vector<MenuLine> info_lines(const nlohmann::json &status) const;
    std::vector<Page> pages_;
    std::vector<std::pair<int, int>> stack_; // (page, selected) to go back to
    int page_ = 0, sel_ = 0;
    bool open_ = false;
    uint64_t rev_ = 1;
};

// "tonemap.brightness" in a nested object.
const nlohmann::json *json_at(const nlohmann::json &j, const std::string &path);
nlohmann::json patch_for(const std::string &path, const nlohmann::json &value);

} // namespace kestrel
