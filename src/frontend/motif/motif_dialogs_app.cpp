// SPDX-License-Identifier: GPL-3.0-or-later
// The application's own dialogs: ROM images, settings, About, the file
// association and the name prompt; em34xx-qt's (frontend/qt/qt_dialogs.cpp,
// docs/frontend-qt.md "Dialogs") in Motif.
#include "config/settings.hpp"
#include "config/user_dirs.hpp"
#include "em34xx_version.h"
#include "models/model.hpp"
#include "rom/romset.hpp"
#include "telnet/tls_policy.hpp"
#include "util/strings.hpp"
// X last: its macros (None, Status, Bool) would break the emulator's headers.
#include "frontend/motif/motif_dialogs.hpp"
#include "frontend/motif/motif_util.hpp"

#include <Xm/FileSB.h>
#include <Xm/List.h>
#include <Xm/Text.h>
#include <Xm/TextF.h>

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__FreeBSD__)
#include <sys/sysctl.h>
#include <sys/types.h>
#endif

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

extern char** environ;

namespace em34xx::motif {

extern const char kMotifNotices[];

namespace {

const TlsVersion kTlsVersions[] = {TlsVersion::Ssl3, TlsVersion::Tls1_0, TlsVersion::Tls1_1, TlsVersion::Tls1_2,
                                   TlsVersion::Tls1_3};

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

// An Xft render table of one font, for a widget that must not use the
// application's default (the ROM table's columns, About's heading).
// Widgets copy render tables: this one frees itself.
using RenderTablePtr = std::unique_ptr<std::remove_pointer_t<XmRenderTable>, void (*)(XmRenderTable)>;
RenderTablePtr xft_render_table(const char* family, int size, bool bold) {
    Arg args[5];
    int n = 0;
    // XmNfont NULL: a font resource from the user's X resources (a CDE/VUE
    // .Xdefaults' font sets) would otherwise land in the rendition beside
    // fontType Xft, and Motif measures that bitmap font as an Xft one: SIGSEGV.
    XtSetArg(args[n], XmNfont, nullptr); ++n;
    XtSetArg(args[n], XmNfontType, XmFONT_IS_XFT); ++n;
    XtSetArg(args[n], XmNfontName, const_cast<char*>(family)); ++n;
    XtSetArg(args[n], XmNfontSize, size); ++n;
    if (bold) {
        XtSetArg(args[n], XmNfontStyle, const_cast<char*>("Bold")); ++n;
    }
    XmRendition r = XmRenditionCreate(ui().root, const_cast<char*>(XmFONTLIST_DEFAULT_TAG), args, Cardinal(n));
    XmRenderTable table = XmRenderTableAddRenditions(nullptr, &r, 1, XmMERGE_REPLACE);
    XmRenditionFree(r);
    return RenderTablePtr(table, XmRenderTableFree);
}

void set_render_table(Widget w, const RenderTablePtr& table) { XtVaSetValues(w, XmNrenderTable, table.get(), NULL); }

// Characters (not bytes) in UTF-8 text, for padding columns.
size_t text_columns(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) ++n;
    return n;
}

std::string pad(const std::string& s, size_t width) {
    const size_t have = text_columns(s);
    return have >= width ? s : s + std::string(width - have, ' ');
}

// An XDG base folder ($XDG_DATA_HOME...), else its default under $HOME;
// "" when neither can be found.
std::string xdg_dir(const char* var, const char* fallback) {
    if (const char* v = std::getenv(var); v && v[0] == '/') return v;
    if (const char* home = std::getenv("HOME"); home && *home) return std::string(home) + "/" + fallback;
    return std::string();
}
std::string xdg_data_home() { return xdg_dir("XDG_DATA_HOME", ".local/share"); }
std::string xdg_config_home() { return xdg_dir("XDG_CONFIG_HOME", ".config"); }

std::string home_folder() {
    const char* home = std::getenv("HOME");
    return home && *home ? std::string(home) : std::string("/");
}

// Lines of a report (file names, errors) as plain text, line breaks kept.
std::string printable_lines(const std::string& text) {
    std::string out;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        out += printable(text.substr(start, end - start)) + "\n";
        start = end + 1;
    }
    return out;
}

