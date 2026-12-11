// SPDX-License-Identifier: GPL-3.0-or-later
// Text support (WP mode) structured fields, against the 5494 Functions
// Reference (SC30-3533-04) section 15.27.4, Tables 15-51 to 15-67, and the
// mode rules of Table 15-1. Page numbers are the manual's.
#include "tn5250_test_util.hpp"

#include <doctest/doctest.h>

#include <algorithm>

using namespace tn5250_test;

namespace {

EngineOptions with_text() {
    EngineOptions o;
    o.text_support = true;
    return o;
}

uint32_t sense_of(const Record& r) {
    REQUIRE(r.flags == kFlagErr);
    REQUIRE(r.data.size() == 4);
    return (uint32_t(r.data[0]) << 24) | (uint32_t(r.data[1]) << 16) | (uint32_t(r.data[2]) << 8) | r.data[3];
}

// One structured field of class D9: LL, D9, type, body.
Bytes sf(uint8_t type, const Bytes& body) {
    const size_t ll = 4 + body.size();
    return cat({{uint8_t(ll >> 8), uint8_t(ll), 0xD9, type}, body});
}

Bytes wsf(std::initializer_list<Bytes> fields) {
    Bytes out{0x04, 0xF3};
    for (const auto& f : fields) out.insert(out.end(), f.begin(), f.end());
    return out;
}

// One WRITE TEXT SCREEN line (1-byte L): F1, F2, row, F3, page, line ID,
// margin and indent offsets, scale line ID, image.
Bytes text_line(uint8_t f1, uint8_t row, const Bytes& image) {
    Bytes body{f1, 0x00, 0x00, row, 0x00, 0x00, 0x00, 0x00, 0x07, row, 0x00, 0x00, 0x01};
    body.insert(body.end(), image.begin(), image.end());
    return cat({{uint8_t(body.size() + 1)}, body});
}

// WRITE TEXT SCREEN: F1 80 (5250 format), F2, F3, home position row 3
// column 1, then the lines.
Bytes write_text(uint8_t f3, std::initializer_list<Bytes> lines, uint8_t f2 = 0x00) {
    Bytes body{0x00, 0x80, f2, f3, 0x00, 0x03, 0x00, 0x01};
    for (const auto& l : lines) body.insert(body.end(), l.begin(), l.end());
    return sf(0x36, body);
}

// DEFINE TEXT SCREEN FORMAT, LL 000E: P, F1, F2 (AS/400, V2R3), a body of
// 14 rows, status line row 1, scale line row 2, no LINE command field, the
// pitch indicator at column 17, the first body line at row 3.
Bytes text_format(uint8_t f1 = 0x00) {
    return sf(0x34, {0x00, f1, 0x89, 0x00, 0x0E, 0x01, 0x02, 0x00, 0x11, 0x03});
}

} // namespace

TEST_CASE("text support off: the text structured fields are refused as unclaimed") {
    Host h;
    h.write(wsf({text_format()}));
    REQUIRE(h.out.size() == 1);
    CHECK(sense_of(h.take()) == 0x10050111);
    CHECK_FALSE(h.e.wp().active);
}

TEST_CASE("FR 15-144: DEFINE TEXT SCREEN FORMAT puts the display in WP mode and clears the screen") {
    Host h(with_text());
    h.write(cat({{0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x05, 0x01}, eb("DP DATA")}));
    REQUIRE(h.row(4) == "DP DATA");
    h.write(wsf({text_format()}));
    CHECK(h.out.empty());
    CHECK(h.e.wp().active);
    CHECK(h.e.wp().format.body_height == 14);
    CHECK(h.e.wp().format.status_row == 1);
    CHECK(h.e.wp().format.scale_row == 2);
    CHECK(h.e.wp().format.pitch_col == 0x11);
    CHECK(h.e.wp().format.first_line == 3);
    CHECK(h.row(4).empty());
    CHECK(h.e.fields().empty());
}

TEST_CASE("FR 15-144 F1 bit 5: DEFINE TEXT SCREEN FORMAT may leave the screen as it is") {
    Host h(with_text());
    h.write(cat({{0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x05, 0x01}, eb("KEPT")}));
    h.write(wsf({text_format(0x04)}));
    CHECK(h.out.empty());
    CHECK(h.e.wp().active);
    CHECK(h.row(4) == "KEPT");
}

TEST_CASE("FR 15-144: DEFINE TEXT SCREEN FORMAT clears an operator error") {
    Host h(with_text());
    h.write(one_field(2, 1, 0x4000, 5));
    CHECK(h.e.key_function(Key::FieldMinus) == KeyResult::Error);
    REQUIRE(h.e.indicators().error != ErrorState::None);
    h.write(wsf({text_format()}));
    CHECK(h.e.indicators().error == ErrorState::None);
}

TEST_CASE("FR Table 15-57: DEFINE TEXT SCREEN FORMAT's length and parameters are checked") {
    Host h(with_text());
    h.write(wsf({sf(0x34, {0x00, 0x00, 0x89, 0x00})}));   // LL 0008: no such length
    CHECK(sense_of(h.take()) == 0x10050110);
    h.write(wsf({sf(0x34, {0x01, 0x00, 0x89})}));         // P not 00
    CHECK(sense_of(h.take()) == 0x10050112);
    h.write(wsf({sf(0x34, {0x00, 0x00, 0x89, 0x00, 0x04})}));   // body of 4 rows: at least 5
    CHECK(sense_of(h.take()) == 0x10050112);
    CHECK_FALSE(h.e.wp().active);
    h.write(wsf({sf(0x34, {0x00, 0x00, 0x89})}));         // LL 0007: flags only
    CHECK(h.out.empty());
    CHECK(h.e.wp().active);
}

