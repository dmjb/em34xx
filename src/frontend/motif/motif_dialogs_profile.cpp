// SPDX-License-Identifier: GPL-3.0-or-later
// The profile dialogs of em34xx-motif: Connect to Profile, the profile
// editor, TLS Settings and Printer Settings. They follow em34xx-qt's
// (frontend/qt/qt_dialogs.cpp; docs/frontend-qt.md, "Dialogs") one for one.
#include "config/profile.hpp"
#include "config/settings.hpp"
#include "config/user_dirs.hpp"
#include "machine/model_info.hpp"
#include "models/model.hpp"
#include "pcl/font.hpp"
#include "telnet/telnet_config.hpp"
#include "telnet/tls_policy.hpp"
#include "telnet/tls_trust.hpp"
#include "tray/host_fonts.hpp"
#include "tray/paper.hpp"
#include "util/fingerprint.hpp"
#include "util/strings.hpp"
// X last: its macros (None, Status, Bool) would break the emulator's headers.
#include "frontend/motif/motif_dialogs.hpp"
#include "frontend/motif/motif_util.hpp"

#include <Xm/ComboBox.h>
#include <Xm/List.h>
#include <Xm/PushB.h>
#include <Xm/RowColumn.h>
#include <Xm/ToggleB.h>
#include <fontconfig/fontconfig.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace em34xx::motif {

