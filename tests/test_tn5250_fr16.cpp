// SPDX-License-Identifier: GPL-3.0-or-later
// The engine against the 5494 Functions Reference (SC30-3533-04) chapter
// 16, keyboard functions: one case per point where an audit found the
// engine differing from it. Topic numbers are the manual's; "UG" is the
// 5494 User's Guide (GA27-3960-03), system reference codes 0000-0038.
#include "tn5250_test_util.hpp"

#include <doctest/doctest.h>

using namespace tn5250_test;

namespace {

// Clear Unit, then a WTD that unlocks the keyboard, with two input fields
// of 5 on row 2: columns 2-6 and 11-15 (1-based), both with this FFW.
Bytes two_fields(uint16_t ffw = 0x4000) {
    const uint8_t hi = uint8_t(ffw >> 8), lo = uint8_t(ffw);
    return {0x04, 0x40,
            0x04, 0x11, 0x00, 0x08,
            0x11, 0x02, 0x01, 0x1D, hi, lo, 0x24, 0x00, 0x05,
            0x11, 0x02, 0x0A, 0x1D, hi, lo, 0x24, 0x00, 0x05};
}

uint8_t at(const Host& h, int col) { return h.e.cell(1, col).ch; }

} // namespace

TEST_CASE("FR 16.2.3.7: insert mode must be reset before the cursor leaves the field (0013)") {
    Host h;
    h.write(two_fields());
    h.type("AB");
    h.e.key_function(Key::FieldBackspace);          // to the start of the same field: allowed
    h.e.key_function(Key::Insert);
    REQUIRE(h.e.indicators().insert_mode);
    h.type("X");
    CHECK(at(h, 1) == 0xE7);
    CHECK(at(h, 2) == 0xC1);
    CHECK(h.e.key_function(Key::CursorRight) == KeyResult::Accepted);   // still inside
    CHECK(h.e.cursor_col() == 3);

    for (Key k : {Key::FieldAdvance, Key::CursorDown, Key::CursorUp, Key::FieldExit}) {
        CAPTURE(key_name(k));
        if (!h.e.indicators().insert_mode) h.e.key_function(Key::Insert);
        REQUIRE(h.e.indicators().insert_mode);
        CHECK(h.e.key_function(k) == KeyResult::Error);
        CHECK(h.e.indicators().error_code == kErrInsertExit);
        CHECK(h.e.cursor_col() == 3);
        CHECK(at(h, 1) == 0xE7);                    // nothing was erased or exited
        CHECK(h.e.key_function(Key::Reset) == KeyResult::Accepted);
        CHECK_FALSE(h.e.indicators().insert_mode);  // Error Reset leaves insert mode too
    }
    CHECK(h.e.key_function(Key::FieldAdvance) == KeyResult::Accepted);
    CHECK(h.e.cursor_col() == 10);
    // Erase Input moves the cursor to the first input field: out of this one.
    h.e.key_function(Key::Insert);
    CHECK(h.e.key_function(Key::EraseInput) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == kErrInsertExit);
    CHECK(at(h, 1) == 0xE7);
}

TEST_CASE("UG 0012: the last character of a field cannot be entered in insert mode") {
    Host h;
    h.write(two_fields());
    h.type("ABCD");
    REQUIRE(h.e.cursor_col() == 5);                 // the field's last position, still null
    h.e.key_function(Key::Insert);
    CHECK(h.e.key_data(0xC5) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == kErrInsertFull);
    CHECK(at(h, 5) == 0x00);
    CHECK(h.e.cursor_col() == 5);
}