TEST_CASE("FR Table 15-1: in WP mode the DP commands are refused with 1005011B") {
    Host h(with_text());
    h.write(wsf({text_format()}));
    REQUIRE(h.e.wp().active);
    h.write({0x04, 0x11, 0x00, 0x08});                    // WRITE TO DISPLAY
    CHECK(sense_of(h.take()) == 0x1005011B);
    h.write({0x04, 0x52, 0x00, 0x00});                    // READ MDT FIELDS
    CHECK(sense_of(h.take()) == 0x1005011B);
    h.write({0x04, 0x72});                                // READ IMMEDIATE
    CHECK(sense_of(h.take()) == 0x1005011B);
    h.write({0x04, 0x23, 0x01, 0x01, 0x05});              // ROLL
    CHECK(sense_of(h.take()) == 0x1005011B);
    // Valid in both modes: Clear Format Table, Write Error Code, Read Screen.
    h.write({0x04, 0x50});
    CHECK(h.out.empty());
    h.write(cat({{0x04, 0x21}, eb("NOTE")}));
    CHECK(h.out.empty());
    h.write({0x04, 0x62});
    REQUIRE(h.out.size() == 1);
    CHECK(h.take().flags == 0);
    CHECK(h.e.wp().active);
}

TEST_CASE("FR Table 15-1 note 3: in WP mode a DP structured field is refused; QUERY is answered") {
    Host h(with_text());
    h.write(wsf({text_format()}));
    h.write(wsf({sf(0x71, {0x00})}));                     // QUERY STATION STATE
    CHECK(sense_of(h.take()) == 0x1005011B);
    h.write(wsf({sf(0x70, {0x00})}));                     // 5250 QUERY: both modes (FR 15-133)
    REQUIRE(h.out.size() == 1);
    CHECK(h.take().flags == 0);
}

TEST_CASE("FR Table 15-1 note 2: in DP mode a WP structured field is refused with 1005011C") {
    Host h(with_text());
    h.write(wsf({sf(0x35, {0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x01})}));   // DEFINE SCALE LINE
    CHECK(sense_of(h.take()) == 0x1005011C);
    h.write(wsf({sf(0x33, {0x00, 0x80, 0x00})}));         // DEFINE PENDING OPERATIONS
    CHECK(sense_of(h.take()) == 0x1005011C);
    // PENDING DATA is a reply: from the host it is not a valid type.
    h.write(wsf({sf(0x38, Bytes(12, 0x00))}));
    CHECK(sense_of(h.take()) == 0x10050111);
}

TEST_CASE("FR 15-144: the WP commands after DEFINE TEXT SCREEN FORMAT in the same WSF are valid") {
    Host h(with_text());
    h.write(wsf({text_format(),
                 sf(0x35, {0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x01, 0x05, 0x01, 0x46, 0x02}),
                 sf(0x33, {0x00, 0x80, 0x00})}));
    CHECK(h.out.empty());
    REQUIRE(h.e.wp().active);
    REQUIRE(h.e.wp().scale.lines.size() == 1);
    CHECK(h.e.wp().scale.lines[0].id == 0x01);
    REQUIRE(h.e.wp().scale.lines[0].marks.size() == 2);
    CHECK(h.e.wp().scale.lines[0].marks[0].column == 0x05);
    CHECK(h.e.wp().scale.lines[0].marks[0].symbol == 0x01);   // left margin
    CHECK(h.e.wp().scale.lines[0].marks[1].symbol == 0x02);   // right margin
    CHECK(h.e.wp().pending.insert_mode());
}

TEST_CASE("a WSF with one bad text structured field changes nothing") {
    Host h(with_text());
    // The scale line's L is even: a location without its function.
    h.write(wsf({text_format(), sf(0x35, {0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x01, 0x05})}));
    CHECK(sense_of(h.take()) == 0x10050113);
    CHECK_FALSE(h.e.wp().active);
}

TEST_CASE("FR Table 15-58: a reserved scale line symbol is refused") {
    Host h(with_text());
    h.write(wsf({text_format(), sf(0x35, {0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x01, 0x05, 0x0D})}));
    CHECK(sense_of(h.take()) == 0x10050114);
}

TEST_CASE("FR Tables 15-52: command key table, ID rules") {
    Host h(with_text());
    // Primary table, ID 01: Cmd 3 -> locate, Home -> general prompt with text.
    h.write(wsf({sf(0x31, cat({{0x01, 0x03, 0x03, 0x02, 0x06, 0xFF, 0x01}, eb("ABC")}))}));
    CHECK(h.out.empty());
    const auto& keys = h.e.wp_tables().command_keys;
    CHECK(keys.primary.id == 0x01);
    REQUIRE(keys.primary.entries.size() == 2);
    CHECK(keys.primary.entries[0] == Bytes{0x03, 0x02});
    CHECK(keys.primary.entries[1] == cat({{0xFF, 0x01}, eb("ABC")}));
    // The same ID again: the rest of the command is discarded, unread.
    h.write(wsf({sf(0x31, {0x01, 0x03, 0x05, 0x09})}));
    CHECK(h.out.empty());
    CHECK(h.e.wp_tables().command_keys.primary.entries.size() == 2);
    // A secondary table (80-FE) leaves the primary alone.
    h.write(wsf({sf(0x31, {0x80, 0x03, 0x01, 0x05})}));
    CHECK(h.e.wp_tables().command_keys.primary.id == 0x01);
    CHECK(h.e.wp_tables().command_keys.secondary.id == 0x80);
    // FF empties both.
    h.write(wsf({sf(0x31, {0xFF})}));
    CHECK(h.e.wp_tables().command_keys.primary.entries.empty());
    CHECK(h.e.wp_tables().command_keys.secondary.entries.empty());
    CHECK(h.e.wp_tables().command_keys.primary.id == 0xFF);
    // A function code past 07, and a key code FR does not list, are refused.
    h.write(wsf({sf(0x31, {0x02, 0x03, 0x01, 0x08})}));
    CHECK(sense_of(h.take()) == 0x10050114);
    h.write(wsf({sf(0x31, {0x02, 0x03, 0x19, 0x01})}));
    CHECK(sense_of(h.take()) == 0x10050114);
    CHECK(h.e.wp_tables().command_keys.primary.id == 0xFF);
}

