// SPDX-License-Identifier: GPL-3.0-or-later
// 5250 display data stream engine: the shadow presentation space, format
// table, keyboard state and operator field editing of one display station.
//
// Written from the IBM 5494 Remote Control Unit Functions Reference
// (SC30-3533-04, "FR"), chapters 15 (data stream) and 16 (keyboard), and
// RFC 1205 section 5 (MC, TD, Read MDT Alternate, Read Modified Immediate
// Alternate, Query). Section numbers in comments refer to FR.
//
// The engine takes host records (opcode, flags, data) and produces inbound
// records through the DisplaySession record sink. It owns no I/O.
#pragma once

#include "ebcdic/codepage.hpp"
#include "tn5250/session_api.hpp"
#include "tn5250/text_support.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace em34xx {
namespace tn5250 {

// Operator error codes the engine posts, as the 5494 User's Guide
// (GA27-3960-03) lists them, pages 9-5 to 9-9 ("UG"); FR names a few.
enum OperatorError : uint16_t {
    kErrDataNotAllowed = 0x0004,    // keyboard data in an MSR / light pen (I/O) field [doc UG]
    kErrProtected = 0x0005,         // cursor in protected area [doc UG, FR 16]
    kErrMandatoryEnterAid = 0x0007, // AID with a mandatory entry field unentered [doc UG]
    kErrAlphaOnly = 0x0008,         // alphabetic-only field [doc UG]
    kErrNumericOnly = 0x0009,       // numeric-only field [doc UG]
    kErrSignedNumeric = 0x0010,     // signed numeric field: 0-9 and Dup only [doc UG]
    kErrSignPosition = 0x0011,      // data keyed into the sign position [doc UG]
    kErrInsertFull = 0x0012,        // no room to insert [doc UG]
    kErrWpSpill = 0x0070,           // WP mode: word spill or carrier return failed [doc UG]
    kErrWpCmdNotAllowed = 0x0071,   // WP mode: Cmd + a key with no function [OfficeVision/400's text: "CMD not allowed"; hyp]
    kErrWpReplace = 0x0073,         // WP mode: typing over an instruction or format change [doc UG]
    kErrWpKeyInPrompt = 0x0074,     // WP mode: key not allowed during a command key function [OfficeVision/400's text; hyp]
    kErrWpNotFound = 0x0075,        // WP mode: locate found no such character [OfficeVision/400's text]
    kErrWpUndefinedKey = 0x0077,    // WP mode: function key not valid now (fake DP) [doc UG, FR 15-153]
    kErrInsertExit = 0x0013,        // leaving a field, or Roll, in insert mode [doc UG, FR 16.2.3.7, 16.2.1.4]
    kErrMandatoryFill = 0x0014,     // a key that leaves an unfilled mandatory-fill field [doc UG]
    kErrSelfCheck = 0x0015,         // modulus 10 / 11 check digit error [doc UG]
    kErrFieldMinus = 0x0016,        // Field- not in a numeric, digits or signed field [doc UG]
    kErrMandatoryFillExit = 0x0017, // Field Exit/+/- from an unfilled mandatory-fill field [doc UG]
    kErrExitKey = 0x0018,           // data key where a field exit key is needed [doc UG]
    kErrDupNotAllowed = 0x0019,     // Dup / Field Mark not allowed [doc UG, FR 16]
    kErrRightAdjustKey = 0x0020,    // AID key in an active right-adjust field [doc UG]
    kErrMandatoryEnter = 0x0021,    // exiting a mandatory entry field with no data [doc UG]
    kErrHexEntry = 0x0023,          // hexadecimal mode: digit or field not valid [doc UG]
    kErrDigitsOnly = 0x0024,        // digits-only ("decimal") field [doc UG]
    kErrFieldMinusDigit = 0x0026,   // Field- on numeric-only, last position not a digit [doc UG]
};

// Negative-response sense codes (FR 13.4, chapter 15).
enum SenseCode : uint32_t {
    kSenseInvalidCommand = 0x10030101,
    kSenseInvalidClearAlt = 0x10030105,
    kSenseResequence = 0x10050103,
    kSenseSfLength = 0x10050110,
    kSenseSfClassType = 0x10050111,
    kSensePrematureEnd = 0x10050121,
    kSenseRowCol = 0x10050122,
    kSenseRaBackwards = 0x10050123,
    kSenseFieldLength = 0x10050125,
    kSenseFieldAddress = 0x10050126,
    kSenseRestoreData = 0x10050127,
    kSenseFieldPastEnd = 0x10050128,
    kSenseFormatOverflow = 0x10050129,
    kSenseWritePastEnd = 0x1005012A,
    kSenseSohLength = 0x1005012B,
    kSenseRollParam = 0x1005012C,
    kSenseExtAttrType = 0x1005012D,
    kSenseFieldAttr = 0x10050130,
    kSenseNoEscape = 0x10050131,
    kSenseWecwRowCol = 0x10050132,
    kSenseAfterSavePartial = 0x10050134,
    kSenseContinuedEntry = 0x10050135,
    kSenseWriteFF = 0x10050142,
    kSenseExtAttr = 0x1005012F,
    kSenseFaxNotSupported = 0x10050148,
    kSenseSfParameter = 0x10050112,
    kSenseSfMinorLength = 0x10050113,  // structured field minor structure length not valid
    kSenseSfMinorParam = 0x10050114,   // parameter not valid in a minor structure
    kSenseNotInWp = 0x1005011B,        // data stream command not valid in WP mode
    kSenseNotInDp = 0x1005011C,        // data stream command not valid in DP mode
    kSenseLsidNotAssigned = 0x10050180,
};

struct EngineOptions {
    bool wide = true;                 // 27x132 supported (every 3477)
    bool color = true;                // IBM-3477-FC; false for -FG
    std::string machine_type = "3477";
    std::string model = "0FC";        // 3 characters
    uint8_t keyboard_id = 0x02;       // FR Table 89 "Keyboard ID"
    // The session's EBCDIC code page, for the national letters monocase and
    // alphabetic-only fields know (FR 15-20); null: CCSID 37.
    const ebcdic::CodePage* codepage = nullptr;
    // Text support (WP mode, FR 15.27.4): the text structured fields are
    // accepted. Work in progress: off, they are refused as unclaimed
    // structured fields, and the Query Reply never claims text support.
    bool text_support = false;
    // Derive the above from an RFC 1091 terminal type such as IBM-3477-FG.
    static EngineOptions for_terminal_type(const std::string& ttype);
};

// FCWs accepted per input field [design]: FR 15.6.12.2 defines about a dozen
// kinds, and the save image stores the count in one byte. More give sense
// 10050129.
constexpr size_t kMaxFcws = 32;

// What a display in WP mode holds from the text structured fields (FR
// 15.27.4). The screen itself stays in the cells.
struct WpState {
    bool active = false;              // WP mode; DP mode when false
    text::ScreenFormat format;
    text::ScaleLines scale;
    text::PendingOperations pending;
    text::SpecialCharacters special;
    text::FakeDpKeys fake_dp;
    bool pending_defined = false;     // a DEFINE PENDING OPERATIONS came: READ TEXT SCREEN adds PENDING DATA
    // WRITE TEXT SCREEN: the home position (1-based) and, per row, the line
    // written there (row 0: none). The line image itself is in the cells.
    uint16_t home_row = 1;
    uint16_t home_col = 1;
    std::vector<text::TextLine> lines;
    int scale_shown = -1;             // ID of the scale line drawn; -1 none
    // A command key function in progress (DEFINE COMMAND KEY FUNCTION):
    // its function code (0: none), the AID of the key that started it, the
    // cursor then, where a general prompt's answer starts, and the prompt
    // line as it was. Not kept by SAVE SCREEN [design].
    uint8_t prompt_fn = 0;
    uint8_t prompt_aid = 0;
    int prompt_start = -1;
    int prompt_input = -1;
    bool nested_locate = false;       // the locate key pressed during a copy, move or delete
    std::vector<Cell> prompt_saved;
    // What the next READ TEXT SCREEN reply reports of a finished command
    // key function (PENDING DATA F1, start location, locate character, AID),
    // and a general prompt's answer as the prompt line.
    bool reply_set = false;
    uint8_t reply_f1 = 0;
    int reply_start = -1;
    uint8_t reply_locate = 0;
    uint8_t reply_aid = 0;
    std::vector<uint8_t> reply_prompt;
    int reply_cursor = -1;
    bool error_text = false;          // the error line shows a host error message
};

// The downloaded tables. FR keeps one set for the whole controller, shared by
// every display; a TN5250 session is one display, so each engine has its own
// [design]. A WP screen keeps them across Clear Unit and Save/Restore.
struct WpTables {
    text::TableSet audit_window;
    text::TableSet command_keys;
    text::TableSet error_messages;
    text::TableSet pitch;
};

struct Field {
    int start = 0;                    // address of the first data position
    int length = 0;
    uint16_t ffw = 0;
    std::vector<uint16_t> fcws;
    uint8_t attr = 0x20;