namespace {

// --- Helpers ------------------------------------------------------------------

const TlsVersion kTlsVersions[] = {TlsVersion::Ssl3, TlsVersion::Tls1_0, TlsVersion::Tls1_1, TlsVersion::Tls1_2,
                                   TlsVersion::Tls1_3};
constexpr int kTlsVersionCount = int(sizeof kTlsVersions / sizeof kTlsVersions[0]);

std::string tls_version_label(TlsVersion v) {
    switch (v) {
    case TlsVersion::Ssl3: return "SSL 3.0 (broken)";
    case TlsVersion::Tls1_0: return "TLS 1.0 (legacy)";
    case TlsVersion::Tls1_1: return "TLS 1.1 (legacy)";
    case TlsVersion::Tls1_2: return "TLS 1.2";
    case TlsVersion::Tls1_3: return "TLS 1.3";
    case TlsVersion::Any: break;
    }
    return "?";
}

// Certificate details for a monospaced, read-only text: XmText has no tab
// stops, so the labels are padded to one column instead.
std::string certificate_text(const telnet::PeerCertificate& c) {
    auto line = [](const char* key, const std::string& value) {
        std::string k = key;
        k.resize(std::max<size_t>(k.size() + 1, 14), ' ');
        return k + printable(value) + "\n";
    };
    std::string t;
    t += line("Subject:", c.subject);
    t += line("Issuer:", c.issuer);
    t += line("Valid from:", c.valid_from.empty() ? std::string("?") : c.valid_from);
    t += line("Valid until:", c.expires + (c.expired ? "  (EXPIRED)" : ""));
    t += line("SHA-256:", c.have_digest ? format_sha256_fingerprint(c.sha256) : std::string("unavailable"));
    t += line("Verification:", c.chain_ok ? std::string("OK") : "failed: " + c.chain_error);
    // Validity period and revocation, apart from trust: a pin does not
    // settle these.
    for (const std::string& e : telnet::tls_validity_errors(c)) t += line("NOT VALID:", e);
    if (!c.revoked)
        t += line("Revocation:", c.revocation_checked
                                     ? std::string("not revoked")
                                     : "not checked" +
                                           (c.revocation_note.empty() ? std::string() : " (" + c.revocation_note + ")"));
    return t;
}

// Give a column of labels one width (the widest's), right-aligned, so that
// the fields beside them line up as in a form.
void align_labels(const std::vector<Widget>& labels) {
    Dimension widest = 0;
    for (Widget l : labels) {
        Dimension w = 0;
        XtVaGetValues(l, XmNwidth, &w, NULL);
        widest = std::max(widest, w);
    }
    for (Widget l : labels)
        XtVaSetValues(l, XmNrecomputeSize, False, XmNwidth, widest, XmNalignment, XmALIGNMENT_END, NULL);
}

// A row of a form: a label, then whatever the caller puts in the returned
// box. `label_out` gets the label (for align_labels).
Widget form_row(Widget parent, const std::string& text, Widget& label_out) {
    Widget row = hbox(parent, "row");
    label_out = label(row, text);
    return row;
}

// The items of an option menu made by option_menu(), replaced. `greyed`
// items are drawn in grey but stay selectable (em34xx-qt's model list:
// choosing one offers to import its ROM images). `changed` gets the index.
void fill_option(Widget opt, const std::vector<std::string>& items, int selected, const std::vector<bool>& greyed,
                 const std::function<void(int)>& changed) {
    Widget pulldown = nullptr;
    XtVaGetValues(opt, XmNsubMenuId, &pulldown, NULL);
    if (!pulldown) return;
    WidgetList kids = nullptr;
    Cardinal count = 0;
    XtVaGetValues(pulldown, XmNchildren, &kids, XmNnumChildren, &count, NULL);
    const std::vector<Widget> old(kids, kids + count);
    for (Widget w : old) {
        // Destruction may be deferred to the end of the current callback:
        // until then the item must not answer to an index.
        XtPointer data = nullptr;
        XtVaGetValues(w, XmNuserData, &data, NULL);
        if (intptr_t(data) == -1) continue;   // already on its way out
        XtVaSetValues(w, XmNuserData, (XtPointer)(intptr_t)-1, NULL);
        XtUnmanageChild(w);
        XtDestroyWidget(w);
    }
    auto cb = std::make_shared<std::function<void(int)>>(changed);
    Widget chosen = nullptr;
    for (size_t i = 0; i < items.size(); ++i) {
        XmStr s(items[i]);
        Widget b = XtVaCreateManagedWidget("item", xmPushButtonWidgetClass, pulldown, XmNlabelString, (XmString)s,
                                           XmNuserData, (XtPointer)(intptr_t)i, NULL);
        if (i < greyed.size() && greyed[i]) {
            Pixel grey = 0;
            XtVaGetValues(b, XmNbottomShadowColor, &grey, NULL);
            XtVaSetValues(b, XmNforeground, grey, NULL);
        }
        if (int(i) == selected || !chosen) chosen = b;
        on(b, XmNactivateCallback, [cb, i, b] {
            if (*cb) guarded(b, [&] { (*cb)(int(i)); });
        });
    }
    if (chosen) XtVaSetValues(opt, XmNmenuHistory, chosen, NULL);
}

// A non-editable drop-down list (XmComboBox): a long list (font families)
// scrolls where an option menu would run off the screen.
Widget drop_down(Widget parent, const std::vector<std::string>& items, int selected, int visible = 12) {
    std::vector<XmString> strs;
    strs.reserve(items.size());
    for (const std::string& s : items)
        strs.push_back(XmStringGenerate(const_cast<char*>(s.c_str()), const_cast<char*>(XmFONTLIST_DEFAULT_TAG),
                                        XmCHARSET_TEXT, nullptr));
    Widget c = XtVaCreateManagedWidget("dropDown", xmComboBoxWidgetClass, parent, XmNcomboBoxType, XmDROP_DOWN_LIST,
                                       XmNitems, strs.data(), XmNitemCount, int(strs.size()), XmNvisibleItemCount,
                                       std::min<int>(visible, std::max<int>(1, int(strs.size()))), NULL);
    for (XmString s : strs) XmStringFree(s);
    if (selected >= 0 && size_t(selected) < items.size()) {
        XmStr s(items[size_t(selected)]);
        XmComboBoxSelectItem(c, s);
    }
    return c;
}

// The 0-based position chosen in a drop_down(), -1 for none.
int drop_down_index(Widget c) {
    Widget l = nullptr;
    XtVaGetValues(c, XmNlist, &l, NULL);
    if (!l) return -1;
    int* pos = nullptr;
    int n = 0;
    int out = -1;
    if (XmListGetSelectedPos(l, &pos, &n)) {
        if (n > 0) out = pos[0] - 1;
        XtFree(reinterpret_cast<char*>(pos));
    }
    return out;
}

// The font families installed here, sorted, from fontconfig (em34xx-qt
// lists QFontDatabase::families()).
std::vector<std::string> font_families() {
    std::set<std::string> names;
    FcConfig* config = FcInitLoadConfigAndFonts();
    if (!config) return {};
    FcPattern* pat = FcPatternCreate();
    FcObjectSet* os = FcObjectSetBuild(FC_FAMILY, static_cast<char*>(nullptr));
    if (FcFontSet* fs = FcFontList(config, pat, os)) {
        for (int i = 0; i < fs->nfont; ++i) {
            FcChar8* family = nullptr;
            // The first family name (the others are localized or alternates).
            // A name with a leading dot is a system-private face (macOS),
            // which Qt does not list either.
            if (FcPatternGetString(fs->fonts[i], FC_FAMILY, 0, &family) == FcResultMatch && family &&
                family[0] != '.')
                names.insert(reinterpret_cast<const char*>(family));
        }
        FcFontSetDestroy(fs);
    }
    FcObjectSetDestroy(os);
    FcPatternDestroy(pat);
    FcConfigDestroy(config);
    std::vector<std::string> out(names.begin(), names.end());
    std::stable_sort(out.begin(), out.end(),
                     [](const std::string& a, const std::string& b) { return to_lower(a) < to_lower(b); });
    return out;
}

// --- TLS settings -----------------------------------------------------------------

// A certificate fetch runs on its own thread and the dialog may close
// first. The thread fills the result under `mu`; the UI thread polls it
// (Xt is not thread-safe). `wanted`, read and written on the UI thread
// only, is false once the dialog is gone or another fetch started.
struct FetchJob {
    std::mutex mu;
    bool done = false;
    bool ok = false;
    telnet::PeerCertificate peer;
    std::string error;
    bool wanted = true;
};

struct FetchWidgets {
    Widget cert, fetch, hash, hash_edit;
};

// Forgets the running fetch when the dialog closes, however it closes
// (declared after the Dialog: runs before its widgets are destroyed).
struct FetchOwner {
    std::shared_ptr<FetchJob> job;
    void forget() {
        if (job) job->wanted = false;
    }
    ~FetchOwner() { forget(); }
};

void poll_fetch(const std::shared_ptr<FetchJob>& j, FetchWidgets w) {
    if (!j->wanted) return;
    bool done = false, ok = false;
    telnet::PeerCertificate peer;
    std::string error;
    {
        std::lock_guard<std::mutex> lock(j->mu);
        done = j->done;
        ok = j->ok;
        peer = j->peer;
        error = j->error;
    }
    if (!done) {
        after(100, [j, w] { poll_fetch(j, w); });
        return;
    }
    set_sensitive(w.fetch, true);
    if (ok) {
        set_field_text(w.cert, certificate_text(peer));
        if (peer.have_digest) {
            set_field_text(w.hash_edit, format_sha256_fingerprint(peer.sha256));
            XmToggleButtonSetState(w.hash, True, True);   // the radio box unsets the others
        }
    } else {
        set_field_text(w.cert, "Could not fetch the certificate:\n" + printable(error));
    }
}

// The session whose certificate Fetch reads: the first that uses TLS
// (session 1 when none does yet).
size_t tls_fetch_session(const Profile& p) {
    for (size_t i = 0; i < p.sessions.size(); ++i)
        if (p.sessions[i].used() && p.sessions[i].tls) return i;
    return 0;
}

// --- Profile editor -----------------------------------------------------------------

// One entry of the terminal type list: a variant of a model.
struct TerminalChoice {
    const Model* model;
    const ModelVariant* variant;
    bool ready;   // the model has its ROM images
};

std::string tls_summary(const Profile& p, const AppSettings& s) {
    std::string m;
    switch (p.tls_mode) {
    case ProfileTlsMode::System: m = "verify normally"; break;
    case ProfileTlsMode::AcceptAll: m = "accept all certificates (insecure)"; break;
    case ProfileTlsMode::Fingerprint: m = "accept the certificate " + p.tls_cert_sha256.substr(0, 23) + "..."; break;
    }
    TlsVersion v = s.tls_min_version;
    if (!p.tls_min_version.empty()) parse_tls_version(p.tls_min_version, v);
    return m + ", minimum " + tls_version_label(v);
}

} // namespace

