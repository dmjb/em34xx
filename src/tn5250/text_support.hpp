// SPDX-License-Identifier: GPL-3.0-or-later
// Text support (word processing, "WP mode") structured fields of the 5250
// display data stream: their layouts, checks and the state the controller
// keeps from them.
//
// Written from the IBM 5494 Remote Control Unit Functions Reference
// (SC30-3533-04, "FR"), section 15.27.4 "Text Support Data Streams"
// (Tables 15-51 to 15-67), Table 15-1 (which commands are valid in which
// mode) and Table 13-26 (sense codes). Bits are numbered as FR numbers them:
// bit 0 is the most significant (0x80).
//
// This file parses and checks only. What a structured field does to the
// screen, the keyboard and the reads is the engine's (engine.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace em34xx {
namespace tn5250 {
namespace text {

// Structured field types of class D9 that belong to text support.
enum SfType : uint8_t {
    kAuditWindowTable = 0x30,     // DEFINE AUDIT WINDOW TABLE (Table 15-51)
    kCommandKeyFunction = 0x31,   // DEFINE COMMAND KEY FUNCTION (15-52)
    kReadTextScreen = 0x32,       // READ TEXT SCREEN (15-53 to 15-55)
    kPendingOperations = 0x33,    // DEFINE PENDING OPERATIONS (15-56)
    kTextScreenFormat = 0x34,     // DEFINE TEXT SCREEN FORMAT (15-57)
    kScaleLine = 0x35,            // DEFINE SCALE LINE (15-58)
    kWriteTextScreen = 0x36,      // WRITE TEXT SCREEN (15-59, 15-60)
    kSpecialCharacters = 0x37,    // DEFINE SPECIAL CHARACTERS (15-61)
    kPendingData = 0x38,          // PENDING DATA: inbound only (15-62)
    kOperatorErrorMessages = 0x39,// DEFINE OPERATOR ERROR MESSAGES (15-63)
    kPitchTable = 0x3A,           // DEFINE PITCH TABLE (15-64)
    kFakeDpCommandKeys = 0x3B,    // DEFINE FAKE DP COMMAND KEY FUNCTION (15-65 to 15-67)
};

// Whether a class D9 type is a text support structured field the host may
// send (PENDING DATA is a reply, so it is not).
bool is_outbound_type(uint8_t type);

// The four downloaded tables (audit window, command keys, operator error
// messages, pitch). FR keeps one of each for the whole controller, in a
// primary and a secondary language; the engine keeps them per session.
struct Table {
    uint8_t id = 0xFF;            // FF: as built initially (empty)
    // Entries as sent, each without its length byte.
    std::vector<std::vector<uint8_t>> entries;
};
struct TableSet {
    Table primary, secondary;
};

// DEFINE TEXT SCREEN FORMAT (Table 15-57).
struct ScreenFormat {
    uint8_t ll = 0;               // its length: which optional bytes came
    uint8_t f1 = 0;               // text screen function flags
    uint8_t f2 = 0;               // host flags and release level
    uint16_t body_height = 0;     // rows in the text body; 0 if not sent
    // V2R3 and later: rows of the status and scale lines (0: none). Earlier
    // releases send the text body width here instead, which FR says the 5494
    // ignores; the engine keeps both bytes as sent.
    uint8_t status_row = 0;
    uint8_t scale_row = 0;
    uint8_t line_cmd_size = 0;    // columns in LINE command fields
    uint8_t pitch_col = 0;        // column of the pitch indicator; 0 if not sent
    uint8_t first_line = 0;       // row of the first body line; 0 if not sent

    bool extended_attributes() const { return (f2 & 0x40) != 0; }   // F2 bit 1
    bool clear_screen() const { return (f1 & 0x04) == 0; }          // F1 bit 5
};

// One scale line of DEFINE SCALE LINE (Table 15-58).
struct ScaleLine {
    uint8_t flags = 0;
    uint8_t id = 0;
    struct Mark {
        uint8_t column;
        uint8_t symbol;           // 01 left margin ... 0C pitch
    };
    std::vector<Mark> marks;
};
struct ScaleLines {
    uint8_t rtl_offset = 0;
    uint8_t offset = 0;
    std::vector<ScaleLine> lines;
};

// DEFINE PENDING OPERATIONS (Table 15-56).
struct PendingOperations {
    uint8_t f1 = 0;
    bool has_operation = false;   // the long form (LL 000E) was sent
    uint8_t f2 = 0;               // 80: copy, move or delete pending
    uint8_t displaced[3] = {0, 0, 0};
    uint16_t start_row = 0;
    uint16_t start_col = 0;

