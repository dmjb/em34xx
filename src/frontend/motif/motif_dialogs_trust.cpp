// SPDX-License-Identifier: GPL-3.0-or-later
// em34xx-motif: the TLS trust prompt, the invalid-certificate prompt and the
// keymap editor (docs/frontend-qt.md, "Dialogs"; em34xx-qt's dialogs are
// the reference for their behaviour).
//
// The emulator's headers before any X header: X's macros (None, Status,
// Bool) would break them.
#include "input/host_keymap.hpp"
#include "telnet/tls_trust.hpp"
#include "util/fingerprint.hpp"
#include "util/strings.hpp"

#include "frontend/motif/motif_dialogs.hpp"
#include "frontend/motif/motif_keys.hpp"
#include "frontend/motif/motif_util.hpp"

#include <Xm/ComboBox.h>
#include <Xm/Label.h>
#include <Xm/List.h>
#include <Xm/PushB.h>
#include <Xm/Text.h>
#include <Xm/TextF.h>
#include <X11/XKBlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <memory>

namespace em34xx::motif {

namespace {

// --- Shared helpers -----------------------------------------------------------

// Break long lines at spaces: Motif labels do not wrap.
std::string wrap_text(const std::string& text, size_t width = 72) {
    std::string out;
    size_t line_start = 0, last_space = std::string::npos;
    for (char c : text) {
        out += c;
        if (c == '\n') {
            line_start = out.size();
            last_space = std::string::npos;
            continue;
        }
        if (c == ' ') last_space = out.size() - 1;
        if (out.size() - line_start > width && last_space != std::string::npos && last_space > line_start) {
            out[last_space] = '\n';
            line_start = last_space + 1;
            last_space = std::string::npos;
        }
    }
    return out;
}

// "Subject:" and its value on one line, the values lined up (XmText's tab
// stops are every eight columns, too close for the longest name). The value
// is network text: no control characters.
std::string field_line(const char* name, const std::string& value) {
    std::string line = name;
    line.resize(std::max<size_t>(line.size() + 1, 15), ' ');
    return line + printable(value) + "\n";
}

std::string certificate_text(const telnet::PeerCertificate& c) {
    std::string t;
    t += field_line("Subject:", c.subject);
    t += field_line("Issuer:", c.issuer);
    t += field_line("Valid from:", c.valid_from.empty() ? std::string("?") : c.valid_from);
    t += field_line("Valid until:", c.expires + (c.expired ? "  (EXPIRED)" : ""));
    t += field_line("SHA-256:", c.have_digest ? format_sha256_fingerprint(c.sha256) : std::string("unavailable"));
    t += field_line("Verification:", c.chain_ok ? std::string("OK") : "failed: " + c.chain_error);
    // Validity period and revocation, apart from trust: a pin does not
    // settle these.
    for (const std::string& e : telnet::tls_validity_errors(c)) t += field_line("NOT VALID:", e);
    if (!c.revoked)
        t += field_line("Revocation:", c.revocation_checked
                                           ? std::string("not revoked")
                                           : "not checked" + (c.revocation_note.empty()
                                                                  ? std::string()
                                                                  : " (" + c.revocation_note + ")"));
    return t;
}

// A read-only text for certificate details: as text_view(), but long lines
// wrap (XmText wraps only without a horizontal scroll bar).
Widget details_view(Widget parent, const std::string& value, int rows, const char* name) {
    Arg args[7];
    int n = 0;
    XtSetArg(args[n], XmNeditMode, XmMULTI_LINE_EDIT); ++n;
    XtSetArg(args[n], XmNeditable, False); ++n;
    XtSetArg(args[n], XmNcursorPositionVisible, False); ++n;
    XtSetArg(args[n], XmNrows, short(rows)); ++n;
    XtSetArg(args[n], XmNcolumns, short(110)); ++n;
    XtSetArg(args[n], XmNwordWrap, True); ++n;
    XtSetArg(args[n], XmNscrollHorizontal, False); ++n;
    Widget t = XmCreateScrolledText(parent, const_cast<char*>(name), args, n);
    XmTextSetString(t, const_cast<char*>(value.c_str()));
    XtManageChild(t);
    return t;
}

// The headline of a trust prompt: Motif's warning symbol beside the text.
void warning_headline(Widget parent, const std::string& text) {
    Widget row = hbox(parent, "headline", 12);
    Pixel fg = 0, bg = 0;
    XtVaGetValues(row, XmNforeground, &fg, XmNbackground, &bg, NULL);
    Pixmap pm = XmGetPixmap(XtScreen(row), const_cast<char*>("xm_warning"), fg, bg);
    if (pm != XmUNSPECIFIED_PIXMAP)
        XtVaCreateManagedWidget("icon", xmLabelWidgetClass, row, XmNlabelType, XmPIXMAP, XmNlabelPixmap, pm,
                                NULL);
    label(row, wrap_text(text));
}

void beep() {
    if (ui().dpy) XBell(ui().dpy, 0);
}

// --- Keymap editor helpers ---------------------------------------------------

void mods_flags(const std::string& mods, bool& shift, bool& ctrl, bool& alt, bool& any) {
    shift = ctrl = alt = any = false;
    for (const std::string& w : split_words(to_lower(mods))) {
        if (w == "*" || w == "any") any = true;
        else if (w.find("shift") != std::string::npos) shift = true;
        else if (w.find("ctrl") != std::string::npos || w == "control") ctrl = true;
        else if (w.find("alt") != std::string::npos) alt = true;
    }
}

const char* const kKeyboards[] = {"Both", "122-key", "Enhanced"};
const char* const kKeyboardValues[] = {"", "122", "enhanced"};

// An editable drop-down (XmComboBox, XmDROP_DOWN_COMBO_BOX): one of
// `items` or any text.
Widget editable_combo(Widget parent, const std::vector<std::string>& items, const std::string& value, int columns,
                      const char* name) {
    std::vector<XmString> strs;
    strs.reserve(items.size());
    for (const std::string& s : items)
        strs.push_back(XmStringGenerate(const_cast<char*>(s.c_str()), const_cast<char*>(XmFONTLIST_DEFAULT_TAG),
                                        XmCHARSET_TEXT, nullptr));
    Arg args[5];
    int n = 0;
    XtSetArg(args[n], XmNcomboBoxType, XmDROP_DOWN_COMBO_BOX); ++n;
    XtSetArg(args[n], XmNitems, strs.data()); ++n;
    XtSetArg(args[n], XmNitemCount, int(strs.size())); ++n;
    XtSetArg(args[n], XmNvisibleItemCount, 15); ++n;
    XtSetArg(args[n], XmNcolumns, short(columns)); ++n;
    Widget combo = XmCreateComboBox(parent, const_cast<char*>(name), args, n);
    for (XmString s : strs) XmStringFree(s);
    XtManageChild(combo);
    Widget text = nullptr;
    XtVaGetValues(combo, XmNtextField, &text, NULL);
    if (text) XmTextFieldSetString(text, const_cast<char*>(value.c_str()));
    return combo;
}

std::string combo_text(Widget combo) {
    Widget text = nullptr;
    XtVaGetValues(combo, XmNtextField, &text, NULL);
    return text ? field_text(text) : std::string();
}

void set_combo_text(Widget combo, const std::string& value) {
    Widget text = nullptr;
    XtVaGetValues(combo, XmNtextField, &text, NULL);
    if (text) XmTextFieldSetString(text, const_cast<char*>(value.c_str()));
}

// Keycode -> HID usage by XKB key name (as Screen::build_keymap() does),
// and the modifier masks that the Shift, Ctrl and Alt keys set.
struct KeyTable {
    std::array<uint16_t, 256> hid{};
    unsigned shift_mask = ShiftMask, ctrl_mask = ControlMask, alt_mask = 0;
};

KeyTable read_key_table(Display* dpy) {
    KeyTable t;
    int opcode = 0, event = 0, err = 0, major = XkbMajorVersion, minor = XkbMinorVersion;
    if (!XkbQueryExtension(dpy, &opcode, &event, &err, &major, &minor)) return t;
    XkbDescPtr xkb = XkbGetMap(dpy, XkbModifierMapMask, XkbUseCoreKbd);
    if (!xkb) return t;
    if (XkbGetNames(dpy, XkbKeyNamesMask | XkbKeyAliasesMask, xkb) == Success && xkb->names && xkb->names->keys) {
        for (int kc = xkb->min_key_code; kc <= xkb->max_key_code && kc < 256; ++kc) {
            const char* name = xkb->names->keys[kc].name;
            if (!name[0]) continue;
            uint32_t hid = hid_from_xkb_name(name);
            for (int a = 0; !hid && a < xkb->names->num_key_aliases; ++a) {
                const XkbKeyAliasRec& al = xkb->names->key_aliases[a];
                if (std::strncmp(al.real, name, XkbKeyNameLength) == 0) hid = hid_from_xkb_name(al.alias);
            }
            t.hid[size_t(kc)] = uint16_t(hid);
            const unsigned mods = xkb->map && xkb->map->modmap ? xkb->map->modmap[kc] : 0;
            const uint8_t bit = host_modifier_bit(hid);
            if (bit & (kModLShift | kModRShift)) t.shift_mask |= mods;
            if (bit & (kModLCtrl | kModRCtrl)) t.ctrl_mask |= mods;
            if (bit & (kModLAlt | kModRAlt)) t.alt_mask |= mods;
        }
    }
    XkbFreeKeyboard(xkb, 0, True);
    if (!t.alt_mask) t.alt_mask = Mod1Mask;   // no Alt key bound: the usual binding
    return t;
}

// The key capture box: click it, then press a key. While it has the focus
// every key is taken, Tab and Escape included: the handler runs before
// Motif's traversal and translations and stops them. Click elsewhere to
// leave it.
struct KeyCapture {
    Widget box = nullptr;
    KeyTable keys;
    std::function<void(uint32_t hid, bool shift, bool ctrl, bool alt)> on_key;
};

void capture_key_handler(Widget, XtPointer data, XEvent* ev, Boolean* continue_to_dispatch) {
    *continue_to_dispatch = False;
    if (ev->type != KeyPress) return;
    auto* c = static_cast<KeyCapture*>(data);
    const XKeyEvent& k = ev->xkey;
    const uint32_t hid = k.keycode < 256 ? c->keys.hid[k.keycode] : 0;
    if (!hid || !c->on_key) return;
    guarded(c->box, [&] {
        c->on_key(hid, (k.state & c->keys.shift_mask) != 0, (k.state & c->keys.ctrl_mask) != 0,
                  (k.state & c->keys.alt_mask) != 0);
    });
}

bool entry_dialog(Widget owner, KeymapEntry& entry) {
    Dialog d(owner, "Key Mapping", "keyMapping");
    Widget c = d.content();

    Widget row = hbox(c, "captureRow");
    label(row, "Press the PC key:");
    auto cap = std::make_unique<KeyCapture>();
    cap->keys = read_key_table(ui().dpy);
    {
        XmStr s("(click here, then press a key)");
        cap->box = XtVaCreateManagedWidget("capture", xmPushButtonWidgetClass, row, XmNlabelString, (XmString)s,
                                           XmNwidth, 320, XmNrecomputeSize, False, XmNhighlightThickness, 3,
                                           XmNmarginHeight, 8, XmNtraversalOn, True, NULL);
    }
    Widget capture_box = cap->box;
    XtInsertEventHandler(capture_box, KeyPressMask | KeyReleaseMask, False, capture_key_handler, cap.get(),
                         XtListHead);
    // A click gives it the keyboard.
    on(capture_box, XmNarmCallback, [capture_box] { XmProcessTraversal(capture_box, XmTRAVERSE_CURRENT); });

    row = hbox(c, "hostRow");
    label(row, "or choose the PC key:");
    std::vector<std::string> host_names;
    for (uint32_t hid = 0x04; hid <= 0xE7; ++hid) {
        const std::string n = host_key_name(hid);
        if (n.rfind("0x", 0) != 0) host_names.push_back(n);
    }
    Widget host = editable_combo(row, host_names, entry.host, 18, "host");

    row = hbox(c, "modsRow");
    label(row, "Modifiers:");
    bool o_shift, o_ctrl, o_alt, o_any;
    mods_flags(entry.mods, o_shift, o_ctrl, o_alt, o_any);
    Widget shift = toggle(row, "Shift", o_shift, "shift");
    Widget ctrl = toggle(row, "Ctrl", o_ctrl, "ctrl");
    Widget alt = toggle(row, "Alt", o_alt, "alt");
    Widget any = toggle(row, "Any modifiers", o_any, "any");

    row = hbox(c, "toRow");
    label(row, "Terminal key:");
    std::vector<std::string> targets = {"none", "positional"};
    for (const std::string& f : terminal_function_names()) targets.push_back(f);
    Widget to = editable_combo(row, targets, entry.to, 18, "to");

    int kb_index = 0;
    for (int i = 0; i < 3; ++i)
        if (to_lower(entry.keyboard) == kKeyboardValues[i] || (i == 0 && to_lower(entry.keyboard) == "both"))
            kb_index = i;
    Widget keyboard = option_menu(c, "Keyboard:", {kKeyboards[0], kKeyboards[1], kKeyboards[2]}, kb_index, nullptr,
                                  "keyboard");
    Widget tap = toggle(c, "Tap", entry.tap, "tap");

    cap->on_key = [&](uint32_t hid, bool sh, bool ct, bool al) {
        const uint8_t own = host_modifier_bit(hid);
        // A modifier pressed on its own is the key itself, without modifiers.
        const bool m_shift = sh && !(own & (kModLShift | kModRShift));
        const bool m_ctrl = ct && !(own & (kModLCtrl | kModRCtrl));
        const bool m_alt = al && !(own & (kModLAlt | kModRAlt));
        const std::string name = host_key_name(hid);
        set_combo_text(host, name);
        set_toggle(shift, m_shift);
        set_toggle(ctrl, m_ctrl);
        set_toggle(alt, m_alt);
        set_label(capture_box,
                  (m_ctrl ? "Ctrl+" : "") + std::string(m_alt ? "Alt+" : "") + (m_shift ? "Shift+" : "") + name);
    };

    KeymapEntry result = entry;
    d.set_cancel_result(0);
    d.add_button(
        "OK", 1,
        [&] {
            KeymapEntry e = entry;
            e.host = trim(combo_text(host));
            e.to = trim(combo_text(to));
            if (toggle_state(shift) == o_shift && toggle_state(ctrl) == o_ctrl && toggle_state(alt) == o_alt &&
                toggle_state(any) == o_any) {
                e.mods = entry.mods;   // keep left/right detail the boxes cannot show
            } else {
                std::string m;
                if (toggle_state(shift)) m += "shift ";
                if (toggle_state(ctrl)) m += "ctrl ";
                if (toggle_state(alt)) m += "alt ";
                if (toggle_state(any)) m += "*";
                e.mods = trim(m);
            }
            const int kb = option_index(keyboard);
            e.keyboard = kb > 0 && kb < 3 ? kKeyboardValues[kb] : "";
            e.tap = toggle_state(tap);
            std::string error;
            if (!check_keymap_entry(e, error)) {
                error_box(d.shell(), error);
                return false;
            }
            result = e;
            return true;
        },
        true);
    d.add_button("Cancel", 0);
    d.set_initial_focus(capture_box);
    if (d.run() != 1) return false;
    entry = result;
    return true;
}

// A cell padded to `width` characters (the list is monospaced; the names
// are ASCII).
std::string pad_cell(const std::string& s, size_t width) {
    std::string out = printable(s);
    if (out.size() < width) out.append(width - out.size(), ' ');
    return out;
}

} // namespace

// --- Trust prompts ------------------------------------------------------------

telnet::TlsTrustDecision trust_dialog(Widget owner, const telnet::TlsTrustRequest& r, const std::string& profile) {
    Dialog d(owner, "Untrusted Certificate", "untrustedCertificate");
    std::string text = format("The server certificate of %s:%u (session %u) is not trusted",
                              printable(r.host).c_str(), unsigned(r.port), r.station + 1);
    text += r.problem == telnet::TlsTrustProblem::PinMismatch
                ? ": it does not match the certificate saved in this profile."
                : ". Someone may be intercepting the connection; connect only if you know this certificate.";
    warning_headline(d.content(), text);
    std::string details = field_line("Reason:", r.reason) + "\n" + certificate_text(r.peer);
    details += "\nTrust Permanently stores the SHA-256 in the profile \"" + printable(profile) +
               "\"; only this certificate is accepted afterwards.";
    details_view(d.content(), details, 12, "details");
    d.set_cancel_result(int(telnet::TlsTrustDecision::Reject));
    Widget stop = d.add_button("Stop", int(telnet::TlsTrustDecision::Reject), nullptr, true);
    d.add_button("Connect", int(telnet::TlsTrustDecision::AcceptOnce));
    d.add_button("Trust Permanently", int(telnet::TlsTrustDecision::AcceptPermanently));
    d.set_initial_focus(stop);
    beep();
    const int result = d.run();
    if (result == int(telnet::TlsTrustDecision::AcceptOnce)) return telnet::TlsTrustDecision::AcceptOnce;
    if (result == int(telnet::TlsTrustDecision::AcceptPermanently))
        return telnet::TlsTrustDecision::AcceptPermanently;
    return telnet::TlsTrustDecision::Reject;
}

bool certificate_invalid_dialog(Widget owner, const telnet::TlsTrustRequest& r) {
    Dialog d(owner, "Certificate Not Valid", "certificateNotValid");
    Widget c = d.content();
    warning_headline(c, format("The server certificate of %s:%u (session %u) is not valid.",
                               printable(r.host).c_str(), unsigned(r.port), r.station + 1));
    label(c, "What is wrong with the certificate:");
    std::string errors;
    for (const std::string& e : r.errors) errors += printable(e) + "\n";
    if (errors.empty()) errors = printable(r.reason) + "\n";
    details_view(c, errors, 3, "errors");
    label(c, "The certificate the server sent:");
    details_view(c, certificate_text(r.peer), 8, "certificate");
    Widget understand =
        toggle(c, "I understand the risk and want to connect to this server anyway", false, "understand");
    d.set_cancel_result(0);
    Widget cancel = d.add_button("Cancel", 0, nullptr, true);
    Widget go = d.add_button("Connect Anyway", 1, [understand] { return toggle_state(understand); });
    set_sensitive(go, false);
    on(understand, XmNvalueChangedCallback, [understand, go] { set_sensitive(go, toggle_state(understand)); });
    d.set_initial_focus(cancel);
    beep();
    return d.run() == 1 && toggle_state(understand);
}

// --- Keymap editor ------------------------------------------------------------

bool keymap_dialog(Widget owner, KeymapFile& file_in) {
    KeymapFile file = file_in;
    Dialog d(owner, "Keymap", "keymap");
    Widget c = d.content();
    Widget row = hbox(c, "row", 10);
    XtVaSetValues(row, XmNentryVerticalAlignment, XmALIGNMENT_BEGINNING, NULL);
    Widget left = vbox(row, "entries", 2);
    Widget header = label(left, "", "header");
    Widget entries = list(left, 18, 72, false, "entryList");
    // Columns line up only in a monospaced font: the "mono" rendition of
    // motif_util's fallback resources (XmText's).
    for (Widget w : {header, entries})
        XtVaSetValues(w, XtVaTypedArg, XmNrenderTable, XmRString, "mono", 5, NULL);
    fit_list(entries, 72);
    // The header's text where the list's starts (its shadow and highlight).
    XtVaSetValues(header, XmNmarginWidth, 5, NULL);
    Widget column = vbox(row, "buttons", 4);
    Widget add = button(column, "Add...", nullptr, "add");
    Widget edit = button(column, "Edit...", nullptr, "edit");
    Widget remove = button(column, "Remove", nullptr, "remove");
    label(column, " ", "gap");
    Widget reset = button(column, "Reset to Default (PCOMM)", nullptr, "reset");
    Widget tn5250 = button(column, "Use tn5250 Layout", nullptr, "tn5250");
    Widget base = label(c, "", "base");

    auto fill = [&](int select) {
        static const char* const kHeads[] = {"PC key", "Modifiers", "Terminal key", "Keyboard", "Options"};
        std::vector<std::array<std::string, 5>> rows;
        for (const KeymapEntry& e : file.entries) {
            std::string opt;
            if (e.tap) opt += "tap ";
            if (!e.shift.empty()) opt += "shift " + e.shift + " ";
            if (!e.alt.empty()) opt += "alt " + e.alt;
            rows.push_back({e.host, e.mods.empty() ? std::string("-") : e.mods == "*" ? std::string("any") : e.mods,
                            e.to, e.keyboard.empty() ? std::string("both") : e.keyboard, trim(opt)});
        }
        std::array<size_t, 5> width{};
        for (size_t i = 0; i < 5; ++i) width[i] = std::strlen(kHeads[i]);
        for (const auto& r : rows)
            for (size_t i = 0; i < 5; ++i) width[i] = std::max(width[i], r[i].size());
        // Every line at least kLineWidth characters: the scrolled list
        // follows its widest line, and the dialog would change width on
        // every reset.
        constexpr size_t kLineWidth = 72;
        auto line = [&](const std::array<std::string, 5>& cells) {
            std::string s;
            for (size_t i = 0; i < 5; ++i) s += i + 1 < 5 ? pad_cell(cells[i], width[i] + 2) : printable(cells[i]);
            return pad_cell(s, kLineWidth);
        };
        set_label(header, line({kHeads[0], kHeads[1], kHeads[2], kHeads[3], kHeads[4]}));
        std::vector<std::string> items;
        items.reserve(rows.size());
        for (const auto& r : rows) items.push_back(line(r));
        set_list_items(entries, items);
        const int n = int(items.size());
        if (n > 0) select_list_item(entries, std::clamp(select, 0, n - 1));
        set_label(base, wrap_text(keymap_base_text(file.base), 90));
    };
    fill(0);
    auto current = [&] {
        const std::vector<int> sel = list_selection(entries);
        return sel.empty() ? -1 : sel.front();
    };
    Widget self = d.shell();
    auto edit_current = [&] {
        guarded(self, [&] {
            const int sel = current();
            if (sel < 0 || size_t(sel) >= file.entries.size()) return;
            if (entry_dialog(self, file.entries[size_t(sel)])) fill(sel);
        });
    };
    on(entries, XmNdefaultActionCallback, edit_current);
    on(edit, XmNactivateCallback, edit_current);
    on(add, XmNactivateCallback, [&] {
        guarded(self, [&] {
            KeymapEntry e;
            e.host = "F1";
            e.to = "f1";
            if (!entry_dialog(self, e)) return;
            file.entries.push_back(e);
            fill(int(file.entries.size()) - 1);
        });
    });
    on(remove, XmNactivateCallback, [&] {
        const int sel = current();
        if (sel < 0 || size_t(sel) >= file.entries.size()) return;
        file.entries.erase(file.entries.begin() + sel);
        fill(sel);
    });
    on(reset, XmNactivateCallback, [&] {
        guarded(self, [&] {
            if (!ask_yes_no(self, "Replace the keymap with the default IBM Personal Communications (PCOMM) layout?"))
                return;
            file = pcomm_keymap_file();
            fill(0);
        });
    });
    on(tn5250, XmNactivateCallback, [&] {
        guarded(self, [&] {
            if (!ask_yes_no(self, "Replace the keymap with the tn5250 layout?")) return;
            file = tn5250_keymap_file();
            fill(0);
        });
    });
    d.set_cancel_result(0);
    d.add_button("OK", 1, nullptr, true);
    d.add_button("Cancel", 0);
    d.set_initial_focus(entries);
    if (d.run() != 1) return false;
    file_in = file;
    return true;
}

} // namespace em34xx::motif