TEST_CASE("FR Tables 15-51, 15-63, 15-64: entry lengths of the audit window, message and pitch tables") {
    Host h(with_text());
    h.write(wsf({sf(0x30, cat({{0x01, 0x05, 0x5B}, eb("XYZ")}))}));          // audit window
    h.write(wsf({sf(0x39, cat({{0x01, 0x07, 0x00, 0x77}, eb("NOPE")}))}));   // message for error 0077
    h.write(wsf({sf(0x3A, cat({{0x01, 0x05}, eb("10  ")}))}));               // pitch
    CHECK(h.out.empty());
    CHECK(h.e.wp_tables().audit_window.primary.entries.size() == 1);
    CHECK(h.e.wp_tables().error_messages.primary.entries.size() == 1);
    CHECK(h.e.wp_tables().pitch.primary.entries.size() == 1);
    h.write(wsf({sf(0x30, {0x02, 0x17, 0x5B})}));          // L past 16
    CHECK(sense_of(h.take()) == 0x10050113);
    h.write(wsf({sf(0x3A, {0x02, 0x04, 0x00, 0x00, 0x00})}));   // a pitch entry is L + 4 bytes
    CHECK(sense_of(h.take()) == 0x10050113);
    h.write(wsf({sf(0x39, {0x02, 0x09, 0x00})}));          // entry runs past the field
    CHECK(sense_of(h.take()) == 0x10050113);
}

TEST_CASE("FR Table 15-61: DEFINE SPECIAL CHARACTERS") {
    Host h(with_text());
    h.write(wsf({text_format(), sf(0x37, {0x00, 0x00, 0x00, 0x01, 0x1F})}));
    CHECK(h.out.empty());
    CHECK(h.e.wp().special.has_pair);
    CHECK(h.e.wp().special.value == 0x1F);
    h.write(wsf({sf(0x37, {0x00, 0x00, 0x00, 0x01, 0x20})}));   // 06, 1F or 40 and above
    CHECK(sense_of(h.take()) == 0x10050112);
    h.write(wsf({sf(0x37, {0x00, 0x00, 0x00, 0x02, 0x40})}));   // only key 01 is defined
    CHECK(sense_of(h.take()) == 0x10050112);
}

TEST_CASE("FR Tables 15-65 to 15-67: DEFINE FAKE DP COMMAND KEY FUNCTION") {
    Host h(with_text());
    h.write(wsf({text_format(),
                 sf(0x3B, {0x00, 0x00, 0x00, 0x04, 0x80, 0xC0, 0x00, 0x06, 0x40, 0x80, 0x00, 0x01, 0xFF})}));
    CHECK(h.out.empty());
    CHECK(h.e.wp().fake_dp.core == 0xC000);          // Cmd u, Cmd j
    CHECK(h.e.wp().fake_dp.top_row == 0x80000100);   // Cmd 1, Cmd 24; reserved bits dropped
    h.write(wsf({sf(0x3B, {0x00, 0x00, 0x00, 0x04, 0x20, 0x00, 0x00})}));
    CHECK(sense_of(h.take()) == 0x10050114);
    h.write(wsf({sf(0x3B, {0x00, 0x00, 0x00, 0x05, 0x80, 0x00, 0x00, 0x00})}));
    CHECK(sense_of(h.take()) == 0x10050113);
}

TEST_CASE("CLEAR UNIT takes the display out of WP mode; the tables stay") {
    Host h(with_text());
    h.write(wsf({text_format(), sf(0x31, {0x01, 0x03, 0x03, 0x02})}));
    REQUIRE(h.e.wp().active);
    h.write({0x04, 0x40});
    CHECK_FALSE(h.e.wp().active);
    CHECK(h.e.wp_tables().command_keys.primary.id == 0x01);
    h.write({0x04, 0x11, 0x00, 0x08});
    CHECK(h.out.empty());
}

TEST_CASE("Save Screen and Restore Screen keep WP mode and its definitions") {
    Host h(with_text());
    h.write(wsf({text_format(),
                 sf(0x35, {0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x01, 0x05, 0x01}),
                 sf(0x33, {0x00, 0x80, 0x00}),
                 sf(0x37, {0x00, 0x00, 0x00, 0x01, 0x1F})}));
    h.write({0x04, 0x02});
    REQUIRE(h.out.size() == 1);
    const Bytes image = h.take().data;
    h.write({0x04, 0x40});
    REQUIRE_FALSE(h.e.wp().active);
    h.write(image);
    CHECK(h.out.empty());
    CHECK(h.e.wp().active);
    CHECK(h.e.wp().format.body_height == 14);
    REQUIRE(h.e.wp().scale.lines.size() == 1);
    CHECK(h.e.wp().scale.lines[0].marks[0].column == 0x05);
    CHECK(h.e.wp().pending.insert_mode());
    CHECK(h.e.wp().special.value == 0x1F);
}

TEST_CASE("FR 15-147: WRITE TEXT SCREEN writes its lines, and F3 homes the cursor and unlocks") {
    Host h(with_text());
    h.write(wsf({text_format(),
                 write_text(0x48, {text_line(0x80, 1, eb("STATUS")), text_line(0x80, 3, eb("Body text"))})}));
    CHECK(h.out.empty());
    CHECK(h.row(0) == "STATUS");
    CHECK(h.row(2) == "Body text");
    CHECK(h.e.cursor_row() == 2);
    CHECK(h.e.cursor_col() == 0);
    CHECK_FALSE(h.e.indicators().keyboard_locked);
}

TEST_CASE("FR Table 15-60: a WRITE TEXT SCREEN line is checked") {
    Host h(with_text());
    h.write(wsf({text_format()}));
    h.write(wsf({write_text(0x00, {text_line(0x80, 30, eb("X"))})}));   // row past the screen
    CHECK(sense_of(h.take()) == 0x10050114);
    h.write(wsf({write_text(0x00, {Bytes{0x05, 0x80, 0x00, 0x00, 0x01}})}));   // L shorter than a line's fixed part
    CHECK(sense_of(h.take()) == 0x10050113);
    h.write(wsf({sf(0x36, {0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01})}));   // F1 bit 0 off: 3270 format
    CHECK(sense_of(h.take()) == 0x10050112);
}

