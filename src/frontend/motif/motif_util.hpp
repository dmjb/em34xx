// SPDX-License-Identifier: GPL-3.0-or-later
// Infrastructure of the Motif front end (docs/frontend-motif.md): the X
// display and the application's shells, Xm strings, callbacks that take
// lambdas, modal dialogs with their own event loop, message boxes, layout
// helpers, the toolbar and status glyphs, the user folder.
//
// Everything here runs on the UI (main) thread: Xt is not thread-safe.
#pragma once

#include <Xm/Xm.h>

#include <cstdint>
#include <exception>
#include <functional>
#include <string>
#include <vector>

namespace em34xx::motif {

// --- The display ------------------------------------------------------------

struct Ui {
    XtAppContext app = nullptr;
    Display* dpy = nullptr;
    // A realized, never mapped application shell: the parent of dialogs
    // shown before the main window exists, and of the main window itself.
    Widget root = nullptr;
    // The main window's shell once it exists: dialogs without an owner
    // centre on it.
    Widget main_shell = nullptr;
};

Ui& ui();
// Open the display (XtOpenDisplay: no exit without one) and create the
// root shell. False with `error` naming DISPLAY when there is none.
bool open_ui(std::string& error);
void close_ui();

// Set when the program must end now (a signal, the emulator quit, the
// window closed): every modal loop returns at once, as if cancelled.
void set_quitting();
bool quitting();

// The shell a widget lives in (the widget itself when it is one); null
// owner: the main window's shell, else the root shell.
Widget shell_of(Widget w);

// --- Strings ------------------------------------------------------------------

// An XmString that frees itself. Text is UTF-8 (the locale is set to the
// user's, and the render table is Xft).
class XmStr {
public:
    explicit XmStr(const std::string& text);
    ~XmStr();
    XmStr(const XmStr&) = delete;
    XmStr& operator=(const XmStr&) = delete;
    operator XmString() const { return s_; }

private:
    XmString s_;
};
std::string to_utf8(XmString s);
// Text from a file (profile and host names) for a label or message: no
// control characters (a name with line breaks could dress a question up).
std::string printable(const std::string& text);

// --- Callbacks ----------------------------------------------------------------

// fn runs when `callback` (XmNactivateCallback, XmNvalueChangedCallback...)
// fires; the closure is freed with the widget.
void on(Widget w, const char* callback, std::function<void()> fn);
// As on(), with the callback's call data.
void on_call(Widget w, const char* callback, std::function<void(XtPointer call)> fn);
// A one-shot timer; the closure is freed after it runs.
XtIntervalId after(unsigned long ms, std::function<void()> fn);

// Run fn; an exception it throws is reported in a message box and the
// operation abandoned (Xt's dispatch must not unwind through C frames).
void report_exception(Widget owner, const char* what);
template <class F>
void guarded(Widget owner, F&& fn) {
    try {
        fn();
    } catch (const std::exception& e) {
        report_exception(owner, e.what());
    } catch (...) {
        report_exception(owner, nullptr);
    }
}

// --- Widgets ------------------------------------------------------------------

Widget label(Widget parent, const std::string& text, const char* name = "label");
// A push button; fn runs guarded.
Widget button(Widget parent, const std::string& text, std::function<void()> fn, const char* name = "button");
Widget toggle(Widget parent, const std::string& text, bool set, const char* name = "toggle");
bool toggle_state(Widget w);
void set_toggle(Widget w, bool set);
// A one-line text field.
Widget text_field(Widget parent, const std::string& value, int columns, const char* name = "text");
std::string field_text(Widget w);
void set_field_text(Widget w, const std::string& value);
// A multi-line, read-only, scrolled text (notices, certificate details).
Widget text_view(Widget parent, const std::string& value, int rows, int columns, const char* name = "view");
// An option menu (a drop-down choice). `changed` gets the new index.
Widget option_menu(Widget parent, const std::string& label, const std::vector<std::string>& items, int selected,
                   std::function<void(int)> changed = nullptr, const char* name = "option");
// Replace an option menu's items. `greyed` items are drawn in grey but stay
// selectable; `changed` replaces the one given to option_menu().
void set_option_items(Widget option, const std::vector<std::string>& items, int selected,
                      std::function<void(int)> changed = nullptr, const std::vector<bool>& greyed = {});
int option_index(Widget option);
void set_option_index(Widget option, int index);
// Grey an item out (and keep it so when the menu's items change).
void set_option_item_sensitive(Widget option, int index, bool sensitive);
// A scrolled list; `rows` visible lines `columns` characters wide (of its
// render table). In an XmForm the caller attaches list_outer() and the form
// sizes it; elsewhere it sits in a box of its own whose size holds: Motif
// would otherwise lay it out as wide as its widest item.
Widget list(Widget parent, int rows, int columns, bool multiple = false, const char* name = "list");
// The widget to place or attach (the box or the scrolled window).
Widget list_outer(Widget list);
// The box sized again for `columns` and the list's rows, in its render table
// as it is now (call it after changing the render table).
void fit_list(Widget list, int columns);
// The box's size in pixels; 0 keeps a dimension.
void set_list_size(Widget list, int width, int height);
void set_list_items(Widget list, const std::vector<std::string>& items);
// 0-based selected positions.
std::vector<int> list_selection(Widget list);
void select_list_item(Widget list, int index, bool notify = false);
// Containers: XmRowColumn, tight, no packing into columns.
Widget vbox(Widget parent, const char* name = "vbox", int spacing = 4);
Widget hbox(Widget parent, const char* name = "hbox", int spacing = 6);
// A titled frame around a vbox; returns the vbox.
Widget group(Widget parent, const std::string& title, const char* name = "group");
Widget separator(Widget parent);
void set_sensitive(Widget w, bool sensitive);
void set_label(Widget w, const std::string& text);
void set_tooltip(Widget w, const std::string& text);
// Keep the keyboard off a widget (toolbar buttons, the status bar).
void no_traversal(Widget w);

// --- Dialogs ------------------------------------------------------------------

// A modal dialog: an XmDialogShell over its owner's shell, centred on it,
// holding a form with `content()` above a row of buttons. run() shows it
// and processes events until close() or quitting(); the window manager's
// close box and Escape choose the cancel button. Full-application modal,
// as em34xx-qt's dialogs (QDialog::exec). When its content makes it grow or
// shrink it keeps its centre where it was.
class Dialog {
public:
    Dialog(Widget owner, const std::string& title, const char* name = "dialog");
    ~Dialog();
    Dialog(const Dialog&) = delete;
    Dialog& operator=(const Dialog&) = delete;

