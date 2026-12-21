// SPDX-License-Identifier: GPL-3.0-or-later
#include "frontend/motif/motif_keys.hpp"

#include <cstring>

namespace em34xx::motif {

namespace {

struct Key {
    const char* name;   // XKB key name (xkeyboard-config's keycodes files)
    uint16_t hid;       // USB HID usage, Keyboard/Keypad page
};

// Positions, not characters. Compiled from the two public naming schemes:
// xkeyboard-config's key names (row letter + column: AE = the digit row,
// AD, AC, AB below it) and the HID Usage Tables, section 10. A few keys
// have a second, alias name some keycode sets use as the real one.
constexpr Key kKeys[] = {
    {"ESC", 0x29}, {"TLDE", 0x35},
    {"AE01", 0x1E}, {"AE02", 0x1F}, {"AE03", 0x20}, {"AE04", 0x21}, {"AE05", 0x22}, {"AE06", 0x23},
    {"AE07", 0x24}, {"AE08", 0x25}, {"AE09", 0x26}, {"AE10", 0x27}, {"AE11", 0x2D}, {"AE12", 0x2E},
    {"AE13", 0x89}, {"BKSP", 0x2A}, {"TAB", 0x2B},
    {"AD01", 0x14}, {"AD02", 0x1A}, {"AD03", 0x08}, {"AD04", 0x15}, {"AD05", 0x17}, {"AD06", 0x1C},
    {"AD07", 0x18}, {"AD08", 0x0C}, {"AD09", 0x12}, {"AD10", 0x13}, {"AD11", 0x2F}, {"AD12", 0x30},
    {"BKSL", 0x31}, {"RTRN", 0x28}, {"CAPS", 0x39},
    {"AC01", 0x04}, {"AC02", 0x16}, {"AC03", 0x07}, {"AC04", 0x09}, {"AC05", 0x0A}, {"AC06", 0x0B},
    {"AC07", 0x0D}, {"AC08", 0x0E}, {"AC09", 0x0F}, {"AC10", 0x33}, {"AC11", 0x34},
    {"AC12", 0x32},   // the ISO key left of Enter, where it is named apart from BKSL
    {"LFSH", 0xE1}, {"LSGT", 0x64},
    {"AB01", 0x1D}, {"AB02", 0x1B}, {"AB03", 0x06}, {"AB04", 0x19}, {"AB05", 0x05}, {"AB06", 0x11},
    {"AB07", 0x10}, {"AB08", 0x36}, {"AB09", 0x37}, {"AB10", 0x38}, {"AB11", 0x87},
    {"RTSH", 0xE5}, {"LCTL", 0xE0}, {"LWIN", 0xE3}, {"LMTA", 0xE3}, {"LALT", 0xE2}, {"SPCE", 0x2C},
    {"RALT", 0xE6}, {"ALGR", 0xE6}, {"RWIN", 0xE7}, {"RMTA", 0xE7}, {"COMP", 0x65}, {"MENU", 0x65},
    {"RCTL", 0xE4},
    {"FK01", 0x3A}, {"FK02", 0x3B}, {"FK03", 0x3C}, {"FK04", 0x3D}, {"FK05", 0x3E}, {"FK06", 0x3F},
    {"FK07", 0x40}, {"FK08", 0x41}, {"FK09", 0x42}, {"FK10", 0x43}, {"FK11", 0x44}, {"FK12", 0x45},
    {"FK13", 0x68}, {"FK14", 0x69}, {"FK15", 0x6A}, {"FK16", 0x6B}, {"FK17", 0x6C}, {"FK18", 0x6D},
    {"FK19", 0x6E}, {"FK20", 0x6F}, {"FK21", 0x70}, {"FK22", 0x71}, {"FK23", 0x72}, {"FK24", 0x73},
    {"PRSC", 0x46}, {"SCLK", 0x47}, {"PAUS", 0x48},
    {"INS", 0x49}, {"HOME", 0x4A}, {"PGUP", 0x4B}, {"DELE", 0x4C}, {"END", 0x4D}, {"PGDN", 0x4E},
    {"RGHT", 0x4F}, {"LEFT", 0x50}, {"DOWN", 0x51}, {"UP", 0x52},
    {"NMLK", 0x53}, {"KPDV", 0x54}, {"KPMU", 0x55}, {"KPSU", 0x56}, {"KPAD", 0x57}, {"KPEN", 0x58},
    {"KP1", 0x59}, {"KP2", 0x5A}, {"KP3", 0x5B}, {"KP4", 0x5C}, {"KP5", 0x5D}, {"KP6", 0x5E},
    {"KP7", 0x5F}, {"KP8", 0x60}, {"KP9", 0x61}, {"KP0", 0x62}, {"KPDL", 0x63}, {"KPEQ", 0x67},
    {"KPCO", 0x85}, {"JPCM", 0x8C}, {"HENK", 0x8A}, {"MUHE", 0x8B}, {"HKTG", 0x88}, {"KATA", 0x92},
    {"HIRA", 0x93}, {"ZEHA", 0x94}, {"HNGL", 0x90}, {"HJCV", 0x91},
};

} // namespace

uint32_t hid_from_xkb_name(const char* name) {
    char n[5] = {};
    std::memcpy(n, name, 4);
    for (const Key& k : kKeys)
        if (std::strcmp(k.name, n) == 0) return k.hid;
    return 0;
}

} // namespace em34xx::motif