TEST_CASE("FR 15-142: READ TEXT SCREEN waits for an AID and returns the modified lines") {
    Host h(with_text());
    h.write(wsf({text_format(), write_text(0x48, {text_line(0x80, 3, eb("abc")), text_line(0x80, 4, eb("def"))}),
                 sf(0x32, {0x00, 0x80, 0x00, 0x00})}));
    REQUIRE(h.out.empty());
    h.type("X");   // over the 'a' of row 3
    CHECK(h.row(2) == "Xbc");
    CHECK(h.e.key_aid(Aid::Enter) == KeyResult::Accepted);
    REQUIRE(h.out.size() == 1);
    const Record r = h.take();
    CHECK(r.opcode == kOpPutGet);
    // Cursor 3,2, AID F1, then the READ TEXT SCREEN reply: F1 C0, FF 0000,
    // home 0003 0001, and one line: row 3, F1 with bits 3 and 4 set.
    const Bytes line = cat({{0x11, 0x98, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x07, 0x03, 0x00, 0x00, 0x01},
                            eb("Xbc")});
    const Bytes sfr = cat({{0x00, uint8_t(12 + line.size()), 0xD9, 0x32, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x03, 0x00, 0x01},
                           line});
    CHECK(r.data == cat({{0x03, 0x02, 0xF1}, sfr}));
    CHECK(h.e.indicators().keyboard_locked);
}

TEST_CASE("FR 15-150: with pending operations defined, READ TEXT SCREEN adds PENDING DATA") {
    Host h(with_text());
    h.write(wsf({text_format(), sf(0x33, {0x00, 0x00, 0x00}), write_text(0x48, {text_line(0x80, 3, eb("abc"))}),
                 sf(0x32, {0x00, 0x80, 0x00, 0x00})}));
    h.e.key_function(Key::Insert);
    h.type("Z");
    h.e.key_aid(Aid::Enter);
    REQUIRE(h.out.size() == 1);
    const Bytes d = h.take().data;
    CHECK(d[8] == 0xD0);   // reply F1: line format, structured field, pending data follows
    REQUIRE(d.size() >= 16);
    const Bytes pending(d.end() - 16, d.end());
    CHECK(pending == Bytes{0x00, 0x10, 0xD9, 0x38, 0x00, 0x80, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0});
}

TEST_CASE("typing in WP mode: only on a line the host wrote and did not protect") {
    Host h(with_text());
    h.write(wsf({text_format(), write_text(0x48, {text_line(0x80, 3, eb("abc")), text_line(0xC0, 4, eb("locked"))})}));
    h.type("Q");
    CHECK(h.row(2) == "Qbc");
    h.e.key_function(Key::CursorDown);
    h.e.key_function(Key::CursorLeft);
    CHECK(h.e.key_data(eb("Q")[0]) == KeyResult::Error);   // F1 bit 1: text on this line may not change
    CHECK(h.row(3) == "locked");
}

TEST_CASE("text support on: the Query Reply claims text symbols and single language Office Editor/Text support") {
    Host h(with_text());
    h.write(wsf({sf(0x70, {0x00})}));
    const Bytes q = h.take().data;
    // The capabilities start 49 bytes in (cursor, AID, LL, D9 70 80, 41 more): byte 2.
    REQUIRE(q.size() > 51);
    CHECK(q[51] == 0x88);
    Host off;
    off.write(wsf({sf(0x70, {0x00})}));
    CHECK(off.take().data[51] == 0x00);
}

// Laid out as an OfficeVision/400 edit screen is (observed in a capture of
// the host; the bytes here are made up): the text lines start with a normal
// attribute in column 1 and carry bold and underline as inline attributes;
// DEFINE PENDING OPERATIONS turns insert mode on; a short WRITE TEXT SCREEN
// with no lines comes last, gives the home position at the start of the
// text and unlocks the keyboard without F3 bit 1.
Bytes editor_screen() {
    Bytes line = cat({{0x20}, eb("One "), {0x24}, eb("word"), {0x20}, eb(" end.")});
    line.resize(80, 0x00);
    return wsf({text_format(),
                write_text(0x10, {text_line(0x20, 1, cat({{0x20}, eb("DOC")})), text_line(0x00, 3, line)}, 0x20),
                sf(0x33, {0x00, 0xA7, 0x00}),
                sf(0x36, {0x00, 0x80, 0x20, 0x18, 0x00, 0x03, 0x00, 0x02})});
}

TEST_CASE("an editor screen: the unlock puts the cursor at the home position, insert mode is on") {
    Host h(with_text());
    h.write(editor_screen());
    REQUIRE(h.out.empty());
    CHECK(h.e.cursor_row() == 2);
    CHECK(h.e.cursor_col() == 1);
    CHECK_FALSE(h.e.indicators().keyboard_locked);
    CHECK(h.e.indicators().insert_mode);
    h.type("X");
    // Inserted before "One", with the underline attribute pushed along.
    CHECK(h.row(2) == " XOne  word  end.");
    CHECK(h.e.cell(2, 6).ch == 0x24);
}

TEST_CASE("an editor screen: typing over an attribute is refused") {
    Host h(with_text());
    h.write(editor_screen());
    h.e.key_function(Key::CursorLeft);   // column 1: the line's leading attribute
    CHECK(h.e.key_data(eb("X")[0]) == KeyResult::Error);
    CHECK(h.e.cell(2, 0).ch == 0x20);
}

namespace {
// DEFINE SCALE LINE: no RTL offset or offset, then each scale line as
// {F, ID, location, symbol, ...}.
Bytes scale_lines(std::initializer_list<Bytes> lines) {
    Bytes body{0x00, 0x00, 0x00, 0x00};
    for (const auto& l : lines) {
        body.push_back(uint8_t(l.size() + 1));
        body.insert(body.end(), l.begin(), l.end());
    }
    return sf(0x35, body);
}
} // namespace

