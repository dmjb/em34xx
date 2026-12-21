// SPDX-License-Identifier: GPL-3.0-or-later
// Host key codes for the Motif front end: XKB key names ("AE01", "RTRN",
// "KP7") to USB HID usages (Keyboard/Keypad page 0x07). XKB names a key by
// its position, whatever keycode set the X server uses (evdev on Linux,
// XQuartz's own on macOS), so the table does not depend on the server.
#pragma once

#include <cstdint>

namespace em34xx::motif {

// name: an XKB key name, up to 4 characters, not necessarily terminated.
// Returns 0 for a name with no usage on the keyboard page.
uint32_t hid_from_xkb_name(const char* name);

} // namespace em34xx::motif