// A file selection in a modal Dialog whose file list takes several files
// (choose_file takes one). Empty: cancelled.
std::vector<std::string> choose_files(Widget owner, const std::string& title, const std::string& dir) {
    Dialog d(owner, title, "chooseFiles");
    XmStr directory(dir), pattern("*");
    Arg args[7];
    int n = 0;
    // Keep its size when a folder's names are short.
    XtSetArg(args[n], XmNresizePolicy, XmRESIZE_NONE); ++n;
    // Names, not paths, in the lists: the folder is in the filter above.
    XtSetArg(args[n], XmNpathMode, XmPATH_MODE_RELATIVE); ++n;
    XtSetArg(args[n], XmNwidth, 620); ++n;
    XtSetArg(args[n], XmNheight, 440); ++n;
    XtSetArg(args[n], XmNdirectory, static_cast<XmString>(directory)); ++n;
    XtSetArg(args[n], XmNpattern, static_cast<XmString>(pattern)); ++n;
    XtSetArg(args[n], XmNmustMatch, False); ++n;
    Widget box = XmCreateFileSelectionBox(d.content(), const_cast<char*>("fileSelection"), args, Cardinal(n));
    // The dialog's own buttons choose; the box keeps Filter.
    XtUnmanageChild(XmFileSelectionBoxGetChild(box, XmDIALOG_OK_BUTTON));
    XtUnmanageChild(XmFileSelectionBoxGetChild(box, XmDIALOG_CANCEL_BUTTON));
    XtUnmanageChild(XmFileSelectionBoxGetChild(box, XmDIALOG_HELP_BUTTON));
    Widget files = XmFileSelectionBoxGetChild(box, XmDIALOG_LIST);
    Widget text = XmFileSelectionBoxGetChild(box, XmDIALOG_TEXT);
    XtVaSetValues(files, XmNselectionPolicy, XmEXTENDED_SELECT, NULL);
    // Extended selection does not fill the selection text: do it here.
    on_call(files, XmNextendedSelectionCallback, [text](XtPointer call) {
        auto* cbs = static_cast<XmListCallbackStruct*>(call);
        if (cbs->item) set_field_text(text, to_utf8(cbs->item));
    });
    XtManageChild(box);

    std::vector<std::string> chosen;
    auto collect = [&]() -> bool {
        chosen.clear();
        XmString dir_xm = nullptr;
        XtVaGetValues(box, XmNdirectory, &dir_xm, NULL);
        std::string folder = dir_xm ? to_utf8(dir_xm) : dir;
        if (dir_xm) XmStringFree(dir_xm);
        if (!folder.empty() && folder.back() != '/') folder += '/';
        auto add = [&](const std::string& name) {
            if (name.empty()) return;
            const std::string path = name[0] == '/' ? name : folder + name;
            std::error_code ec;
            if (!std::filesystem::is_directory(path, ec)) chosen.push_back(path);
        };
        XmStringTable items = nullptr;
        int count = 0;
        XtVaGetValues(files, XmNselectedItems, &items, XmNselectedItemCount, &count, NULL);
        for (int i = 0; i < count; ++i) add(to_utf8(items[i]));
        if (chosen.empty()) add(trim(field_text(text)));
        return !chosen.empty();
    };
    // Double click on a file, Return in the selection text.
    on(box, XmNokCallback, [&] {
        if (collect()) d.close(1);
    });
    d.set_cancel_result(0);
    d.add_button("Import", 1, collect, true);
    d.add_button("Cancel", 0);
    d.set_initial_focus(files);
    if (d.run() != 1) chosen.clear();
    return chosen;
}

} // namespace

// ---------------------------------------------------------------------------
// ROM images