TEST_CASE("the scale line is drawn on the format's scale row") {
    Host h(with_text());
    h.write(wsf({text_format(), scale_lines({{0x00, 0x01, 2, 0x01, 5, 0x0C, 7, 0x03, 10, 0x0A, 12, 0x05, 20, 0x02}})}));
    REQUIRE(h.out.empty());
    CHECK(h.e.cell(1, 0).ch == 0x20);
    CHECK(h.row(1).substr(0, 21) == " <..P.T..v.C.......>.");
    CHECK(h.row(1).size() == 80);
    CHECK(h.row(0).empty());
}

TEST_CASE("the scale line: F bits 0 and 1 hide the margins; other symbols as sent") {
    Host h(with_text());
    h.write(wsf({text_format(), scale_lines({{0xC0, 0x01, 2, 0x01, 3, 0x04, 4, 0x06, 5, 0x07, 6, 0x08,
                                              7, 0x09, 8, 0x0B, 20, 0x02}})}));
    CHECK(h.row(1).substr(0, 20) == " .RD,:-|............");
}

TEST_CASE("the scale line follows the scale line ID of the text line at the cursor") {
    Host h(with_text());
    Bytes other = text_line(0x00, 4, eb("Two"));
    other[13] = 0x02;   // scale line ID 2
    h.write(wsf({text_format(),
                 scale_lines({{0x00, 0x01, 2, 0x01}, {0x00, 0x02, 4, 0x01}}),
                 write_text(0x08, {text_line(0x00, 3, eb("One")), other})}));
    REQUIRE(h.out.empty());
    CHECK(h.row(1).substr(0, 5) == " <...");
    h.e.key_function(Key::CursorDown);
    CHECK(h.row(1).substr(0, 5) == " ..<.");
    h.e.key_function(Key::CursorUp);
    CHECK(h.row(1).substr(0, 5) == " <...");
}

TEST_CASE("no scale row, no scale line") {
    Host h(with_text());
    h.write(wsf({sf(0x34, {0x00, 0x00, 0x89}), scale_lines({{0x00, 0x01, 2, 0x01}})}));
    REQUIRE(h.out.empty());
    for (int r = 0; r < 24; ++r) CHECK(h.row(r).empty());
}

TEST_CASE("text assist symbols are shown in WP mode, not in DP mode") {
    Host h(with_text());
    CHECK_FALSE(h.e.indicators().text_symbols);
    h.write(wsf({text_format()}));
    CHECK(h.e.indicators().text_symbols);
    h.write({0x04, 0x40});   // Clear Unit leaves WP mode
    CHECK_FALSE(h.e.indicators().text_symbols);
}

namespace {
// A command key table entry: L, key, function, prompt text.
Bytes key_entry(uint8_t key, uint8_t fn, const std::string& text) {
    return cat({{uint8_t(3 + text.size()), key, fn}, eb(text)});
}
Bytes command_keys(std::initializer_list<Bytes> entries) {
    Bytes body{0x00};
    for (const auto& e : entries) body.insert(body.end(), e.begin(), e.end());
    return sf(0x31, body);
}
// An editor screen with a command key table: format (body rows 3-16, so the
// prompt line is row 17), one text line, READ TEXT SCREEN outstanding.
Host editor(uint8_t pending_f1 = 0x00, const Bytes& text = eb("abc def")) {
    Host h(with_text());
    h.write(wsf({command_keys({key_entry(0x05, 0x01, "Goto?"), key_entry(0x01, 0x02, "Find?"),
                               key_entry(0x03, 0x03, "Copy?"), key_entry(0x02, 0x04, "Move?"),
                               key_entry(0xFE, 0x05, "Delete?"),
                               key_entry(0xFB, 0x01, "Symbol?"), key_entry(0xFD, 0x07, "Note")}),
                 sf(0x39, cat({{0x00, 0x0B, 0x00, 0x71}, eb("No CMD!!")})),
                 text_format(), sf(0x33, {0x00, pending_f1, 0x00}),
                 write_text(0x48, {text_line(0x80, 3, text)}), sf(0x32, {0x00, 0x80, 0x00, 0x00})}));
    REQUIRE(h.out.empty());
    return h;
}
Bytes pending_of(const Bytes& d) { return Bytes(d.end() - 16, d.end()); }
} // namespace

TEST_CASE("Cmd + a letter in WP mode types the text code; outside WP mode it is the letter") {
    Host dp;
    dp.write({0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x02, 0x01, 0x1D, 0x40, 0x00, 0x24, 0x00, 0x05});
    dp.e.key_command(eb("u")[0]);
    CHECK(dp.e.cell(1, 1).ch == eb("u")[0]);
    Host h = editor();
    CHECK(h.e.key_command(eb("u")[0]) == KeyResult::Accepted);
    CHECK(h.e.cell(2, 0).ch == 0x24);
    h.e.key_command(eb("J")[0]);
    h.e.key_command(0x40);
    CHECK(h.e.cell(2, 1).ch == 0x20);
    CHECK(h.e.cell(2, 2).ch == 0x41);
}

TEST_CASE("Cmd + a letter with no function: error 0071, shown with the host's message") {
    Host h = editor();
    CHECK(h.e.key_command(eb("q")[0]) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == 0x0071);
    CHECK(h.row(23) == "No CMD!!");
    h.e.key_function(Key::Help);
    const Record r = h.take();
    CHECK(r.flags == kFlagHlp);
    CHECK(r.data == Bytes{0x00, 0x71});
}