// --- Printer settings -----------------------------------------------------------------

bool printer_settings_dialog(Widget owner, ProfilePrinter& p, size_t session, bool laserjet) {
    Dialog d(owner, format("Printer Settings: Session %zu", session + 1), "printerSettings");
    std::vector<Widget> labels;
    Widget l = nullptr;
    PaperStyle chosen = PaperStyle::Plain;
    parse_paper_style(p.paper, chosen);
    std::vector<std::string> papers;
    for (PaperStyle st : {PaperStyle::Plain, PaperStyle::GreenBar, PaperStyle::BlueBar})
        papers.push_back(paper_style_label(st));
    Widget row = form_row(d.content(), "Listing paper:", l);
    labels.push_back(l);
    Widget paper = option_menu(row, "", papers, int(chosen));

    std::vector<uint16_t> faces{pcl::kCourier};
    if (laserjet) faces = {pcl::kCourier, pcl::kLinePrinter, pcl::kCgTimes, pcl::kUnivers};
    auto field = [&p](uint16_t t) -> std::string& {
        return t == pcl::kLinePrinter ? p.line_printer
               : t == pcl::kCgTimes   ? p.cg_times
               : t == pcl::kUnivers   ? p.univers
                                      : p.courier;
    };
    const std::vector<std::string> families = font_families();
    struct FaceBox {
        uint16_t face;
        Widget box;
        std::vector<std::string> items;
    };
    std::vector<FaceBox> boxes;
    for (uint16_t t : faces) {
        // Default first (with the family it stands for), then the host's families.
        std::vector<std::string> items{format("Default (%s)", default_host_family(t))};
        items.insert(items.end(), families.begin(), families.end());
        int sel = 0;
        const std::string now = field(t);
        if (!now.empty()) {
            auto it = std::find(items.begin() + 1, items.end(), now);
            if (it == items.end()) {
                items.push_back(printable(now));   // not installed here
                sel = int(items.size()) - 1;
            } else {
                sel = int(it - items.begin());
            }
        }
        row = form_row(d.content(), format("%s font:", laserjet_font_name(t)), l);
        labels.push_back(l);
        Widget box = drop_down(row, items, sel);
        boxes.push_back(FaceBox{t, box, std::move(items)});
    }
    align_labels(labels);
    d.set_cancel_result(0);
    d.add_button("OK", 1, nullptr, true);
    d.add_button("Cancel", 0);
    if (d.run() != 1) return false;
    const int sel = option_index(paper);
    p.paper = paper_style_name(sel == 1 ? PaperStyle::GreenBar : sel == 2 ? PaperStyle::BlueBar : PaperStyle::Plain);
    for (const FaceBox& b : boxes) {
        const int i = drop_down_index(b.box);
        // An unchanged family that is not installed here stays as it was
        // (its entry is the printable form of the name).
        if (size_t(i) + 1 == b.items.size() && !field(b.face).empty() && b.items.back() == printable(field(b.face)))
            continue;
        field(b.face) = i <= 0 || size_t(i) >= b.items.size() ? std::string() : b.items[size_t(i)];
    }
    return true;
}