TEST_CASE("FR 16.2.1.4: a Roll key in insert mode is an error; Enter is not") {
    Host h;
    h.write(cat({two_fields(), {0x04, 0x52, 0x00, 0x00}}));
    h.type("A");
    h.e.key_function(Key::Insert);
    CHECK(h.e.key_aid(Aid::RollUp) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == kErrInsertExit);
    CHECK(h.out.empty());
    h.e.key_function(Key::Reset);
    h.e.key_function(Key::Insert);
    CHECK(h.e.key_aid(Aid::RollDown) == KeyResult::Error);
    h.e.key_function(Key::Reset);
    h.e.key_function(Key::Insert);
    CHECK(h.e.key_aid(Aid::Enter) == KeyResult::Accepted);
    CHECK(h.out.size() == 1);
    CHECK_FALSE(h.e.indicators().insert_mode);
}

TEST_CASE("FR 16.2.3.5: the Hex key enters a character from two hex digits") {
    Host h;
    h.write(two_fields(0x4020));                    // monocase: a hex entry is not translated
    CHECK(h.e.key_function(Key::Hex) == KeyResult::Accepted);
    CHECK(h.e.key_data(0xF8) == KeyResult::Accepted);   // 8
    CHECK(h.e.cursor_col() == 1);                   // nothing entered yet
    CHECK(h.e.key_data(0xF1) == KeyResult::Accepted);   // 1 -> X'81', lowercase a
    CHECK(at(h, 1) == 0x81);
    CHECK(h.e.cursor_col() == 2);
    CHECK(h.e.fields()[0].mdt());
    h.e.key_function(Key::Hex);
    h.e.key_data(0x84);                             // d, in either case
    h.e.key_data(0xC6);                             // F -> X'DF'
    CHECK(at(h, 2) == 0xDF);
    h.type("b");                                    // hex mode is over: a typed key again
    CHECK(at(h, 3) == 0xC2);
}

TEST_CASE("UG 0023: hex digits, X'FF', other keys and field types that are not valid") {
    Host h;
    h.write(cat({two_fields(), {0x04, 0x52, 0x00, 0x00}}));
    auto expect_0023 = [&] {
        CHECK(h.e.indicators().error_code == kErrHexEntry);
        CHECK(h.e.key_function(Key::Reset) == KeyResult::Accepted);
        CHECK(at(h, 1) == 0x00);
        CHECK(h.e.cursor_col() == 1);
    };
    h.e.key_function(Key::Hex);
    CHECK(h.e.key_data(0xF3) == KeyResult::Error);  // first digit below 4
    expect_0023();
    h.e.key_function(Key::Hex);
    h.e.key_data(0xC3);
    CHECK(h.e.key_data(0xC7) == KeyResult::Error);  // G
    expect_0023();
    h.e.key_function(Key::Hex);
    h.e.key_data(0xC6);
    CHECK(h.e.key_data(0xC6) == KeyResult::Error);  // X'FF'
    expect_0023();
    h.e.key_function(Key::Hex);
    CHECK(h.e.key_aid(Aid::Enter) == KeyResult::Error);
    CHECK(h.out.empty());
    expect_0023();
    h.e.key_function(Key::Hex);
    CHECK(h.e.key_function(Key::FieldAdvance) == KeyResult::Error);
    expect_0023();
    // Error Reset abandons the entry.
    h.e.key_function(Key::Hex);
    CHECK(h.e.key_function(Key::Reset) == KeyResult::Accepted);
    h.type("A");
    CHECK(at(h, 1) == 0xC1);

    for (int ffw : {0x4100, 0x4300, 0x4500, 0x4600, 0x4700}) {
        CAPTURE(ffw);
        Host n;
        n.write(two_fields(uint16_t(ffw)));
        n.e.key_function(Key::Hex);
        n.e.key_data(0xC6);
        CHECK(n.e.key_data(0xF5) == KeyResult::Error);   // X'F5', the digit 5
        CHECK(n.e.indicators().error_code == kErrHexEntry);
    }
}