TEST_CASE("a general prompt: the text on the prompt line, the answer after it, Enter sends both") {
    Host h = editor();
    CHECK(h.e.key_aid(Aid(0x35)) == KeyResult::Accepted);   // F5
    REQUIRE(h.out.empty());
    CHECK(h.row(16) == "Goto?");
    CHECK(h.e.cursor_row() == 16);
    CHECK(h.e.cursor_col() == 5);
    h.type("12");
    CHECK(h.row(16) == "Goto?12");
    h.e.key_aid(Aid::Enter);
    REQUIRE(h.out.size() == 1);
    const Bytes d = h.take().data;
    CHECK(d[0] == 3);   // the cursor where it was in the text
    CHECK(d[1] == 1);
    CHECK(d[2] == 0x35);   // the AID of the key that started the prompt
    const Bytes prompt_line = cat({{0x15, 0x18, 0x00, 0x00, 0x11}, Bytes(9, 0x00), eb("Goto?12")});
    CHECK(std::search(d.begin(), d.end(), prompt_line.begin(), prompt_line.end()) != d.end());
    CHECK(pending_of(d) == Bytes{0x00, 0x10, 0xD9, 0x38, 0x00, 0x01, 0x00, 0, 0, 0, 0x00, 0x03, 0x00, 0x01, 0x00, 0x35});
    CHECK(h.row(16).empty());   // the prompt line as it was
}

TEST_CASE("a prompt: Reset cancels it; other AID keys are refused, a character not on the screen is not found") {
    Host h = editor();
    h.e.key_aid(Aid(0x33));   // F3: copy
    CHECK(h.row(16) == "Copy?");
    CHECK(h.e.key_aid(Aid(0x36)) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == 0x0074);
    h.e.key_function(Key::Reset);   // the error
    h.type("x");
    CHECK(h.e.indicators().error_code == 0x0075);
    CHECK(h.row(16) == "Copy?");
    h.e.key_function(Key::Reset);
    CHECK(h.e.key_function(Key::Reset) == KeyResult::Accepted);   // the prompt
    CHECK(h.row(16).empty());
    CHECK(h.out.empty());
}

TEST_CASE("copy and delete: the start position goes back in PENDING DATA") {
    Host h = editor();
    h.e.key_function(Key::CursorRight);   // 3,2
    h.e.key_aid(Aid(0x33));
    h.e.key_function(Key::CursorRight);
    h.e.key_function(Key::CursorRight);
    h.e.key_aid(Aid::Enter);
    REQUIRE(h.out.size() == 1);
    const Bytes d = h.take().data;
    CHECK(d[0] == 3);
    CHECK(d[1] == 4);
    CHECK(d[2] == 0x31);   // a copy replies with F1 whatever started it
    CHECK(pending_of(d) == Bytes{0x00, 0x10, 0xD9, 0x38, 0x00, 0x04, 0x00, 0, 0, 0, 0x00, 0x03, 0x00, 0x02, 0x00, 0x33});

    Host del = editor();
    del.e.key_function(Key::Delete);
    CHECK(del.row(16) == "Delete?");
    del.e.key_aid(Aid::Enter);
    const Bytes dd = del.take().data;
    CHECK(dd[2] == 0xF1);   // a delete replies with Enter
    CHECK(pending_of(dd)[5] == 0x08);
}

TEST_CASE("locate: the cursor moves to the character on the screen; the host is asked only when it is not there") {
    for (uint8_t assisted : {uint8_t(0x00), uint8_t(0x04)}) {
        Host h = editor(assisted);
        h.e.key_aid(Aid(0x31));   // F1: locate
        CHECK(h.row(16) == "Find?");
        h.type("d");
        CHECK(h.out.empty());
        CHECK(h.e.cursor_col() == 4);
        CHECK(h.row(16).empty());
    }
    Host host = editor(0x04);
    host.e.key_aid(Aid(0x31));
    host.type("z");
    REQUIRE(host.out.size() == 1);
    const Bytes d = host.take().data;
    CHECK(d[2] == 0xF1);   // a locate replies with Enter
    CHECK(pending_of(d) == Bytes{0x00, 0x10, 0xD9, 0x38, 0x00, 0x40, 0x00, 0, 0, 0, 0x00, 0x03, 0x00, 0x01, eb("z")[0], 0x31});

    Host local = editor();
    local.e.key_aid(Aid(0x31));
    local.type("z");
    CHECK(local.out.empty());
    CHECK(local.e.indicators().error_code == 0x0075);
}

TEST_CASE("locate during a copy moves the end of the block; the copy prompt stays") {
    Host h = editor();
    h.e.key_aid(Aid(0x33));   // copy
    CHECK(h.e.key_aid(Aid(0x31)) == KeyResult::Accepted);
    h.type("e");
    CHECK(h.e.cursor_col() == 5);
    CHECK(h.row(16) == "Copy?");
    h.e.key_aid(Aid::Enter);
    REQUIRE(h.out.size() == 1);
    CHECK(h.take().data[1] == 6);   // the cursor on the block's end
}

TEST_CASE("a command key with no table entry sends its AID; Cmd A and a message entry") {
    Host h = editor();
    h.e.key_command(eb("a")[0]);
    CHECK(h.row(16) == "Symbol?");
    h.e.key_function(Key::Reset);
    h.e.key_aid(Aid(0x3C));   // F12: no entry
    REQUIRE(h.out.size() == 1);
    CHECK(h.take().data[2] == 0x3C);
}

TEST_CASE("fake DP mode: the host's core and top row bits make Cmd keys error 0077") {
    Host h(with_text());
    h.write(wsf({sf(0x34, {0x00, 0x08, 0x89, 0x00, 0x0E, 0x01, 0x02, 0x00, 0x11, 0x03}),
                 sf(0x3B, {0x00, 0x00, 0x00, 0x04, 0x80, 0x80, 0x00, 0x06, 0x40, 0x20, 0x00, 0x00, 0x00}),
                 write_text(0x48, {text_line(0x80, 3, eb("abc"))})}));
    REQUIRE(h.out.empty());
    CHECK(h.e.key_command(eb("u")[0]) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == 0x0077);
    h.e.key_function(Key::Reset);
    CHECK(h.e.key_command(eb("b")[0]) == KeyResult::Accepted);
    CHECK(h.e.key_aid(Aid(0x33)) == KeyResult::Error);   // top row bit 2: F3
    CHECK(h.e.indicators().error_code == 0x0077);
}