bool rom_manager_dialog(Widget owner, const UserDirs& dirs, const Model* required, bool need_any,
                        const ModelVariant* required_variant) {
    Dialog d(owner, "ROM Images", "romImages");
    Widget c = d.content();
    std::string intro;
    if (required && !model_roms_ready(*required, dirs.roms(), required_variant))
        intro = "The ROM images for this terminal are missing or damaged.";
    else if (need_any && ready_models(dirs.roms()).empty())
        intro = "No ROM images found. Import them to continue.";
    if (!intro.empty()) label(c, intro);

    // XmList has one column: the rows are padded into columns in a
    // fixed-pitch font, under a heading in the same font.
    const RenderTablePtr mono = xft_render_table("Monospace", 10, false);
    Widget heading = label(c, " ", "romHeading");
    set_render_table(heading, mono);
    Widget rom_list = list(c, 10, 90, false, "romList");
    set_render_table(rom_list, mono);
    {
        // Line the heading up with the list's text.
        Dimension list_margin = 0, highlight = 0, shadow = 0;
        XtVaGetValues(rom_list, XmNlistMarginWidth, &list_margin, XmNhighlightThickness, &highlight,
                      XmNshadowThickness, &shadow, NULL);
        XtVaSetValues(heading, XmNmarginLeft, Dimension(list_margin + highlight + shadow), NULL);
    }
    label(c, "ROM folder: " + printable(dirs.roms()));

    std::vector<RomStatusRow> rows;
    Dimension list_width = 0;
    auto fill = [&] {
        const std::vector<int> sel = list_selection(rom_list);
        const int keep = sel.empty() ? 0 : sel.front();
        rows = rom_status(dirs.roms());
        if (required) {
            std::stable_sort(rows.begin(), rows.end(), [&](const RomStatusRow& a, const RomStatusRow& b) {
                return (a.model == required->info().name) > (b.model == required->info().name);
            });
        }
        const std::vector<std::string> head = {"Model", "File", "ROM", "Status"};
        std::vector<size_t> width;
        for (const std::string& h : head) width.push_back(text_columns(h));
        std::vector<std::vector<std::string>> cells;
        for (const RomStatusRow& r : rows) {
            std::string state = rom_file_state_name(r.status.state);
            if (!r.status.note.empty()) state += " (" + r.status.note + ")";
            std::vector<std::string> row = {
                "IBM " + r.model + (r.model_status == "bring-up" ? "" : " [" + r.model_status + "]"), r.spec.file,
                r.spec.label, state};
            for (size_t i = 0; i < row.size(); ++i) {
                row[i] = printable(row[i]);
                width[i] = std::max(width[i], text_columns(row[i]));
            }
            cells.push_back(std::move(row));
        }
        auto join = [&](const std::vector<std::string>& row) {
            std::string line;
            for (size_t i = 0; i < row.size(); ++i) line += i + 1 < row.size() ? pad(row[i], width[i] + 2) : row[i];
            return line;
        };
        std::vector<std::string> lines;
        for (const auto& row : cells) lines.push_back(join(row));
        set_list_items(rom_list, lines);
        set_label(heading, join(head));
        // Wide enough for the longest row (up to a point: it scrolls).
        Dimension want = 0;
        for (const std::string& line : lines) {
            XmStr xs(line);
            want = std::max(want, XmStringWidth(mono.get(), xs));
        }
        list_width = Dimension(std::clamp(want + 40, 400, 1000));
        XtVaSetValues(rom_list, XmNwidth, list_width, NULL);
        if (!lines.empty()) select_list_item(rom_list, std::clamp(keep, 0, int(lines.size()) - 1));
    };
    fill();

    // The action buttons return false: they never close the dialog.
    Widget import = d.add_button("Import...", -1, [&] {
        const std::vector<std::string> files = choose_files(d.shell(), "Import ROM Images", home_folder());
        std::string report;
        for (const std::string& f : files) {
            std::string stored, note, error;
            if (dirs.import_rom(f, stored, note, error)) report += stored + ": " + note + "\n";
            else report += error + "\n";
        }
        fill();
        if (!report.empty()) info_box(d.shell(), printable_lines(report));
        return false;
    });
    d.add_button("Remove", -1, [&] {
        const std::vector<int> sel = list_selection(rom_list);
        if (sel.empty() || size_t(sel.front()) >= rows.size()) return false;
        const RomStatusRow r = rows[size_t(sel.front())];
        if (r.status.state == RomFileStatus::State::Missing) return false;
        if (!ask_yes_no(d.shell(), "Remove " + r.spec.file + " from the ROM folder?")) return false;
        std::string error;
        if (!dirs.remove_rom(r.spec.file, error)) error_box(d.shell(), printable(error));
        fill();
        return false;
    });
    d.add_button("Re-check", -1, [&] {
        fill();
        return false;
    });
    d.add_button("Show Folder", -1, [&] {
        open_with_desktop(d.shell(), dirs.roms());
        return false;
    });
    const bool must_import = required || need_any;
    d.add_button("Close", 0, nullptr, !must_import);
    d.set_cancel_result(0);
    if (must_import) d.set_default_button(import);
    d.set_initial_focus(must_import ? import : rom_list);
    // The list takes its width only once the dialog is up.
    auto alive = std::make_shared<bool>(true);
    after(0, [alive, rom_list, &list_width] {
        if (*alive) XtVaSetValues(rom_list, XmNwidth, list_width, NULL);
    });
    d.run();
    *alive = false;
    if (required) return model_roms_ready(*required, dirs.roms(), required_variant);
    return !need_any || !ready_models(dirs.roms()).empty();
}