    bool bypass() const { return (ffw & 0x2000) != 0; }
    bool dup_enabled() const { return (ffw & 0x1000) != 0; }
    bool mdt() const { return (ffw & 0x0800) != 0; }
    unsigned shift() const { return (ffw >> 8) & 0x07; }
    bool auto_enter() const { return (ffw & 0x0080) != 0; }
    bool fer() const { return (ffw & 0x0040) != 0; }
    bool monocase() const { return (ffw & 0x0020) != 0; }
    bool mandatory_enter() const { return (ffw & 0x0008) != 0; }
    unsigned adjust() const { return ffw & 0x0007; }
    bool signed_numeric() const { return shift() == 7; }
    bool transparent() const;
    int fcw(uint8_t type) const;      // low byte of the first FCW of a type, or -1
    int end() const { return start + length; }               // one past the last position
    int last_enterable() const { return start + length - (signed_numeric() && length > 1 ? 2 : 1); }
};

class Engine : public DisplaySession {
public:
    explicit Engine(EngineOptions options = {});

    // Host side.
    void receive(const Record& rec);
    void set_system_available(bool on);

    // DisplaySession.
    void pump() override {}
    int rows() const override { return rows_; }
    int cols() const override { return cols_; }
    const Cell& cell(int row, int col) const override { return cells_[size_t(row * cols_ + col)]; }
    int cursor_row() const override { return cursor_ / cols_; }
    int cursor_col() const override { return cursor_ % cols_; }
    Indicators indicators() const override;
    uint64_t generation() const override { return generation_; }
    Rect take_dirty() override;
    unsigned take_alarms() override;
    void snapshot(ScreenSnapshot& out) const override;
    KeyResult key_data(uint8_t ebcdic) override;
    KeyResult key_function(Key key) override;
    KeyResult key_aid(Aid aid) override;
    KeyResult key_command(uint8_t ebcdic) override;
    void set_record_sink(RecordSink sink) override { sink_ = std::move(sink); }
    void set_device_ready(bool ready) override;
    bool device_ready() const { return device_ready_; }