namespace {
// Text lines as OfficeVision/400 writes them (attribute in column 1), with a
// scale line putting the margins at columns 2 and 10: nine typing columns.
Bytes narrow_line(uint8_t row, const Bytes& text) {
    Bytes image = cat({{0x20}, text});
    image.resize(10, 0x00);
    image.push_back(0x20);
    return text_line(0x00, row, image);
}
Host narrow(std::initializer_list<Bytes> lines) {
    Host h(with_text());
    std::vector<Bytes> ls(lines);
    Bytes body{0x00, 0x80, 0x00, 0x08, 0x00, 0x03, 0x00, 0x02};
    for (size_t k = 0; k < ls.size(); ++k) {
        const Bytes l = narrow_line(uint8_t(3 + k), ls[k]);
        body.insert(body.end(), l.begin(), l.end());
    }
    h.write(wsf({text_format(), scale_lines({{0x00, 0x01, 2, 0x01, 10, 0x02}}), sf(0x36, body)}));
    REQUIRE(h.out.empty());
    return h;
}
std::string text_of(const Host& h, int row) {   // columns 2-10
    std::string s;
    for (int c = 1; c <= 9; ++c) {
        const uint8_t b = h.e.cell(row, c).ch;
        const char32_t u = b >= 0x40 ? em34xx::ebcdic::CodePage::find("37")->to_unicode(b) : U'?';
        s += b == 0x00 ? '_' : b == 0x03 ? '#' : b == 0x06 ? '%' : u < 0x80 ? char(u) : '?';
    }
    return s;
}
} // namespace

TEST_CASE("word spill: a word typed into the last column moves to the next line") {
    Host h = narrow({eb("ab cdefg"), {}});
    for (int k = 0; k < 8; ++k) h.e.key_function(Key::CursorRight);   // column 10, the last
    h.type("h");   // replace mode
    CHECK(text_of(h, 2) == "ab ______");
    CHECK(text_of(h, 3) == "cdefgh___");
    CHECK(h.e.cursor_row() == 3);
    CHECK(h.e.cursor_col() == 7);
    h.type("i");
    CHECK(text_of(h, 3) == "cdefghi__");
}

TEST_CASE("word spill: a blank in the last column moves only the cursor; a word the width of the line stays") {
    Host h = narrow({eb("abcdefgh"), {}});
    for (int k = 0; k < 8; ++k) h.e.key_function(Key::CursorRight);
    h.type("i");
    CHECK(text_of(h, 2) == "abcdefghi");
    CHECK(text_of(h, 3) == "_________");
    CHECK(h.e.cursor_row() == 3);
    CHECK(h.e.cursor_col() == 1);
}

TEST_CASE("word spill in insert mode: the last word goes ahead of the next line's text, and on") {
    Host h = narrow({eb("aa bb cc"), eb("dd ee ff"), {}});
    h.e.key_function(Key::Insert);
    h.type("yy");   // "yyaa bb cc": "cc" spills, pushing "ff" on
    CHECK(text_of(h, 2) == "yyaa bb _");
    CHECK(text_of(h, 3) == "cc dd ee ");
    CHECK(text_of(h, 4) == "ff_______");
    CHECK(h.e.cursor_row() == 2);
    CHECK(h.e.cursor_col() == 3);
}

TEST_CASE("word spill: a paragraph end may not be pushed into text; error 0070, nothing changes") {
    Host h = narrow({cat({eb("aa bb cc"), {0x03}}), eb("dd")});
    h.e.key_function(Key::Insert);
    CHECK(h.e.key_data(eb("x")[0]) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == 0x0070);
    CHECK(text_of(h, 2) == "aa bb cc#");
    CHECK(text_of(h, 3) == "dd_______");
}

TEST_CASE("Field Exit: a required carrier return; insert mode splits the line, replace mode ends it only after the text") {
    // SC41-9617-02 3-11: Field Exit inserts a Required Carrier Return (06).
    Host h = narrow({eb("ab cd"), {}, {}});
    h.e.key_function(Key::CursorRight);
    h.e.key_function(Key::CursorRight);
    h.e.key_function(Key::Insert);
    h.e.key_function(Key::FieldExit);
    CHECK(text_of(h, 2) == "ab%______");
    CHECK(text_of(h, 3) == " cd______");
    CHECK(h.e.cursor_row() == 3);
    CHECK(h.e.cursor_col() == 1);

    Host r = narrow({eb("ab"), eb("cd")});
    r.e.key_function(Key::FieldExit);   // within the text: only moves
    CHECK(text_of(r, 2) == "ab_______");
    CHECK(r.e.cursor_row() == 3);
    r.e.key_function(Key::CursorRight);
    r.e.key_function(Key::CursorRight);
    r.e.key_function(Key::FieldExit);   // after the text: ends the line
    CHECK(text_of(r, 3) == "cd%______");
}

TEST_CASE("New Line moves the cursor to the next line's typing area and types nothing") {
    Host h = narrow({eb("ab cd"), eb("ef"), {}});
    h.e.key_function(Key::Insert);
    h.e.key_function(Key::CursorRight);
    h.e.key_function(Key::NewLine);
    CHECK(text_of(h, 2) == "ab cd____");
    CHECK(text_of(h, 3) == "ef_______");
    CHECK(h.e.cursor_row() == 3);
    CHECK(h.e.cursor_col() == 1);
    CHECK(h.out.empty());
}

TEST_CASE("typing over an instruction or format change is error 0073") {
    Host h = narrow({cat({{0x1C}, eb("ab")})});
    CHECK(h.e.key_data(eb("x")[0]) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == 0x0073);
}

TEST_CASE("DEFINE PENDING OPERATIONS: the short form takes F2 80 (observed after a locate)") {
    Host h(with_text());
    h.write(wsf({text_format(), sf(0x33, {0x00, 0xF7, 0x80})}));
    CHECK(h.out.empty());
    CHECK(h.e.wp().pending.f2 == 0x80);
}