bool ensure_model_roms(Widget owner, const UserDirs& dirs, const Model& model, const std::string& what,
                       const ModelVariant* variant) {
    if (model_roms_ready(model, dirs.roms(), variant)) return true;
    const std::string name = "IBM " + (variant ? variant->id : model.info().name);
    const std::string text =
        (what.empty() ? "The " + name + " needs" : printable(what) + " is for the " + name + ", which needs") +
        " ROM images that are not in the ROM folder:\n\n" + unusable_roms_text(model, dirs.roms(), variant) +
        "\nImport the missing images now?";
    if (!ask_yes_no(owner, text, true)) return false;
    return rom_manager_dialog(owner, dirs, &model, false, variant);
}

// ---------------------------------------------------------------------------
// Settings

bool settings_dialog(Widget owner, const UserDirs& dirs, AppSettings& s) {
    Dialog d(owner, "Settings", "settings");
    Widget c = d.content();

    Widget startup = group(c, "Startup");
    Widget srow = hbox(startup);
    Widget open = toggle(srow, "Open session on startup:", s.startup_open);
    const std::vector<std::string> profiles = dirs.list_profiles();
    std::vector<std::string> items = {"(none)"};
    int current = 0;
    for (size_t i = 0; i < profiles.size(); ++i) {
        items.push_back(printable(profiles[i]));
        if (profiles[i] == s.startup_profile) current = int(i + 1);
    }
    Widget profile = option_menu(srow, "", items, current);
    set_sensitive(profile, s.startup_open);
    on(open, XmNvalueChangedCallback, [open, profile] { set_sensitive(profile, toggle_state(open)); });

    Widget emulation = group(c, "Emulation");
    std::vector<std::string> tls_items;
    int tls_current = 0;
    for (size_t i = 0; i < std::size(kTlsVersions); ++i) {
        tls_items.push_back(tls_version_label(kTlsVersions[i]));
        if (kTlsVersions[i] == s.tls_min_version) tls_current = int(i);
    }
    Widget tls = option_menu(emulation, "Default minimum TLS version:", tls_items, tls_current);
    Widget burn = option_menu(emulation, "Screen burn-in:", {"Off", "Slow", "Fast", "Hyper"}, int(s.burn_in));
    Widget sound = toggle(emulation, "Enable sound", s.sound);

    Widget files = group(c, "Files");
    label(files, "User folder: " + printable(dirs.root()));
    Widget frow = hbox(files);
    button(frow, "ROM Images...", [&] { rom_manager_dialog(d.shell(), dirs, nullptr); });
    button(frow, "Open User Folder", [&] { open_with_desktop(d.shell(), dirs.root()); });
    Widget arow = hbox(files);
    button(arow, "Open .em34xx files with em34xx-motif...", [&] {
        const std::string data = xdg_data_home();
        if (!ask_yes_no(d.shell(),
                        "Open .em34xx profile files with this copy of em34xx-motif when you open them in the file "
                        "manager?\n\nThis writes a file type and a desktop entry for your user account only (in " +
                            printable(data.empty() ? std::string("$XDG_DATA_HOME") : data) + ")."))
            return;
        std::string error;
        if (register_file_association(error)) info_box(d.shell(), ".em34xx files now open with em34xx-motif.");
        else error_box(d.shell(), printable(error));
    });

    d.set_cancel_result(0);
    d.add_button("OK", 1, nullptr, true);
    d.add_button("Cancel", 0);
    if (d.run() != 1) return false;

    s.startup_open = toggle_state(open);
    const int pr = option_index(profile);
    s.startup_profile = pr > 0 && size_t(pr) <= profiles.size() ? profiles[size_t(pr - 1)] : "";
    const int t = option_index(tls);
    if (t >= 0 && size_t(t) < std::size(kTlsVersions)) s.tls_min_version = kTlsVersions[t];
    const int b = option_index(burn);
    if (b >= 0 && b <= int(BurnSpeed::Hyper)) s.burn_in = BurnSpeed(b);
    s.sound = toggle_state(sound);
    return true;
}