// --- TLS settings ---------------------------------------------------------------------

bool tls_settings_dialog(Widget owner, Profile& p, const AppSettings& s) {
    Dialog d(owner, "TLS Settings", "tlsSettings");
    FetchOwner fetching;
    Widget g = group(d.content(), "Server certificate");
    Widget radio = vbox(g, "radio", 0);
    XtVaSetValues(radio, XmNradioBehavior, True, XmNradioAlwaysOne, True, NULL);
    auto radio_toggle = [&](const char* text, bool set) {
        Widget t = toggle(radio, text, set);
        XtVaSetValues(t, XmNindicatorType, XmONE_OF_MANY, XmNalignment, XmALIGNMENT_BEGINNING, NULL);
        return t;
    };
    Widget system = radio_toggle("Verify normally (the system's certificate authorities and the host name)",
                                 p.tls_mode == ProfileTlsMode::System);
    Widget any = radio_toggle("Accept all certificates (insecure)", p.tls_mode == ProfileTlsMode::AcceptAll);
    Widget hash = radio_toggle("Accept only the certificate with this SHA-256 hash:",
                               p.tls_mode == ProfileTlsMode::Fingerprint);
    Widget hash_edit = text_field(g, p.tls_cert_sha256, 97, "hash");
    Widget fetch_row = hbox(g, "fetchRow");
    const size_t fs = tls_fetch_session(p);
    const ProfileSession src = p.session(fs);
    Widget fetch = button(fetch_row, "Fetch", nullptr, "fetch");
    label(fetch_row, src.used() ? printable(format("from %s:%u (session %zu)", src.host.c_str(), unsigned(src.port),
                                                   fs + 1))
                                : std::string("enter the session 1 host first"));
    set_sensitive(fetch, src.used());
    Widget cert = text_view(g, "", 9, 80, "certificate");
    auto enable = [hash, hash_edit] { set_sensitive(hash_edit, toggle_state(hash)); };
    enable();
    for (Widget r : {system, any, hash}) on(r, XmNvalueChangedCallback, enable);

    std::vector<std::string> versions{"Default (" + tls_version_label(s.tls_min_version) + ")"};
    int vsel = 0;
    for (int i = 0; i < kTlsVersionCount; ++i) {
        versions.push_back(tls_version_label(kTlsVersions[i]));
        TlsVersion v;
        if (!p.tls_min_version.empty() && parse_tls_version(p.tls_min_version, v) && v == kTlsVersions[i])
            vsel = i + 1;
    }
    Widget minver = option_menu(d.content(), "Minimum version:", versions, vsel);

    const FetchWidgets fw{cert, fetch, hash, hash_edit};
    on(fetch, XmNactivateCallback, [&, fw] {
        guarded(fw.fetch, [&] {
            fetching.forget();   // an earlier fetch still running
            fetching.job = std::make_shared<FetchJob>();
            TelnetConfig cfg;
            cfg.host = src.host;
            cfg.port = src.port;
            cfg.tls = true;
            cfg.tls_min_version = s.tls_min_version;
            const int mv = option_index(minver);
            if (mv > 0) cfg.tls_min_version = kTlsVersions[mv - 1];
            set_sensitive(fw.fetch, false);
            set_field_text(fw.cert,
                           printable(format("Connecting to %s:%u...", cfg.host.c_str(), unsigned(cfg.port))));
            const std::shared_ptr<FetchJob> j = fetching.job;
            std::thread([j, cfg] {
                telnet::PeerCertificate peer;
                std::string error;
                const bool ok = telnet::tls_fetch_certificate(cfg, peer, error);
                std::lock_guard<std::mutex> lock(j->mu);
                j->ok = ok;
                j->peer = peer;
                j->error = error;
                j->done = true;
            }).detach();
            after(100, [j, fw] { poll_fetch(j, fw); });
        });
    });

    Profile result = p;
    d.set_cancel_result(0);
    d.add_button(
        "OK", 1,
        [&] {
            Profile q = p;
            q.tls_mode = toggle_state(any)    ? ProfileTlsMode::AcceptAll
                         : toggle_state(hash) ? ProfileTlsMode::Fingerprint
                                              : ProfileTlsMode::System;
            q.tls_cert_sha256 = trim(field_text(hash_edit));
            Sha256Digest digest;
            if (!q.tls_cert_sha256.empty() && parse_sha256_fingerprint(q.tls_cert_sha256, digest))
                q.tls_cert_sha256 = format_sha256_fingerprint(digest);   // canonical form
            if (q.tls_mode == ProfileTlsMode::Fingerprint && !parse_sha256_fingerprint(q.tls_cert_sha256, digest)) {
                error_box(d.shell(), "Not a SHA-256 fingerprint.");
                return false;
            }
            const int mv = option_index(minver);
            q.tls_min_version = mv > 0 ? tls_version_name(kTlsVersions[mv - 1]) : "";
            result = q;
            return true;
        },
        true);
    d.add_button("Cancel", 0);
    const bool accepted = d.run() == 1;
    fetching.forget();
    if (!accepted) return false;
    p = result;
    return true;
}

