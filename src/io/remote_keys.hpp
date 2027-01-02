// SPDX-License-Identifier: GPL-3.0-or-later
// Remote control keys (Linux input event codes, as USB radio and IR
// receivers, MCE remotes and keyboards send them): what Kestrel does with each, and which key
// Kodi is sent while its menus are shown. GPU-free, unit tested.
#pragma once

#include <linux/input-event-codes.h>

#include <string>

namespace kestrel {

// Kestrel's own use of a key (during a film, or with Kestrel's menu open):
// an engine action ("key:up", "pause", "stop", "seek:+10"), or "" for none.
inline std::string kestrel_action_for_key(int code)
{
    switch (code) {
    case KEY_UP: return "key:up";
    case KEY_DOWN: return "key:down";
    case KEY_LEFT: return "key:left";
    case KEY_RIGHT: return "key:right";
    case KEY_ENTER: case KEY_KPENTER: case KEY_OK: case KEY_SELECT: return "key:ok";
    case KEY_BACKSPACE: case KEY_ESC: case KEY_BACK: case KEY_EXIT: return "key:back";
    case KEY_MENU: case KEY_COMPOSE: case KEY_CONTEXT_MENU: case KEY_C: case KEY_M: return "key:menu";
    case KEY_INFO: case KEY_I: return "key:info";
    // The colour buttons, F1 to F4 on a keyboard. The first two only work in
    // the menu: undo this line, save.
    case KEY_RED: case KEY_F1: return "key:undo";
    case KEY_GREEN: case KEY_F2: return "key:save";
    case KEY_YELLOW: case KEY_F3: return "key:profiles";
    case KEY_BLUE: case KEY_F4: return "key:patterns";
    case KEY_ZOOM: return "aspect:hold"; // the Aspect / Zoom button
    case KEY_PLAYPAUSE: case KEY_PLAY: case KEY_PAUSE: case KEY_SPACE: case KEY_P: return "pause";
    case KEY_STOP: case KEY_STOPCD: case KEY_X: return "stop";
    case KEY_FASTFORWARD: case KEY_F: return "seek:+10";
    case KEY_REWIND: case KEY_R: return "seek:-10";
    case KEY_NEXTSONG: case KEY_PAGEUP: return "seek:+60";
    case KEY_PREVIOUSSONG: case KEY_PAGEDOWN: return "seek:-60";
    default: return "";
    }
}

// Arrow keys act again while held (auto-repeat); others only when pressed.
inline bool kestrel_key_repeats(int code)
{
    return code == KEY_UP || code == KEY_DOWN || code == KEY_LEFT || code == KEY_RIGHT;
}

// The key Kodi is sent. Kodi reads a keyboard: remote-only keys become the
// keyboard keys its default keymap knows (Enter = select, Backspace = back,
// C = context menu, I = info, X = stop); everything else, letters and
// numbers included, goes as it is.
inline int kodi_key_for(int code)
{
    switch (code) {
    case KEY_OK: case KEY_SELECT: case KEY_KPENTER: return KEY_ENTER;
    case KEY_BACK: case KEY_EXIT: return KEY_BACKSPACE;
    case KEY_MENU: case KEY_CONTEXT_MENU: case KEY_COMPOSE: return KEY_C;
    case KEY_INFO: return KEY_I;
    case KEY_STOPCD: return KEY_STOP;
    default: return code;
    }
}

// Keys from the web UI's remote, /api/key and the automation server, by name.
inline int kodi_key_for_name(const std::string &name)
{
    if (name == "up") return KEY_UP;
    if (name == "down") return KEY_DOWN;
    if (name == "left") return KEY_LEFT;
    if (name == "right") return KEY_RIGHT;
    if (name == "ok") return KEY_ENTER;
    if (name == "back") return KEY_BACKSPACE;
    if (name == "menu") return KEY_C;
    if (name == "info") return KEY_I;
    return 0;
}

// Whether an input device is worth reading as a remote: it has arrow keys and
// a select key (keyboards, IR receivers, MCE remotes), which leaves out mice,
// power buttons and the like. `has(code)` tells whether it can send a key.
template <class Has> bool looks_like_remote(Has has)
{
    const bool arrows = has(KEY_UP) && has(KEY_DOWN) && has(KEY_LEFT) && has(KEY_RIGHT);
    const bool select = has(KEY_ENTER) || has(KEY_OK) || has(KEY_SELECT) || has(KEY_KPENTER);
    return arrows && select;
}

// The USB receiver a device belongs to, from the kernel's name for its place:
// "usb-0000:00:14.0-3/input1" is part of "usb-0000:00:14.0-3". "" if unknown.
inline std::string receiver_of(const std::string &phys)
{
    const auto slash = phys.rfind("/input");
    return slash == std::string::npos ? "" : phys.substr(0, slash);
}

// Radio remotes often show up as several devices: the arrows on a keyboard,
// Play, Back, Menu or the colour buttons on another one. Whether such a second
// device of a remote's receiver is worth reading: it has a button that Kestrel
// or Kodi uses, and it is not the mouse. Power and sleep alone stay with the
// system.
template <class Has> bool belongs_to_remote(Has has)
{
    if (has(BTN_LEFT))
        return false;
    for (int c : {KEY_ENTER, KEY_OK, KEY_SELECT, KEY_BACK, KEY_EXIT, KEY_MENU, KEY_CONTEXT_MENU, KEY_INFO, KEY_RED,
                  KEY_GREEN, KEY_YELLOW, KEY_BLUE, KEY_ZOOM, KEY_PLAYPAUSE, KEY_PLAY, KEY_PAUSE, KEY_STOPCD,
                  KEY_STOP, KEY_FASTFORWARD, KEY_REWIND, KEY_NEXTSONG, KEY_PREVIOUSSONG})
        if (has(c))
            return true;
    return false;
}

} // namespace kestrel