TEST_CASE("FR 16.3.3.2: Field Mark is processed as a data character key") {
    Host h;
    h.write(two_fields(0x5000));                    // Dup / Field Mark allowed
    h.type("AB");
    h.e.key_function(Key::FieldBackspace);
    h.e.key_function(Key::Insert);
    CHECK(h.e.key_function(Key::FieldMark) == KeyResult::Accepted);
    CHECK(at(h, 1) == 0x1E);                        // inserted, not overwritten
    CHECK(at(h, 2) == 0xC1);
    CHECK(at(h, 3) == 0xC2);
    CHECK(h.e.cursor_col() == 2);

    Host f;
    f.write(two_fields(0x5040));                    // field exit required
    f.type("ABCDE");
    REQUIRE(f.e.cursor_col() == 5);                 // waiting for Field Exit
    CHECK(f.e.key_function(Key::FieldMark) == KeyResult::Error);
    CHECK(f.e.indicators().error_code == kErrExitKey);
    CHECK(at(f, 5) == 0xC5);
}

TEST_CASE("FR 16.2.1, UG 0020: Help is not operational in an active right-adjust field") {
    Host h;
    h.write(cat({two_fields(0x4006), {0x04, 0x52, 0x00, 0x00}}));
    h.type("AB");
    CHECK(h.e.key_function(Key::Help) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == kErrRightAdjustKey);
    CHECK(h.out.empty());
    h.e.key_function(Key::Reset);
    h.e.key_function(Key::FieldExit);
    CHECK(h.e.key_function(Key::Help) == KeyResult::Accepted);
    REQUIRE(h.out.size() == 1);
    CHECK(h.take().data[2] == 0xF3);
}

TEST_CASE("FR 16.2.4.1: Sys Req used to exit a field must find its requirements met") {
    Host h;
    h.write(two_fields(0x4006));                    // right adjust, blank fill
    h.type("AB");
    CHECK(h.e.key_function(Key::SysReq) == KeyResult::Error);
    CHECK(h.e.indicators().error_code == kErrRightAdjustKey);
    CHECK(h.out.empty());
    h.e.key_function(Key::Reset);
    h.e.key_function(Key::FieldExit);
    CHECK(h.e.key_function(Key::SysReq) == KeyResult::Accepted);
    REQUIRE(h.out.size() == 1);
    CHECK(h.take().flags == kFlagSrq);

    Host m;
    m.write(two_fields(0x4007));                    // mandatory fill
    m.type("AB");
    CHECK(m.e.key_function(Key::SysReq) == KeyResult::Error);
    CHECK(m.e.indicators().error_code == kErrMandatoryFill);
    CHECK(m.out.empty());

    // Locked, Sys Req still goes out.
    Host l;
    l.write({0x04, 0x40});
    REQUIRE(l.e.indicators().keyboard_locked);
    CHECK(l.e.key_function(Key::SysReq) == KeyResult::Accepted);
    CHECK(l.out.size() == 1);
}

TEST_CASE("FR 16.2.3.3, 16.3.3.1: Erase Input and Erase EOF null the whole field, sign position included") {
    Host h;
    h.write(two_fields(0x4700));                    // signed numeric: 4 digits and the sign
    h.type("12");
    h.e.key_function(Key::FieldMinus);
    REQUIRE(at(h, 5) == 0x60);
    h.e.key_function(Key::FieldBackspace);
    REQUIRE(h.e.cursor_col() == 1);
    CHECK(h.e.key_function(Key::EraseEof) == KeyResult::Accepted);
    for (int c = 1; c <= 5; ++c) CHECK(at(h, c) == 0x00);
    CHECK(h.e.cursor_col() == 1);                   // the cursor stays
    CHECK(h.e.fields()[0].mdt());

    h.type("34");
    h.e.key_function(Key::FieldMinus);
    REQUIRE(at(h, 5) == 0x60);
    CHECK(h.e.key_function(Key::EraseInput) == KeyResult::Accepted);
    for (int c = 1; c <= 5; ++c) CHECK(at(h, c) == 0x00);
    CHECK(h.e.cursor_col() == 1);
    CHECK(h.e.fields()[0].mdt());                   // the MDT bit remains on
}