    // Inspection, for tests and the probe.
    const std::vector<Field>& fields() const { return fields_; }
    int error_row() const;
    bool read_pending() const { return read_cmd_ != 0; }
    uint8_t pending_aid() const { return pending_aid_; }
    const EngineOptions& options() const { return opt_; }
    const WpState& wp() const { return wp_; }
    const WpTables& wp_tables() const { return wp_tables_; }
    // Builds the 5250 Query Reply (FR 15.27.2 Table 88/89) with its
    // leading cursor address and AID.
    std::vector<uint8_t> query_reply() const;
    // Opaque Save Screen image (without the leading 04 12).
    std::vector<uint8_t> save_image() const;
    // dry_run: validate and measure only, changing nothing.
    bool restore_image(const uint8_t* p, size_t n, size_t& used, bool dry_run = false);

private:
    struct Error { uint32_t sense; };

    // Data stream commands.
    void process_stream(const std::vector<uint8_t>& d, uint8_t opcode);
    void cmd_clear_unit(int rows, int cols);
    void cmd_clear_format_table();
    void cmd_write_to_display(const std::vector<uint8_t>& d, size_t& i);
    void cmd_write_error_code(const std::vector<uint8_t>& d, size_t& i, bool window);
    void cmd_read(uint8_t cmd, uint8_t cc0, uint8_t cc1);
    void cmd_roll(uint8_t b1, uint8_t top, uint8_t bottom);
    void cmd_write_structured_field(const std::vector<uint8_t>& d, size_t& i);
    // DEFINE TEXT SCREEN FORMAT: into WP mode (FR 15-144).
    void enter_wp_mode(const text::ScreenFormat& f);
    void write_text_screen(const text::WriteText& w);
    void read_text_screen();
    std::vector<uint8_t> text_read_reply(uint8_t aid, int cursor) const;
    text::TextLine* wp_line(int row);
    KeyResult wp_key_data(uint8_t c);
    const text::Table& wp_table(const text::TableSet& set) const;
    int wp_prompt_row() const;
    bool wp_command_key(uint8_t key, uint8_t aid, KeyResult& result);
    void wp_end_prompt();
    KeyResult wp_finish_prompt(uint8_t locate);
    bool wp_area(int row, int& first, int& last) const;
    uint16_t wp_spill(std::vector<uint8_t>& ch, std::vector<bool>& mod, int row, std::vector<uint8_t> rest,
                      int depth) const;
    void wp_commit(const std::vector<uint8_t>& ch, const std::vector<bool>& mod);
    std::vector<uint8_t> wp_text(const std::vector<uint8_t>& ch, int row, int first, int last) const;
    void wp_put(std::vector<uint8_t>& ch, int row, int first, int last, const std::vector<uint8_t>& seq) const;
    KeyResult wp_carrier_return();
    KeyResult wp_new_line();
    void check_continued_entry(uint16_t ffw, const std::vector<uint16_t>& fcws) const;   // FR 15-25
    void apply_cc0(uint8_t cc0);
    void apply_cc1(uint8_t cc1, int cursor_order);
    void send_negative(uint32_t sense);
    void send(uint8_t opcode, uint8_t flags, std::vector<uint8_t> data);
    // Per-record limits; over the limit the record ends in a negative response.
    void count_reply();
    void count_cells(size_t n);

