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
    bool changed = false;   // not as saved: gone after a restart
    float level = -1;       // selected number: where it is in its range, 0..1
};

// The brightness histogram on the information page (bins even in PQ).
struct MenuGraph {
    std::vector<float> bins;                         // heights, 0..1
    std::vector<std::pair<float, std::string>> ticks; // position 0..1, nits
    float frame_peak = -1, display_peak = -1;        // positions 0..1
};

struct MenuView {
    std::string title;
    std::string hint;       // bottom line: what the keys do here
    std::vector<MenuLine> lines;
    std::vector<MenuLine> pages; // the list of pages on the left; empty: folded away
    std::string help, help2;     // about the selected line
    bool unsaved = false;
    bool above = false, below = false; // more lines than fit
    MenuGraph graph;
    std::string toast;      // not empty: only this short message, no menu
};

class Menu {
public:
    Menu();
    // Lines that fit the screen at full size; longer pages scroll.
    static constexpr int kMaxRows = 14;

    bool open() const { return open_; }
    void close();
    // Keys: menu, up, down, left, right, ok, back; info, profiles, patterns
    // (straight to that page); save, undo (this line, as saved). Returns true
    // when the key was used by the menu (otherwise the caller acts on it, e.g.
    // seeking). *patch receives a settings change to apply, if any.
    //
    // Besides what the engine reports, `status` may hold: "unsaved"; "saved"
    // and "kept" (the saved settings, and what saving now would keep: where
    // they differ, a line is marked); "profiles" ([{name, active}]).
    bool key(const std::string &k, const nlohmann::json &settings, const nlohmann::json &schema,
             const nlohmann::json &status, nlohmann::json *patch);
    MenuView view(const nlohmann::json &settings, const nlohmann::json &schema,
                  const nlohmann::json &status) const;
    // Once after the key that asked for it, for the caller to do: "save",
    // "revert", "profile:NAME", "pattern:NAME", "patterns:off"; or "".
    std::string take_action() { return std::exchange(action_, std::string()); }
    // Changes whenever what is drawn may change (for redraw decisions).
    uint64_t revision() const { return rev_; }

    enum class Kind { Link, Bool, Choice, Number, Presets, SubTrack, AudioTrack, Input, Lock, Info, Save, Revert, Close, Profile, Pattern, PatternsOff };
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
        bool listed = true; // in the list of pages; otherwise reached from another page
        int sel = 0;        // the line last chosen
    };
    const std::vector<Page> &pages() const { return pages_; } // for tests

private:
    Page &page() { return pages_[size_t(page_)]; }
    const Page &page() const { return pages_[size_t(page_)]; }
    int find(const std::string &id) const;
    static bool shown(const Item &it, const nlohmann::json &settings);
    void fill_profiles(const nlohmann::json &status); // that page's lines
    void enter(int page, const nlohmann::json &settings);
    void step(int dir, const nlohmann::json &settings); // to the next line that is shown
    void step_page(int dir);
    bool page_changed(const Page &p, const nlohmann::json &settings, const nlohmann::json &status) const;
    void info_view(const nlohmann::json &settings, const nlohmann::json &status, MenuView *v) const;
    std::vector<Page> pages_;
    std::vector<int> stack_; // pages to go back to, from a page inside another
    int page_ = 0;
    int info_ = 0;           // which information page
    bool list_ = true;       // the list of pages has the keys
    bool open_ = false;
    std::string action_;
    uint64_t rev_ = 1;
};

// "tonemap.brightness" in a nested object.
const nlohmann::json *json_at(const nlohmann::json &j, const std::string &path);
nlohmann::json patch_for(const std::string &path, const nlohmann::json &value);

} // namespace kestrel