// --- Profile editor ---------------------------------------------------------------------

bool profile_editor_dialog(Widget owner, Profile& p_in, ProfileEditMode mode, const AppSettings& s,
                           const UserDirs& dirs, const std::string& title) {
    Profile p = p_in;
    p.normalize();
    Dialog d(owner, printable(title), "profileEditor");
    Widget self = d.shell();

    // --- Terminal
    Widget terminal = group(d.content(), "Terminal");
    Widget tl1 = nullptr, tl2 = nullptr;
    Widget model = option_menu(form_row(terminal, "Terminal type:", tl1), "", {}, -1);
    Widget tube = option_menu(form_row(terminal, "CRT type:", tl2), "", {}, -1);
    align_labels({tl1, tl2});
    Widget crt = toggle(terminal, "Scan lines (CRT rendering)", p.crt);
    // A mouse on the pointing-device port (Profile::pointing_device): only
    // a terminal that has the port offers it.
    Widget mouse = toggle(terminal, "Enable mouse support", false);

    std::vector<TerminalChoice> choices;
    int model_sel = 0;   // the variant chosen (and the one to fall back to)
    std::vector<std::string> tube_ids;
    int tube_sel = 0;
    std::function<void(int)> model_changed;   // set below
    std::function<void()> follow_model;       // the session tabs follow the terminal (set below)
    // Every variant of every model that can be emulated, 3270 before 5250
    // and monochrome before colour (runnable_variants()), each naming its
    // protocol; one whose model lacks its ROM images is grey and says so.
    auto fill_models = [&](const std::string& select) {
        choices.clear();
        std::vector<std::string> items;
        std::vector<bool> greyed;
        int sel = 0;
        for (const TerminalVariant& t : runnable_variants()) {
            const Model* m = t.model;
            const ModelVariant& v = *t.variant;
            const bool ready = model_roms_ready(*m, dirs.roms(), &v);
            items.push_back("IBM " + v.id + " (" + variant_label(m->info(), v) +
                            (ready ? ")" : ", ROM images needed)"));
            greyed.push_back(!ready);
            if (v.id == select) sel = int(choices.size());
            choices.push_back(TerminalChoice{m, &v, ready});
        }
        fill_option(model, items, sel, greyed, [&](int i) { model_changed(i); });
        model_sel = sel;
    };
    // The tubes the selected variant can be shown with; a colour unit has
    // one, and the list says so.
    auto fill_tubes = [&](const std::string& select) {
        tube_ids.clear();
        const ModelVariant* v =
            model_sel >= 0 && size_t(model_sel) < choices.size() ? choices[size_t(model_sel)].variant : nullptr;
        std::vector<std::string> items;
        int at = 0;
        if (v)
            for (size_t k = 0; k < v->phosphors.size(); ++k) {
                items.push_back(v->phosphors[k].label);
                tube_ids.push_back(v->phosphors[k].id);
                if (v->phosphors[k].id == select) at = int(k);
            }
        if (items.empty()) items.push_back(v ? "Colour" : "");
        tube_sel = tube_ids.empty() ? 0 : at;
        fill_option(tube, items, tube_sel, {}, [&](int i) {
            tube_sel = i;
            p.phosphor = tube_sel >= 0 && size_t(tube_sel) < tube_ids.size() ? tube_ids[size_t(tube_sel)] : "";
        });
        set_sensitive(tube, !tube_ids.empty());
    };
    auto selected_tube = [&]() -> std::string {
        return tube_sel >= 0 && size_t(tube_sel) < tube_ids.size() ? tube_ids[size_t(tube_sel)] : std::string();
    };
    // The mouse box follows the terminal type: a type without the port
    // takes no mouse.
    auto fit_mouse = [&] {
        const Model* m =
            model_sel >= 0 && size_t(model_sel) < choices.size() ? choices[size_t(model_sel)].model : nullptr;
        const bool port = m && pointing_device_error(m->info(), "mouse").empty();
        if (!port) p.pointing_device.clear();
        set_sensitive(mouse, port);
        set_toggle(mouse, port && p.pointing_device == "mouse");
    };
    model_changed = [&](int sel) {
        if (sel < 0 || size_t(sel) >= choices.size()) return;
        // The tube carries over when the new variant has it too.
        const std::string keep = p.phosphor;
        const TerminalChoice choice = choices[size_t(sel)];
        if (choice.ready) {
            model_sel = sel;
            fill_tubes(keep);
            p.phosphor = selected_tube();
            fit_mouse();
            if (follow_model) follow_model();
            return;
        }
        // A model without its ROM images: say which files, offer to import
        // them, and go back when they are still not there. Once the menu
        // has finished with the choice: it records the item chosen after
        // this callback, and the items are rebuilt.
        const std::string back = choices[size_t(model_sel)].variant->id;
        after(0, [&, choice, keep, back] {
            if (!d.is_open()) return;
            guarded(self, [&] {
                const bool ok = ensure_model_roms(self, dirs, *choice.model, "", choice.variant);
                fill_models(ok ? choice.variant->id : back);   // an import can ready several models
                fill_tubes(keep);
                p.phosphor = selected_tube();
                fit_mouse();
                if (follow_model) follow_model();
            });
        });
    };
    fill_models(p.variant);
    fill_tubes(p.phosphor);
    fit_mouse();
    on(mouse, XmNvalueChangedCallback, [&] { p.pointing_device = toggle_state(mouse) ? "mouse" : std::string(); });

    // --- Sessions: a tab per session of the terminal (and one per used
    // session past them, so that it can be cleared) over one set of fields.
    // The tabs are a row of toggle buttons without indicators, one set.
    Widget sessions = group(d.content(), "Sessions");
    Widget tabs = hbox(sessions, "tabs", 0);
    Widget hl = nullptr, dl = nullptr;
    Widget row1 = form_row(sessions, "Host (optional):", hl);
    Widget host = text_field(row1, "", 28, "host");
    label(row1, "Port:");
    Widget port = text_field(row1, "", 6, "port");
    XtVaSetValues(port, XmNmaxLength, 5, NULL);
    Widget row2 = form_row(sessions, "Device name (optional):", dl);
    Widget dev = text_field(row2, "", 12, "device");
    XtVaSetValues(dev, XmNmaxLength, 10, NULL);
    Widget use_tls = toggle(row2, "Use TLS", false);
    align_labels({hl, dl});

    Widget tls_summary_label = label(d.content(), " ");
    Widget tls_row = hbox(d.content(), "tlsRow");
    Widget tls_button = button(tls_row, "TLS Settings...", nullptr);
    Widget printer_button = button(tls_row, "Printer Settings...", nullptr);

    size_t session = 0;     // the session the fields show (its tab)
    bool showing = false;   // filling the fields or the tabs, not the user
    std::vector<Widget> tab_buttons;
    // Session `session` into the fields.
    auto show_session = [&] {
        showing = true;
        const ProfileSession& ps = p.session(session);
        set_field_text(host, ps.host);
        set_field_text(port, ps.used() || session == 0 ? std::to_string(ps.port) : std::string());
        set_field_text(dev, ps.device_name);
        set_toggle(use_tls, ps.tls);
        // em34xx-qt's placeholder ("optional") in the label.
        set_label(hl, session > 0 ? "Host (optional):" : "Host:");
        showing = false;
    };
    // The fields into session `session`; false (with a message unless
    // quiet) when the port is invalid.
    auto store_session = [&](bool quiet) {
        ProfileSession ss = p.session(session);
        ss.host = trim(field_text(host));
        ss.device_name = trim(field_text(dev));
        ss.tls = toggle_state(use_tls);
        const std::string pt = trim(field_text(port));
        uint64_t v = 0;
        if (pt.empty()) v = ss.tls ? 992 : 23;
        else if (!parse_uint(pt, v) || v == 0 || v > 65535) {
            if (!quiet) error_box(self, format("Session %zu: the port must be a number from 1 to 65535.", session + 1));
            return false;
        }
        ss.port = uint16_t(v);
        if (ss.used() || session < p.sessions.size()) p.session(session) = ss;
        return true;
    };
    auto update_tls = [&] {
        store_session(true);
        std::string which;
        for (size_t i = 0; i < p.sessions.size(); ++i)
            if (p.sessions[i].used() && p.sessions[i].tls)
                which += which.empty() ? format("session %zu", i + 1) : format(", %zu", i + 1);
        set_sensitive(tls_button, !which.empty());
        // A space rather than nothing: the row keeps its height.
        set_label(tls_summary_label,
                  which.empty() ? std::string(" ") : printable("TLS for " + which + ": " + tls_summary(p, s) + "."));
    };
    // Printer Settings is for a session that can be the printer (twinax units).
    auto update_printer = [&] { set_sensitive(printer_button, p.session_kind(session) != SessionKind::Display); };
    auto select_tab = [&](size_t i) {
        for (size_t k = 0; k < tab_buttons.size(); ++k) set_toggle(tab_buttons[k], k == i);
    };
    std::function<void(size_t)> tab_chosen;
    // The tabs follow the terminal's sessions.
    auto fill_sessions = [&] {
        showing = true;
        for (Widget w : tab_buttons) {
            XtUnmanageChild(w);
            XtDestroyWidget(w);
        }
        tab_buttons.clear();
        const size_t n = p.session_slots();
        for (size_t i = 0; i < n; ++i) {
            Widget t = toggle(tabs, format("Session %zu", i + 1), false, "tab");
            XtVaSetValues(t, XmNindicatorOn, XmINDICATOR_NONE, XmNshadowThickness, 2, XmNmarginWidth, 8, NULL);
            on(t, XmNvalueChangedCallback, [&, i] {
                if (!showing) tab_chosen(i);
            });
            tab_buttons.push_back(t);
        }
        if (session >= n) session = 0;
        select_tab(session);
        showing = false;
        show_session();
    };
    tab_chosen = [&](size_t sel) {
        guarded(self, [&] {
            // A click on the open tab leaves it open; the tab stays while
            // its port is not a number.
            if (sel == session || !store_session(false)) {
                select_tab(session);
                return;
            }
            session = sel;
            select_tab(session);
            show_session();
            update_tls();
            update_printer();
        });
    };
    // The fields into p; false (with a message) when a port is invalid.
    auto read = [&](bool quiet) {
        if (model_sel >= 0 && size_t(model_sel) < choices.size()) {
            p.model = choices[size_t(model_sel)].model->info().name;
            p.variant = choices[size_t(model_sel)].variant->id;
            p.phosphor = selected_tube();
        }
        p.crt = toggle_state(crt);
        return store_session(quiet);
    };
    follow_model = [&] {
        read(true);
        fill_sessions();
        update_tls();
        update_printer();
    };
    fill_sessions();
    update_tls();
    update_printer();
    on(use_tls, XmNvalueChangedCallback, [&] {
        if (showing) return;
        // The session's conventional port changes along with TLS.
        const bool tls_on = toggle_state(use_tls);
        const std::string pt = trim(field_text(port));
        if (pt == (tls_on ? "23" : "992")) {
            showing = true;
            set_field_text(port, tls_on ? "992" : "23");
            showing = false;
        }
        update_tls();
    });
    on(host, XmNvalueChangedCallback, [&] {
        if (!showing) update_tls();
    });
    on(tls_button, XmNactivateCallback, [&] {
        guarded(self, [&] {
            read(true);
            if (tls_settings_dialog(self, p, s)) update_tls();
        });
    });
    on(printer_button, XmNactivateCallback, [&] {
        guarded(self, [&] {
            read(true);
            const Model* m = find_model(p.model);
            printer_settings_dialog(self, p.session(session).printer, session, m && m->info().laserjet_printer);
        });
    });

    d.set_cancel_result(0);
    d.add_button(
        mode == ProfileEditMode::Connect ? "Connect" : mode == ProfileEditMode::Save ? "Save" : "OK", 1,
        [&] {
            if (!read(false)) return false;
            const std::string why = p.validate();
            if (!why.empty()) {
                error_box(self, printable(why));
                return false;
            }
            return true;
        },
        true);
    d.add_button("Cancel", 0);
    d.set_initial_focus(host);
    if (d.run() != 1) return false;
    p_in = p;
    return true;
}

