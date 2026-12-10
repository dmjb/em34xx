// SPDX-License-Identifier: GPL-3.0-or-later
#include "tn5250/text_support.hpp"

namespace em34xx {
namespace tn5250 {
namespace text {
namespace {

constexpr uint32_t kSfLength = 0x10050110;      // structured field length not valid
constexpr uint32_t kSfParameter = 0x10050112;   // parameter not valid in structured field
constexpr uint32_t kMinorLength = 0x10050113;   // minor structure length not valid
constexpr uint32_t kMinorParameter = 0x10050114;// parameter not valid in minor structure

uint16_t be16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }

// The release level a DEFINE TEXT SCREEN FORMAT names (F2 bits 4-7);
// V2R3 is B'1001' (Table 15-57).
bool v2r3_or_later(uint8_t f2) { return (f2 & 0x0F) >= 0x09; }

} // namespace

bool is_outbound_type(uint8_t type) {
    return type >= kAuditWindowTable && type <= kFakeDpCommandKeys && type != kPendingData;
}

uint32_t parse_table(const uint8_t* p, size_t ll, const TableSet& current, TableUpdate& out) {
    // LL bounds and entry L bounds of Tables 15-51, 15-52, 15-63 and 15-64.
    // None of these has a partition byte: the ID follows the type.
    size_t max_ll = 0, min_l = 0, max_l = 0;
    switch (p[3]) {
    case kAuditWindowTable: max_ll = 0x204; min_l = 0x02; max_l = 0x16; break;
    case kCommandKeyFunction: max_ll = 0x184; min_l = 0x03; max_l = 0x52; break;
    case kOperatorErrorMessages: max_ll = 0x304; min_l = 0x03; max_l = 0x53; break;
    case kPitchTable: max_ll = 0x55; min_l = 0x05; max_l = 0x05; break;   // L + 4-byte pitch code
    default: return kSfParameter;
    }
    if (ll < 5 || ll > max_ll) return kSfLength;
    const uint8_t id = p[4];
    TableUpdate u;
    if (id == 0xFF) {
        // FF is the ID the tables have when built: both are emptied
        // [doc]. FR does not say what entries after an FF ID do; they are
        // not loaded [hypothesis], but they are still checked.
        u.action = TableUpdate::Action::ResetBoth;
    } else {
        u.secondary = id >= 0x80;
        const Table& t = u.secondary ? current.secondary : current.primary;
        if (t.id == id) {
            out = TableUpdate{};   // same ID: the rest is discarded unread [doc]
            out.secondary = u.secondary;
            return 0;
        }
        u.action = TableUpdate::Action::Replace;
        u.table.id = id;
    }
    // The command replaces the table it names with the entries it carries
    // [hypothesis: FR says the table is "updated" and gives no merge rule].
    size_t i = 5;
    while (i < ll) {
        const size_t l = p[i];
        if (l < min_l || l > max_l || i + l > ll) return kMinorLength;
        if (p[3] == kCommandKeyFunction) {
            const uint8_t key = p[i + 1], fn = p[i + 2];
            // Key codes 01-18 (Cmd 1-24) and FB-FF; functions 01-07.
            if (!((key >= 0x01 && key <= 0x18) || key >= 0xFB)) return kMinorParameter;
            if (fn < 0x01 || fn > 0x07) return kMinorParameter;
        }
        u.table.entries.emplace_back(p + i + 1, p + i + l);
        i += l;
    }
    if (u.action == TableUpdate::Action::ResetBoth) u.table.entries.clear();
    out = std::move(u);
    return 0;
}

void apply_table(TableSet& set, const TableUpdate& u) {
    switch (u.action) {
    case TableUpdate::Action::Discard: break;
    case TableUpdate::Action::ResetBoth:
        set.primary = Table{};
        set.secondary = Table{};
        break;
    case TableUpdate::Action::Replace:
        (u.secondary ? set.secondary : set.primary) = u.table;
        break;
    }
}

uint32_t parse_screen_format(const uint8_t* p, size_t ll, Screen s, ScreenFormat& out) {
    // Table 15-57: P, F1, F2, then each optional part as LL grows.
    if (!(ll == 0x07 || ll == 0x09 || ll == 0x0B || ll == 0x0C || ll == 0x0D || ll == 0x0E)) return kSfLength;
    if (p[4] != 0x00) return kSfParameter;
    ScreenFormat f;
    f.ll = uint8_t(ll);
    f.f1 = p[5];
    f.f2 = p[6];
    if (ll >= 0x0E) {
        f.first_line = p[13];
        if (f.first_line < 1 || f.first_line > s.rows) return kSfParameter;
    }
    if (ll >= 0x09) {
        f.body_height = be16(p + 7);
        // 0005 to the screen height less the row of the first text line.
        const int below = s.rows - (f.first_line ? f.first_line : 1);
        if (f.body_height < 5 || f.body_height > below) return kSfParameter;
    }
    if (ll >= 0x0B) {
        f.status_row = p[9];
        f.scale_row = p[10];
        // From V2R3 on these are the status and scale line rows; before,
        // the text body width, which the 5494 ignores [doc].
        if (v2r3_or_later(f.f2) && (f.status_row > s.rows || f.scale_row > s.rows)) return kSfParameter;
    }
    if (ll >= 0x0C) {
        f.line_cmd_size = p[11];
        if (f.line_cmd_size > s.cols - 5) return kSfParameter;
    }
    if (ll >= 0x0D) {
        f.pitch_col = p[12];
        // FR gives 01 to the screen width less 5. 00 is taken as "no pitch
        // indicator" rather than refused [design].
        if (f.pitch_col > s.cols - 5) return kSfParameter;
    }
    out = f;
    return 0;
}

uint32_t parse_scale_lines(const uint8_t* p, size_t ll, Screen s, ScaleLines& out) {
    // Table 15-58: P 00, F1 00, RTL offset, offset, then the scale lines.
    if (ll < 0x0B || ll > 0x197) return kSfLength;
    if (p[4] != 0x00 || p[5] != 0x00) return kSfParameter;
    ScaleLines sl;
    sl.rtl_offset = p[6];
    sl.offset = p[7];
    (void)s;
    size_t i = 8;
    while (i < ll) {
        // L (more than 2) counts itself, F and ID; location/function pairs follow.
        const size_t l = p[i];
        if (l < 3 || (l - 3) % 2 != 0 || i + l > ll) return kMinorLength;
        ScaleLine line;
        line.flags = p[i + 1];
        line.id = p[i + 2];
        for (size_t k = i + 3; k < i + l; k += 2) {
            const uint8_t symbol = p[k + 1];
            if (symbol < 0x01 || symbol > 0x0C) return kMinorParameter;   // 0D-FF reserved
            line.marks.push_back({p[k], symbol});
        }
        sl.lines.push_back(std::move(line));
        i += l;
    }
    out = std::move(sl);
    return 0;
}

uint32_t parse_pending_operations(const uint8_t* p, size_t ll, Screen s, PendingOperations& out) {
    // Table 15-56: LL 0007, or 000E with the pending copy, move or delete.
    if (ll != 0x07 && ll != 0x0E) return kSfLength;
    if (p[4] != 0x00) return kSfParameter;
    PendingOperations po;
    po.f1 = p[5];
    if (ll == 0x0E) {
        po.has_operation = true;
        po.f2 = p[6];
        if (po.f2 != 0x00 && po.f2 != 0x80) return kSfParameter;
        po.displaced[0] = p[7];
        po.displaced[1] = p[8];
        po.displaced[2] = p[9];
        po.start_row = be16(p + 10);
        po.start_col = be16(p + 12);
        if (po.f2 == 0x80 && (po.start_row < 1 || po.start_row > s.rows || po.start_col < 1 || po.start_col > s.cols))
            return kSfParameter;
    } else {
        // The short form still has its F2 position: LL 7 = 4 + P + F1 + F2,
        // 00 or 80 [observed: OfficeVision/400 sends 80 in the short form
        // after a locate, with no start location].
        po.f2 = p[6];
        if (po.f2 != 0x00 && po.f2 != 0x80) return kSfParameter;
    }
    out = po;
    return 0;
}

uint32_t parse_special_characters(const uint8_t* p, size_t ll, SpecialCharacters& out) {
    // Table 15-61: P 00, FF 0000, then optionally a symbol key and its value.
    if (ll != 0x07 && ll != 0x09) return kSfLength;
    if (p[4] != 0x00 || p[5] != 0x00 || p[6] != 0x00) return kSfParameter;
    SpecialCharacters sc;
    if (ll == 0x09) {
        sc.has_pair = true;
        sc.symbol_key = p[7];
        sc.value = p[8];
        if (sc.symbol_key != 0x01) return kSfParameter;   // 01: Required Carrier Return
        if (!(sc.value == 0x06 || sc.value == 0x1F || sc.value >= 0x40)) return kSfParameter;
    }
    out = sc;
    return 0;
}

uint32_t parse_fake_dp_keys(const uint8_t* p, size_t ll, FakeDpKeys& out) {
    // Table 15-65: P 00, FF 0000, then minor structures: L 04 F 80 with two
    // bytes of core area keys (15-66), L 06 F 40 with four bytes of top row
    // keys (15-67). The prose calls them F = 01 and 02; the tables, read
    // here, give 80 and 40 (bit 0 and bit 1).
    if (ll < 0x07) return kSfLength;
    if (p[4] != 0x00 || p[5] != 0x00 || p[6] != 0x00) return kSfParameter;
    FakeDpKeys k = out;   // a command may carry only one of the two
    size_t i = 7;
    while (i < ll) {
        if (i + 2 > ll) return kMinorLength;
        const size_t l = p[i];
        const uint8_t f = p[i + 1];
        if (i + l > ll || l < 2) return kMinorLength;
        if (f == 0x80) {
            if (l != 0x04) return kMinorLength;
            k.core = be16(p + i + 2);
        } else if (f == 0x40) {
            if (l != 0x06) return kMinorLength;
            k.top_row = (uint32_t(p[i + 2]) << 24) | (uint32_t(p[i + 3]) << 16) | (uint32_t(p[i + 4]) << 8);
            // bits 24-31 reserved: not kept
        } else {
            return kMinorParameter;
        }
        i += l;
    }
    out = k;
    return 0;
}

uint32_t parse_read_text_screen(const uint8_t* p, size_t ll) {
    // Table 15-53: LL 0008, P 00, F1 80, FF 0000.
    if (ll != 0x08) return kSfLength;
    if (p[4] != 0x00 || p[5] != 0x80 || p[6] != 0x00 || p[7] != 0x00) return kSfParameter;
    return 0;
}

namespace {
uint32_t parse_text_lines(const uint8_t* p, size_t ll, Screen s, bool two_byte_length, WriteText& w) {
    const size_t lsize = two_byte_length ? 2 : 1;
    constexpr size_t kFixed = 13;   // F1 F2 row(2) F3 page(2) line ID(3) LM offset, indent, scale ID
    size_t i = 12;
    while (i < ll) {
        if (i + lsize > ll) return kMinorLength;
        const size_t l = two_byte_length ? be16(p + i) : p[i];
        if (l < lsize + kFixed || i + l > ll) return kMinorLength;
        const uint8_t* q = p + i + lsize;
        TextLine line;
        line.f1 = q[0];
        line.f2 = q[1];
        line.row = be16(q + 2);
        line.f3 = q[4];
        line.page = be16(q + 5);
        line.line_id[0] = q[7];
        line.line_id[1] = q[8];
        line.line_id[2] = q[9];
        line.left_margin_offset = q[10];
        line.indent_offset = q[11];
        line.scale_line_id = q[12];
        if (line.row < 1 || line.row > s.rows) return kMinorParameter;
        line.image.assign(q + kFixed, p + i + l);
        w.lines.push_back(std::move(line));
        i += l;
    }
    return 0;
}
} // namespace

uint32_t parse_write_text_screen(const uint8_t* p, size_t ll, Screen s, bool two_byte_length, WriteText& out) {
    // Table 15-59: P 00, F1, F2, F3, home position, line data.
    // FR gives the LL as at least 0008, but the home position is not marked
    // optional; a WRITE TEXT SCREEN shorter than the home position is
    // refused [design].
    if (ll < 0x0C) return kSfLength;
    if (p[4] != 0x00) return kSfParameter;
    WriteText w;
    w.f1 = p[5];
    w.f2 = p[6];
    w.f3 = p[7];
    if ((w.f1 & 0x80) == 0) return kSfParameter;   // F1 bit 0 off: 3270 format, which the 5494 does not support
    w.has_home = true;
    w.home_row = be16(p + 8);
    w.home_col = be16(p + 10);
    if (w.home_row < 1 || w.home_row > s.rows || w.home_col < 1 || w.home_col > s.cols) return kSfParameter;
    // The lines' L is 2 bytes when DEFINE TEXT SCREEN FORMAT F2 bit 1 was
    // set (Table 15-60). A line data field that does not parse with that
    // width but parses exactly with the other is taken with the other
    // [design: an OfficeVision/400 host, after a failure in its own
    // program, sent its error status with 2-byte lengths on a screen
    // defined with 1-byte ones; refusing it ended the editor].
    WriteText one = w;
    uint32_t e = parse_text_lines(p, ll, s, two_byte_length, one);
    if (e != 0) {
        WriteText other = w;
        if (parse_text_lines(p, ll, s, !two_byte_length, other) != 0) return e;
        one = std::move(other);
    }
    out = std::move(one);
    return 0;
}

} // namespace text
} // namespace tn5250
} // namespace em34xx