    Widget shell() const { return shell_; }
    Widget form() const { return form_; }
    // Put the dialog's widgets in here (a vbox).
    Widget content() const { return content_; }
    // A button in the bottom row. `result` is what run() returns when it
    // is pressed, unless fn (run first, guarded) returns false.
    Widget add_button(const std::string& text, int result, std::function<bool()> fn = nullptr,
                      bool is_default = false);
    void set_cancel_result(int result) { cancel_result_ = result; }
    void set_default_button(Widget b);
    // The widget that gets the keyboard when the dialog opens.
    void set_initial_focus(Widget w) { initial_focus_ = w; }
    int run();
    void close(int result);
    bool is_open() const { return open_; }

private:
    Widget shell_ = nullptr, form_ = nullptr, content_ = nullptr, buttons_ = nullptr;
    Widget initial_focus_ = nullptr;
    int result_ = 0, cancel_result_ = 0;
    bool open_ = false, done_ = false, centred_ = false;
    int last_width_ = 0, last_height_ = 0;    // the size it last had
    int centre_x_ = 0, centre_y_ = 0;         // where its centre is meant to be
    int placed_x_ = 0, placed_y_ = 0;         // where it was last put
    static void configured(Widget w, XtPointer self, XEvent* event, Boolean* go_on);
};

// Whether a modal dialog or message box is open (a trust prompt then waits).
bool modal_open();

void error_box(Widget owner, const std::string& text);
void info_box(Widget owner, const std::string& text);
void warning_box(Widget owner, const std::string& text);
// Yes / No. `warning`: a warning icon (else a question); `default_no`: No is
// the default button.
bool ask_yes_no(Widget owner, const std::string& text, bool warning = false, bool default_no = false);
enum class SaveChoice { Save, Discard, Cancel };
// Save / Don't Save / Cancel, Save the default.
SaveChoice ask_save(Widget owner, const std::string& text);
// A file selection box. `save`: the name may not exist yet. "" = cancelled.
std::string choose_file(Widget owner, const std::string& title, const std::string& dir,
                        const std::string& pattern = "*", bool save = false, const std::string& name = "");

// --- Glyphs -------------------------------------------------------------------

// A toolbar or status glyph ("save", "orb-green") at size 16, 24, 32 or 48,
// drawn on the background of `on` (its dark drawing on a dark background).
// Cached; never freed. None when there is no such glyph.
Pixmap glyph(const char* name, int size, Widget on);
// The PNG drawings of tools/gen_linux_assets.py, embedded at build time.
struct GlyphData {
    const char* name;   // "save-16"
    const unsigned char* data;
    size_t size;
};
extern const GlyphData kGlyphs[];
extern const size_t kGlyphCount;

// RGBA (or 0xAARRGGBB rows) to a PNG file in memory, for the clipboard.
bool encode_png(const uint32_t* argb, int width, int height, std::vector<unsigned char>& out);

// --- Files and the desktop ----------------------------------------------------

// The user folder: EM34XX_USER_DIR when set, else $XDG_DATA_HOME/em34xx
// (~/.local/share/em34xx). "" when neither can be found.
std::string user_folder();
// Whether `file` lies directly in `folder`.
bool file_in_folder(const std::string& file, const std::string& folder);
// xdg-open on a file or folder, without waiting; an error box when there is
// no xdg-open.
void open_with_desktop(Widget owner, const std::string& path);

} // namespace em34xx::motif
