// SPDX-License-Identifier: GPL-3.0-or-later
// Motif front end (experimental, minimal): an X11 window with a menu bar,
// the terminal's picture and a status line; host keys by XKB key name.
// Must run on the main thread. See docs/frontend-motif.md.
#pragma once

#include "frontend/frontend.hpp"

#include <memory>

namespace em34xx {

std::unique_ptr<Frontend> make_motif_frontend();

} // namespace em34xx
