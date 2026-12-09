// SPDX-License-Identifier: GPL-3.0-or-later
// The screen as text, for the monitor's `screen` and `wait`: a display's
// cells (DisplaySource::screen_cells) decoded in the terminal family's code.
#pragma once

#include "machine/peripherals.hpp"

#include <string>
#include <vector>

namespace em34xx {

struct ScreenText {
    // One UTF-8 line per row, one character per cell: the main rows, then
    // the status row(s). Blank cells, field attributes and controls are
    // spaces; a cell whose character is not known (a second font, the
    // APL/GE set, an unidentified glyph) is U+FFFD.
    std::vector<std::string> lines;
    int main_rows = 0;
    int cursor_row = -1, cursor_col = -1;   // 0-based; -1 without a cursor
};

// EBCDIC cells are decoded with the code page `ccsid` (37 when unknown).
ScreenText screen_text(const ScreenCells& cells, const std::string& ccsid = "37");

// Where `needle` first appears within one line, row by row: true with its
// row and column (both 0-based, the column in cells).
bool screen_find(const ScreenText& text, const std::string& needle, int& row, int& col);

} // namespace em34xx
