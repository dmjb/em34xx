// SPDX-License-Identifier: GPL-3.0-or-later
// Text support (WP mode) structured fields, against the 5494 Functions
// Reference (SC30-3533-04) section 15.27.4, Tables 15-51 to 15-67, and the
// mode rules of Table 15-1. Page numbers are the manual's.
#include "tn5250_test_util.hpp"

#include <doctest/doctest.h>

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