// ---------------------------------------------------------------------------
// About

void about_dialog(Widget owner, const UserDirs& dirs) {
    Dialog d(owner, "About em34xx", "about");
    Widget c = d.content();

    Widget title = label(c, std::string("em34xx-motif version ") + EM34XX_VERSION_STRING, "aboutTitle");
    set_render_table(title, xft_render_table("Sans", 12, true));
    label(c, "IBM 34xx Display Station Emulator\n"
             "Free software under the GNU GPL, version 3 or later; no warranty.");

    std::string motif = XmVERSION_STRING;
    if (motif.compare(0, 4, "@(#)") == 0) motif.erase(0, 4);
    const char* tls = telnet::tls_backend_name();
    std::string xserver = "X server: ";
    if (Display* dpy = ui().dpy) {
        const char* vendor = ServerVendor(dpy);
        xserver += printable(vendor ? vendor : "unknown") + ", release " + std::to_string(VendorRelease(dpy));
    } else {
        xserver += "none";
    }
    label(c, "User folder: " + printable(dirs.root()) + "\nTLS: " + (tls ? tls : "none") + "\n" + motif + "\n" +
                 xserver);

    const std::string url = EM34XX_HOMEPAGE_URL;
    Widget prow = hbox(c);
    label(prow, url.empty() ? std::string("Project page: to be announced") : "Project page: " + url);
    if (!url.empty()) button(prow, "Open", [&] { open_with_desktop(d.shell(), url); });

    label(c, "Third-party notices:");
    Widget notices = text_view(c, kMotifNotices, 12, 80, "notices");
    XtVaSetValues(notices, XmNwordWrap, False, NULL);

    d.set_cancel_result(0);
    Widget ok = d.add_button("OK", 0, nullptr, true);
    d.set_initial_focus(ok);
    d.run();
}

// ---------------------------------------------------------------------------
// File association