TEST_CASE("Error Reset leaves insert mode on when the host says only the Insert key toggles it") {
    Host h = editor(0x81);   // insert on, toggled by the Insert key
    CHECK(h.e.indicators().insert_mode);
    h.e.key_function(Key::Reset);
    CHECK(h.e.indicators().insert_mode);
    h.e.key_command(eb("q")[0]);   // an error keeps it too
    CHECK(h.e.indicators().insert_mode);
    h.e.key_function(Key::Reset);
    CHECK(h.e.indicators().insert_mode);
    Host r = editor(0x80);   // insert on, Error Reset ends it
    r.e.key_function(Key::Reset);
    CHECK_FALSE(r.e.indicators().insert_mode);
}

TEST_CASE("carrier return in insert mode before text that ends a paragraph, with text below: error 0070") {
    Host h = narrow({cat({eb("ab cd"), {0x06}}), eb("next")});
    h.e.key_function(Key::Insert);
    h.e.key_function(Key::CursorRight);
    h.e.key_function(Key::CursorRight);
    CHECK(h.e.key_function(Key::FieldExit) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == 0x0070);
    CHECK(h.row(23) == " 0070");   // after the reverse-image attribute
}

TEST_CASE("FR 15-144: with DEFINE PENDING OPERATIONS F1 bit 3, Error Reset sends AID 4E") {
    Host h = editor(0x10);
    h.e.key_aid(Aid(0x33));        // copy: Reset cancels the prompt, nothing is sent
    h.e.key_function(Key::Reset);
    CHECK(h.out.empty());
    h.e.key_command(eb("q")[0]);   // an error: Reset only clears it
    h.e.key_function(Key::Reset);
    CHECK(h.out.empty());
    CHECK(h.e.key_function(Key::Reset) == KeyResult::Accepted);
    REQUIRE(h.out.size() == 1);
    CHECK(h.take().data[2] == 0x4E);
    CHECK(h.e.indicators().keyboard_locked);
    Host plain = editor();
    plain.e.key_function(Key::Reset);
    CHECK(plain.out.empty());
}

TEST_CASE("WRITE TEXT SCREEN: lines with the other length width are taken when they parse exactly") {
    Host h(with_text());
    // 1-byte lengths defined; the host sends one line with a 2-byte L
    // (observed from an OfficeVision/400 host's error status).
    const Bytes body = cat({{0x00, 0x05}, {0x00, 0x00}, {0x00, 0x03}, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, eb("abc")});
    h.write(wsf({text_format(), sf(0x36, cat({{0x00, 0x80, 0x00, 0x00, 0x00, 0x03, 0x00, 0x01},
                                               {0x00, uint8_t(body.size())}, Bytes(body.begin() + 2, body.end())}))}));
    CHECK(h.out.empty());
    CHECK(h.row(2) == "abc");
}

TEST_CASE("move: the reply carries F2, PENDING DATA F1 bit 6 and the start location") {
    Host h = editor();
    h.e.key_aid(Aid(0x32));
    CHECK(h.row(16) == "Move?");
    h.e.key_function(Key::CursorRight);
    h.e.key_aid(Aid::Enter);
    REQUIRE(h.out.size() == 1);
    const Bytes d = h.take().data;
    CHECK(d[2] == 0x32);
    CHECK(pending_of(d) == Bytes{0x00, 0x10, 0xD9, 0x38, 0x00, 0x02, 0x00, 0, 0, 0, 0x00, 0x03, 0x00, 0x01, 0x00, 0x32});
}

TEST_CASE("a copy: a character key moves the block's end to that character, the same key again to the next") {
    // SC41-9617-02 3-16: "Whenever the Move cursor message is shown, you can
    // move the cursor quickly by pressing a key for any character".
    Host h = editor(0x00, eb("abc dec"));
    h.e.key_aid(Aid(0x33));   // copy
    CHECK(h.e.key_data(eb("c")[0]) == KeyResult::Accepted);
    CHECK(h.e.cursor_col() == 2);
    h.type("c");
    CHECK(h.e.cursor_col() == 6);
    for (int k = 0; k < 4; ++k) h.e.key_function(Key::CursorLeft);   // back to column 2
    h.type(" ");   // the space bar finds the next blank
    CHECK(h.e.cursor_col() == 3);
    CHECK(h.row(16) == "Copy?");
    CHECK(h.out.empty());
    h.e.key_aid(Aid::Enter);
    REQUIRE(h.out.size() == 1);
    CHECK(h.take().data[1] == 4);   // the cursor on the block's end
}

TEST_CASE("in a delete or a locate, Field Exit finds the next required carrier return and a Cmd letter its code") {
    // SC41-9617-02 4-19: "Press F4, then press the Field Exit key; the cursor
    // moves to the next Required Carrier Return"; 3-16: "You can also move
    // the cursor to a control character".
    Host h = editor(0x00, cat({eb("ab"), {0x24}, eb("cd"), {0x06}}));
    h.e.key_function(Key::Delete);
    CHECK(h.row(16) == "Delete?");
    CHECK(h.e.key_function(Key::FieldExit) == KeyResult::Accepted);
    CHECK(h.e.cursor_col() == 5);
    CHECK(h.e.cell(2, 5).ch == 0x06);   // nothing typed
    h.e.key_function(Key::Reset);   // ends the prompt; the cursor stays
    for (int k = 0; k < 5; ++k) h.e.key_function(Key::CursorLeft);
    h.e.key_function(Key::Delete);
    CHECK(h.e.key_command(eb("u")[0]) == KeyResult::Accepted);
    CHECK(h.e.cursor_col() == 2);
    CHECK(h.e.key_command(eb("a")[0]) == KeyResult::Error);   // Cmd A in a prompt
    CHECK(h.e.indicators().error_code == 0x0074);
    h.e.key_function(Key::Reset);
    h.e.key_function(Key::Reset);

    Host l = editor(0x00, cat({eb("ab"), {0x06}}));
    l.e.key_aid(Aid(0x31));   // F1: locate
    l.e.key_function(Key::FieldExit);
    CHECK(l.e.cursor_col() == 2);
    CHECK(l.row(16).empty());
    CHECK(l.out.empty());
}
