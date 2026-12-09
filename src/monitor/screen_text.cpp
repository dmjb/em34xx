// SPDX-License-Identifier: GPL-3.0-or-later
#include "monitor/screen_text.hpp"

#include "ebcdic/codepage.hpp"
#include "tn3270/display_code.hpp"

namespace em34xx {

namespace {

constexpr char32_t kUnknown = 0xFFFD;

char32_t cell_char(const ScreenCells::Cell& cell, ScreenCells::Code code, const ebcdic::CodePage* cp) {
    if (cell.blank) return U' ';
    if (cell.set != 0) return kUnknown;
    if (code == ScreenCells::Code::Display3270) {
        if (cell.code < 0x08) return U' ';   // blank positions
        const char32_t ch = tn3270::display_code_char(cell.code);
        return ch ? ch : kUnknown;
    }
    const char32_t ch = cp->to_unicode(cell.code);
    if (ch < 0x20 || (ch >= 0x7F && ch < 0xA0)) return U' ';   // controls, 5250 attributes
    return ch;
}

} // namespace

ScreenText screen_text(const ScreenCells& cells, const std::string& ccsid) {
    const ebcdic::CodePage* cp = ebcdic::CodePage::find(ccsid);
    if (!cp) cp = ebcdic::CodePage::find("37");
    ScreenText t;
    t.main_rows = cells.main_rows;
    t.cursor_row = cells.cursor_row;
    t.cursor_col = cells.cursor_col;
    for (const auto& row : cells.rows) {
        std::string line;
        for (const ScreenCells::Cell& cell : row) ebcdic::append_utf8(line, cell_char(cell, cells.code, cp));
        t.lines.push_back(std::move(line));
    }
    return t;
}

bool screen_find(const ScreenText& text, const std::string& needle, int& row, int& col) {
    if (needle.empty()) return false;
    for (size_t r = 0; r < text.lines.size(); ++r) {
        const std::string& line = text.lines[r];
        const size_t at = line.find(needle);
        if (at == std::string::npos) continue;
        // Cells before the match: UTF-8 lead bytes.
        int cells = 0;
        for (size_t i = 0; i < at; ++i)
            if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80) ++cells;
        row = int(r);
        col = cells;
        return true;
    }
    return false;
}

} // namespace em34xx