namespace {

// The .em34xx file type, em34xx-qt's (src/frontend/qt/res/em34xx-mime.xml).
const char kMimeXml[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!-- The .em34xx connection profile (docs/frontend-qt.md), for\n"
    "     shared-mime-info: installed to share/mime/packages, or written to\n"
    "     $XDG_DATA_HOME/mime/packages by Settings > Open .em34xx files. -->\n"
    "<mime-info xmlns=\"http://www.freedesktop.org/standards/shared-mime-info\">\n"
    "  <mime-type type=\"application/x-em34xx-profile\">\n"
    "    <comment>em34xx connection profile</comment>\n"
    "    <sub-class-of type=\"text/plain\"/>\n"
    "    <icon name=\"application-x-em34xx-profile\"/>\n"
    "    <glob pattern=\"*.em34xx\"/>\n"
    "  </mime-type>\n"
    "</mime-info>\n";

// The desktop entry, em34xx-qt's (src/frontend/qt/res/em34xx.desktop) with
// this front end's name; the Exec line goes between the two.
const char kDesktopHead[] =
    "[Desktop Entry]\n"
    "Type=Application\n"
    "Name=em34xx (Motif)\n"
    "GenericName=IBM 5250 Terminal Emulator\n"
    "Comment=IBM 34xx Display Station Emulator: 5250 and 3270 terminals over TN5250 and TN3270\n";
const char kDesktopTail[] =
    "Icon=em34xx\n"
    "Terminal=false\n"
    "Categories=System;Emulator;\n"
    "MimeType=application/x-em34xx-profile;\n"
    "Keywords=5250;tn5250;twinax;3477;3486;3487;AS/400;IBM i;\n";

// This executable's absolute path; "" when the system will not say.
std::string executable_path() {
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) return std::string();
    buf.resize(std::strlen(buf.c_str()));
    char resolved[PATH_MAX];
    return realpath(buf.c_str(), resolved) ? std::string(resolved) : buf;
#elif defined(__FreeBSD__)
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    char buf[PATH_MAX];
    size_t len = sizeof buf;
    if (sysctl(mib, 4, buf, &len, nullptr, 0) != 0 || len == 0) return std::string();
    return std::string(buf, strnlen(buf, len));
#elif defined(__linux__)
    char buf[PATH_MAX];
    const ssize_t len = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (len <= 0) return std::string();
    return std::string(buf, size_t(len));
#else
    return std::string();
#endif
}

// A desktop entry's Exec argument: quoted as the specification asks (\ " `
// $ escaped, % doubled), then escaped as a string value, which doubles each
// backslash again.
std::string exec_quote(const std::string& arg) {
    std::string q = "\"";
    for (const char ch : arg) {
        if (ch == '"' || ch == '`' || ch == '$') q += "\\\\";
        else if (ch == '\\') q += "\\\\\\";
        else if (ch == '%') q += '%';
        q += ch;
    }
    return q + "\"";
}

bool write_file(const std::string& path, const std::string& text, std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    if (ec) {
        error = "cannot create the folder of " + path + ": " + ec.message();
        return false;
    }
    return write_text_file(path, text, error);
}

// Run a desktop database tool when it is installed, and wait for it; a
// missing one is not an error (the desktop then notices the files itself,
// or at the next login).
void run_tool(const std::vector<std::string>& argv) {
    std::vector<char*> args;
    for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawnp(&pid, args[0], nullptr, nullptr, args.data(), environ) != 0) return;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
}

} // namespace

bool register_file_association(std::string& error) {
    const std::string data = xdg_data_home();
    if (data.empty()) {
        error = "cannot find the user's data folder ($XDG_DATA_HOME)";
        return false;
    }
    const std::string exe = executable_path();
    if (exe.empty()) {
        error = "cannot find the path of this program";
        return false;
    }
    if (std::any_of(exe.begin(), exe.end(),
                    [](char ch) { return static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f; })) {
        error = "the path of this program has control characters in it, which a desktop entry cannot hold";
        return false;
    }
    if (!write_file(data + "/mime/packages/em34xx.xml", kMimeXml, error)) return false;
    const std::string entry = std::string(kDesktopHead) + "Exec=" + exec_quote(exe) + " %f\n" + kDesktopTail;
    if (!write_file(data + "/applications/em34xx-motif.desktop", entry, error)) return false;
    run_tool({"update-mime-database", data + "/mime"});
    run_tool({"update-desktop-database", data + "/applications"});
    // xdg-mime writes mimeapps.list there and fails when the folder is
    // missing.
    if (const std::string config = xdg_config_home(); !config.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(config, ec);
    }
    run_tool({"xdg-mime", "default", "em34xx-motif.desktop", "application/x-em34xx-profile"});
    return true;
}

// ---------------------------------------------------------------------------
// Name prompt

bool name_dialog(Widget owner, const std::string& title, const std::string& prompt, std::string& name) {
    Dialog d(owner, title, "nameDialog");
    label(d.content(), prompt);
    Widget field = text_field(d.content(), name, 36);
    std::string result;
    d.set_cancel_result(0);
    d.add_button(
        "OK", 1,
        [&] {
            const std::string n = trim(field_text(field));
            std::string why;
            if (!UserDirs::valid_profile_name(n, why)) {
                error_box(d.shell(), printable(why));
                return false;
            }
            result = n;
            return true;
        },
        true);
    d.add_button("Cancel", 0);
    d.set_initial_focus(field);
    // All of the name selected, so typing replaces it (once it is shown: a
    // selection needs a realized field).
    auto alive = std::make_shared<bool>(true);
    after(0, [alive, field] {
        if (*alive)
            XmTextFieldSetSelection(field, 0, XmTextFieldGetLastPosition(field),
                                    XtLastTimestampProcessed(XtDisplay(field)));
    });
    const int result_code = d.run();
    *alive = false;
    if (result_code != 1) return false;
    name = result;
    return true;
}

} // namespace em34xx::motif