    bool insert_mode() const { return (f1 & 0x80) != 0; }
    bool locate_mode() const { return (f1 & 0x40) != 0; }
    bool host_deletes() const { return (f1 & 0x20) != 0; }
    bool reset_sends_aid() const { return (f1 & 0x10) != 0; }   // Error Reset: lock, AID 4E
    bool notify_completion() const { return (f1 & 0x08) != 0; }
    bool host_assisted_locate() const { return (f1 & 0x04) != 0; }
    bool tab_ignores_shift() const { return (f1 & 0x02) != 0; }
    bool insert_key_toggles() const { return (f1 & 0x01) != 0; }
};

// DEFINE FAKE DP COMMAND KEY FUNCTION (Tables 15-65 to 15-67): the command
// keys that post operator error 77 in fake DP mode.
struct FakeDpKeys {
    uint16_t core = 0;            // Cmd u, j, b, w, y, h, s, space: bits 0-7 of the first byte
    uint32_t top_row = 0;         // Cmd 1-24: bits 0-23
};

// One line of WRITE TEXT SCREEN (Table 15-60); READ TEXT SCREEN's reply
// lines have the same layout (Table 15-55).
struct TextLine {
    uint8_t f1 = 0;
    uint8_t f2 = 0;
    uint16_t row = 0;             // 1-based physical row
    uint8_t f3 = 0;
    uint16_t page = 0;            // reserved on WRITE
    uint8_t line_id[3] = {0, 0, 0};
    uint8_t left_margin_offset = 0;
    uint8_t indent_offset = 0;
    uint8_t scale_line_id = 0;
    std::vector<uint8_t> image;   // the line image, control characters included

    bool null_first() const { return (f1 & 0x80) != 0; }        // F1 bit 0
    bool text_protected() const { return (f1 & 0x40) != 0; }    // F1 bit 1
    bool input_inhibited() const { return (f1 & 0x20) != 0; }   // F1 bit 2
    bool modified() const { return (f1 & 0x10) != 0; }          // F1 bit 3
};

// WRITE TEXT SCREEN (Table 15-59).
struct WriteText {
    uint8_t f1 = 0;
    uint8_t f2 = 0;
    uint8_t f3 = 0;
    bool has_home = false;
    uint16_t home_row = 0;
    uint16_t home_col = 0;
    std::vector<TextLine> lines;

    bool lock_first() const { return (f2 & 0x20) != 0; }       // F2 X'20'
    bool cursor_home() const { return (f3 & 0x40) != 0; }      // F3 bit 1
    bool blink_off() const { return (f3 & 0x20) != 0; }        // F3 bit 2
    bool blink_on() const { return (f3 & 0x10) != 0; }         // F3 bit 3
    bool unlock() const { return (f3 & 0x08) != 0; }           // F3 bit 4
    bool alarm() const { return (f3 & 0x04) != 0; }            // F3 bit 5
    bool message_off() const { return (f3 & 0x02) != 0; }      // F3 bit 6
    bool message_on() const { return (f3 & 0x01) != 0; }       // F3 bit 7
};

// DEFINE SPECIAL CHARACTERS (Table 15-61).
struct SpecialCharacters {
    bool has_pair = false;        // LL 0009
    uint8_t symbol_key = 0;       // 01: Required Carrier Return
    uint8_t value = 0;            // 06, 1F or 40 and above
};

// The parsers. Each takes one whole structured field (its LL included) and
// returns 0, or the sense code of the first thing wrong with it
// (FR Table 13-26): 10050110 length, 10050112 parameter, 10050113 minor
// structure length, 10050114 minor structure parameter. Nothing is changed
// when a sense code is returned. The screen size bounds the row and column
// values that depend on it.
struct Screen {
    int rows;
    int cols;
};
// A table command (30, 31, 39, 3A). Its ID says which table it updates; an
// ID equal to that table's present ID discards the rest of the command
// unread, and FF empties both tables.
struct TableUpdate {
    enum class Action : uint8_t { Discard, Replace, ResetBoth } action = Action::Discard;
    bool secondary = false;
    Table table;                  // Replace: the new table, its ID included
};
uint32_t parse_table(const uint8_t* p, size_t ll, const TableSet& current, TableUpdate& out);
void apply_table(TableSet& set, const TableUpdate& u);
uint32_t parse_screen_format(const uint8_t* p, size_t ll, Screen s, ScreenFormat& out);
uint32_t parse_scale_lines(const uint8_t* p, size_t ll, Screen s, ScaleLines& out);
uint32_t parse_pending_operations(const uint8_t* p, size_t ll, Screen s, PendingOperations& out);
uint32_t parse_special_characters(const uint8_t* p, size_t ll, SpecialCharacters& out);
uint32_t parse_fake_dp_keys(const uint8_t* p, size_t ll, FakeDpKeys& out);
uint32_t parse_read_text_screen(const uint8_t* p, size_t ll);
// two_byte_length: the screen was defined with extended attributes
// (DEFINE TEXT SCREEN FORMAT F2 bit 1), so each line's L is 2 bytes.
uint32_t parse_write_text_screen(const uint8_t* p, size_t ll, Screen s, bool two_byte_length, WriteText& out);

} // namespace text
} // namespace tn5250
} // namespace em34xx