// --- Profile manager --------------------------------------------------------------------

std::string profile_manager_dialog(Widget owner, const UserDirs& dirs, const AppSettings& s) {
    Dialog d(owner, "Connect to Profile", "profileManager");
    Widget self = d.shell();
    Widget body = hbox(d.content(), "body", 10);
    XtVaSetValues(body, XmNentryVerticalAlignment, XmALIGNMENT_BEGINNING, NULL);
    Widget names_list = list(body, 14, 34);
    // The list shrinks to its items when they change: em34xx-qt's minimum
    // size (280 x 260), kept after every fill below.
    auto size_list = [names_list] {
        XtVaSetValues(names_list, XmNwidth, Dimension(260), NULL);
        XtVaSetValues(XtParent(names_list), XmNheight, Dimension(280), NULL);
    };
    Widget column = vbox(body, "column", 4);
    std::vector<std::string> names;
    std::string chosen;

    auto selected = [&]() -> std::string {
        const std::vector<int> sel = list_selection(names_list);
        return !sel.empty() && size_t(sel[0]) < names.size() ? names[size_t(sel[0])] : std::string();
    };
    std::vector<Widget> need_selection;
    auto fit_buttons = [&] {
        const bool any = !selected().empty();
        for (Widget b : need_selection) set_sensitive(b, any);
    };
    auto fill = [&](const std::string& select) {
        names = dirs.list_profiles();
        std::vector<std::string> shown;
        int sel = names.empty() ? -1 : 0;
        for (size_t i = 0; i < names.size(); ++i) {
            shown.push_back(printable(names[i]));
            if (names[i] == select) sel = int(i);
        }
        set_list_items(names_list, shown);
        size_list();
        select_list_item(names_list, sel);
        fit_buttons();
    };

    button(column, "New...", [&] {
        std::string name = dirs.unique_profile_name("New Profile");
        if (!name_dialog(self, "New Profile", "Name of the new profile:", name)) return;
        std::string why;
        if (!UserDirs::valid_profile_name(name, why)) {
            error_box(self, printable(why));
            return;
        }
        if (dirs.profile_exists(name)) {
            error_box(self, "A profile named \"" + printable(name) + "\" already exists.");
            return;
        }
        Profile p;
        // A new profile is for a terminal that can run.
        const StartModel start = choose_start_model(p.model, dirs.roms());
        if (start.model) {
            p.model = start.model->info().name;
            if (start.variant) p.variant = start.variant->id;
        }
        if (!profile_editor_dialog(self, p, ProfileEditMode::Save, s, dirs, "New Profile: " + name)) return;
        std::string error;
        if (!save_profile(dirs.profile_path(name), p, error)) error_box(self, printable(error));
        fill(name);
    });
    Widget edit = button(column, "Edit...", [&] {
        const std::string sel = selected();
        if (sel.empty()) return;
        Profile p;
        std::string error;
        if (!load_profile(dirs.profile_path(sel), p, error)) {
            error_box(self, printable(error));
            return;
        }
        if (!profile_editor_dialog(self, p, ProfileEditMode::Save, s, dirs, "Profile: " + sel)) return;
        if (!save_profile(dirs.profile_path(sel), p, error)) error_box(self, printable(error));
    });
    Widget rename = button(column, "Rename...", [&] {
        const std::string sel = selected();
        if (sel.empty()) return;
        std::string name = sel;
        if (!name_dialog(self, "Rename Profile", "New name:", name) || name == sel) return;
        std::string error;
        if (!dirs.rename_profile(sel, name, error)) error_box(self, printable(error));
        fill(name);
    });
    Widget copy = button(column, "Copy", [&] {
        const std::string sel = selected();
        if (sel.empty()) return;
        const std::string name = dirs.unique_profile_name(sel + " (copy)");
        std::string error;
        if (!dirs.copy_profile(sel, name, error)) error_box(self, printable(error));
        fill(name);
    });
    Widget del = button(column, "Delete", [&] {
        const std::string sel = selected();
        if (sel.empty()) return;
        if (!ask_yes_no(self, "Delete the profile \"" + printable(sel) + "\"?")) return;
        std::string error;
        if (!dirs.delete_profile(sel, error)) error_box(self, printable(error));
        fill(std::string());
    });

    auto choose = [&] {
        chosen = selected();
        return !chosen.empty();
    };
    d.set_cancel_result(0);
    Widget connect = d.add_button("Connect", 1, choose, true);
    d.add_button("Close", 0);
    need_selection = {connect, edit, rename, copy, del};
    // A double click or Return on a profile connects it.
    on(names_list, XmNdefaultActionCallback, [&] {
        if (choose()) d.close(1);
    });
    on(names_list, XmNbrowseSelectionCallback, [&] { fit_buttons(); });
    fill(std::string());
    // Again once the dialog is laid out: managing it sizes the list to its
    // items.
    after(0, [&d, size_list] {
        if (d.is_open()) size_list();
    });
    d.set_initial_focus(names_list);
    if (d.run() != 1) return std::string();
    return chosen;
}

} // namespace em34xx::motif
