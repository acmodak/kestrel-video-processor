// SPDX-License-Identifier: GPL-3.0-or-later
// The on-screen menu: pages of settings driven by remote keys.
//
// Pure logic: it reads the current settings, schema and status as JSON and
// answers each key with a settings patch (or nothing). Drawing is separate
// (osd/osd_render.hpp), so this is unit tested without a GPU.
#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <utility>
#include <vector>

namespace kestrel {

// One line on the screen.
struct MenuLine {
    std::string label, value;
    bool selected = false;
    bool link = false;      // opens a page
    bool info = false;      // read-only
};

// A short message, menu closed: the shape lock, or one from a control system
// (volume, a doorbell).
struct Toast {
    std::string text;           // one line, or two with '\n'
    std::string color;          // RRGGBB, empty: the menu's ink
    bool top = false;           // at the top instead of the bottom
    float opacity = 0.875f;     // of the panel behind the text
    float level = -1;           // 0..1: a bar under the text (volume); below 0: none
    bool operator==(const Toast &) const = default;
};

struct MenuView {
    std::string title;
    std::string hint;       // bottom line: what the keys do here
    std::vector<MenuLine> lines;
    Toast toast;            // with text: only this short message, no menu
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
    // True once after OK on Save: the caller keeps the settings.
    bool take_save() { return std::exchange(save_, false); }
    // Changes whenever what is drawn may change (for redraw decisions).
    uint64_t revision() const { return rev_; }

    enum class Kind { Link, Bool, Choice, Number, Presets, SubTrack, AudioTrack, Input, Lock, Info, Save, Close };
    struct Item {
        std::string label;
        Kind kind;
        std::string path;            // settings path ("tonemap.brightness"), or page id for links
        double step = 0;             // Number
        std::vector<double> presets; // Presets
        std::string unit;
        int decimals = 2;
        // Shown only while a setting (path) has this value; "!x": any other.
        // For settings that do nothing otherwise.
        std::string when_path, when_is;
        std::string unless; // left out while this switch is on
    };
    struct Page {
        std::string id, title;
        std::vector<Item> items;
    };

private:
    const Page &page() const;
    static bool shown(const Item &it, const nlohmann::json &settings);
    void step(int dir, const nlohmann::json &settings); // to the next line that is shown
    std::vector<MenuLine> info_lines(const nlohmann::json &status) const;
    std::vector<Page> pages_;
    std::vector<std::pair<int, int>> stack_; // (page, selected) to go back to
    int page_ = 0, sel_ = 0;
    bool open_ = false;
    bool save_ = false;
    uint64_t rev_ = 1;
};

// "tonemap.brightness" in a nested object.
const nlohmann::json *json_at(const nlohmann::json &j, const std::string &path);
nlohmann::json patch_for(const std::string &path, const nlohmann::json &value);

} // namespace kestrel
