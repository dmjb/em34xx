// SPDX-License-Identifier: GPL-3.0-or-later
#include "monitor/screen_text.hpp"

#include <doctest/doctest.h>

using namespace em34xx;

namespace {

ScreenCells::Cell cell(uint8_t code, uint8_t set = 0, bool blank = false) { return ScreenCells::Cell{code, set, blank}; }

} // namespace

TEST_CASE("screen text: EBCDIC cells") {
    ScreenCells c;
    c.code = ScreenCells::Code::Ebcdic;
    c.main_rows = 1;
    // "A b", an attribute byte (22), a hidden "X", a font-2 cell; then a status row.
    c.rows.push_back({cell(0xC1), cell(0x40), cell(0x82), cell(0x22), cell(0xE7, 0, true), cell(0xC1, 1)});
    c.rows.push_back({cell(0xE2), cell(0xC5), cell(0xE3)});
    c.cursor_row = 0;
    c.cursor_col = 2;
    const ScreenText t = screen_text(c);
    REQUIRE(t.lines.size() == 2);
    CHECK(t.lines[0] == "A b  \xEF\xBF\xBD");
    CHECK(t.lines[1] == "SET");
    CHECK(t.main_rows == 1);
    CHECK(t.cursor_col == 2);

    int row = -1, col = -1;
    CHECK(screen_find(t, "b", row, col));
    CHECK(row == 0);
    CHECK(col == 2);
    CHECK(screen_find(t, "ET", row, col));
    CHECK(row == 1);
    CHECK(col == 1);
    CHECK_FALSE(screen_find(t, "X", row, col));   // hidden
    CHECK_FALSE(screen_find(t, "", row, col));
}

TEST_CASE("screen text: 3270 display code cells") {
    ScreenCells c;
    c.code = ScreenCells::Code::Display3270;
    c.main_rows = 1;
    // A field attribute, "Ab1", a blank position, an APL/GE cell, "ä".
    c.rows.push_back({cell(0xE0, 0, true), cell(0xA0), cell(0x81), cell(0x21), cell(0x00), cell(0xA0, 1), cell(0x50),
                      cell(0xA1)});
    const ScreenText t = screen_text(c);
    REQUIRE(t.lines.size() == 1);
    CHECK(t.lines[0] == " Ab1 \xEF\xBF\xBD\xC3\xA4" "B");
    int row = -1, col = -1;
    // Columns count cells, not UTF-8 bytes.
    CHECK(screen_find(t, "B", row, col));
    CHECK(col == 7);
}