    // Screen primitives.
    void set_ch(int addr, uint8_t ch);
    void set_ext(int addr, uint8_t primary, uint8_t color);
    void set_cursor(int addr);
    void draw_scale_line(bool force);
    void relocate_cursor(int addr);   // set_cursor, and end the field being keyed if it left it
    void refresh_attrs();
    void changed() { ++generation_; }
    int size() const { return rows_ * cols_; }

    // Format table / keyboard helpers.
    int field_index_at(int addr) const;
    int home_address() const;
    int next_input_field(int from_addr, bool forward) const;
    void lock_keyboard();
    KeyResult post_error(uint16_t code);
    void enter_error_state();
    void restore_error_line();
    KeyResult field_exit(Key how);
    KeyResult advance_after_field(int field_idx);
    // Leaving a field the operator has keyed in (FR 15-20, 16-6): 0 if the
    // contents may stand, else the operator error to post. exit_key: left
    // with Field Exit/+/-, which has its own mandatory-fill code.
    uint16_t completion_error(const Field& f, const std::vector<uint8_t>& data, bool exit_key) const;
    std::vector<uint8_t> field_contents(const Field& f) const;   // its data positions
    KeyResult leave_active_field(int to);   // a cursor move to `to`; Accepted if it may go
    KeyResult aid_checks(Aid aid);          // the checks an AID key makes, then send_aid
    // What stops an AID key or Sys Req in the field the operator is keying
    // in (FR 16.2.1, 16.2.4.1; UG 0014, 0015, 0020): 0 if nothing does.
    uint16_t active_field_error() const;
    // Puts one character at the cursor as a data key does: insert mode, the
    // field-exit-required wait, the sign position, auto advance. `how`:
    // Typed, a keyboard character, checked against the field type and
    // monocased; FieldMark or Hex, entered as given.
    enum class Entry : uint8_t { Typed, FieldMark, Hex };
    KeyResult enter_data(uint8_t c, Entry how);
    KeyResult hex_digit(uint8_t c);
    int progression_target(int fi) const;   // cursor progression (FCW 88nn) forward
    int progression_source(int fi) const;   // ... and backward
    bool input_capable(int addr) const;
    uint8_t monocase(uint8_t c) const;
    bool national_letter(uint8_t c) const;
    int cursor_key_target(int delta) const; // honours SOH flag bit 3
    bool right_adjust(Field& f, uint8_t fill);
    KeyResult send_aid(Aid aid);
    // The reply to a read; false (and nothing to send) when the resequencing
    // chain loops (FR 15-23, 15-106).
    bool build_read_reply(uint8_t cmd, uint8_t aid, bool immediate, std::vector<uint8_t>& out) const;
    void answer_read(uint8_t opcode, uint8_t cmd, uint8_t aid, bool immediate);
    std::vector<uint8_t> field_data(const Field& f, bool keep_nulls, bool pad) const;
    std::vector<int> field_order(bool* loop = nullptr) const;
    // Whether an AID returns field data: Read Input's list (FR 15-105), or
    // the shorter one of Read MDT / MDT Alternate (FR 15-106).
    bool aid_includes_data(uint8_t aid, uint8_t cmd = 0x42) const;
    void set_mdt(Field& f) { f.ffw = uint16_t(f.ffw | 0x0800); }

    EngineOptions opt_;
    RecordSink sink_;
    int rows_ = 24, cols_ = 80;
    std::vector<Cell> cells_;
    int cursor_ = 0;
    int ic_ = -1;                     // last IC order address, -1 if none
    std::vector<Field> fields_;
    // Start of Header (FR 15.6.9).
    uint8_t soh_flags_ = 0;
    uint8_t resequence_ = 0;
    int error_row_header_ = 0;        // 1-based, 0 = default
    uint32_t pf_no_data_ = 0;         // bit n-1 set: PF n returns no data

    // Keyboard state (FR 16.1).
    bool system_available_ = false;
    bool device_ready_ = true;
    bool locked_ = true;
    bool insert_ = false;
    bool blink_ = false;
    bool message_waiting_ = false;
    ErrorState error_ = ErrorState::None;
    uint16_t error_code_ = 0;
    // Operator error state. The host may write to the screen while it lasts
    // (a 5494 rejects that with a contention error, FR 15-6 and 15-8, which
    // TN5250 cannot resolve, so the engine accepts it [design]); Reset then
    // keeps what the host did: its keyboard lock, and its writes to the
    // error row, which go to the saved line while the error shows.
    bool locked_before_error_ = true;
    bool unlock_after_reset_ = false;      // CC1 unlock deferred (FR 15-10 note 3)
    bool unlock_after_reset_move_ = true;  // ... and its cursor move (CC1 bit 1 off)
    int active_error_row_ = -1;            // row the error is shown on, -1 none
    int host_error_col_ = -1;              // WRITE ERROR CODE (TO WINDOW) start column, -1 none
    std::vector<Cell> saved_error_line_;
    bool host_writing_ = false;            // in WTD or Roll: error-row writes are redirected
    bool fer_wait_ = false;           // Field Exit required at the last position
    int active_field_ = -1;           // start of the field the operator is keying in, -1 none
    // Hexadecimal entry (FR 16.2.3.5): 0 off, 1 waiting for the first digit,
    // 2 for the second.
    uint8_t hex_ = 0;
    uint8_t hex_high_ = 0;

    uint8_t read_cmd_ = 0;            // pending 42 / 52 / 82, or 0
    uint8_t pending_aid_ = 0;         // AID held until the next read
    int pending_aid_cursor_ = 0;

    unsigned record_replies_ = 0;     // replies sent for the current host record
    size_t record_cells_ = 0;         // cells touched by repeat-type operations

    WpState wp_;
    WpTables wp_tables_;

    uint64_t generation_ = 1;
    Rect dirty_;
    unsigned alarms_ = 0;
};

} // namespace tn5250
} // namespace em34xx
