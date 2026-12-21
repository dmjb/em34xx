// SPDX-License-Identifier: GPL-3.0-or-later
#include "frontend/motif/motif_util.hpp"

#include <Xm/DialogS.h>
#include <Xm/FileSB.h>
#include <Xm/Form.h>
#include <Xm/Frame.h>
#include <Xm/Label.h>
#include <Xm/List.h>
#include <Xm/MessageB.h>
#include <Xm/Protocols.h>
#include <Xm/PushB.h>
#include <Xm/RowColumn.h>
#include <Xm/Separator.h>
#include <Xm/Text.h>
#include <Xm/TextF.h>
#include <Xm/ToggleB.h>
#include <X11/Xutil.h>

#include <png.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <clocale>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <tuple>

namespace em34xx::motif {

namespace {

Ui g_ui;
bool g_quitting = false;
int g_modal = 0;

// Xt's defaults are bitmap fonts in the X server's font path, which a
// current server may not have at a readable size: ask for Xft instead. The
// user's own resources (~/.Xdefaults, xrdb) still win.
String kFallbackResources[] = {
    const_cast<char*>("*renderTable: rt"),
    const_cast<char*>("*rt.fontType: FONT_IS_XFT"),
    const_cast<char*>("*rt.fontName: Sans"),
    const_cast<char*>("*rt.fontSize: 10"),
    const_cast<char*>("*XmText.renderTable: mono"),
    const_cast<char*>("*XmTextField.renderTable: rt"),
    const_cast<char*>("*mono.fontType: FONT_IS_XFT"),
    const_cast<char*>("*mono.fontName: Monospace"),
    const_cast<char*>("*mono.fontSize: 10"),
    const_cast<char*>("*toolTipEnable: True"),
    const_cast<char*>("*toolTipPostDelay: 600"),
    const_cast<char*>("*drawing.background: black"),
    const_cast<char*>("*XmToggleButton.indicatorOn: INDICATOR_CHECK_BOX"),
    const_cast<char*>("*XmToggleButtonGadget.indicatorOn: INDICATOR_CHECK_BOX"),
    const_cast<char*>("*XmToggleButton.selectColor: #1c5fb4"),
    const_cast<char*>("*XmToggleButton.alignment: ALIGNMENT_BEGINNING"),
    const_cast<char*>("*XmToggleButtonGadget.alignment: ALIGNMENT_BEGINNING"),
    const_cast<char*>("*XmToggleButtonGadget.selectColor: #1c5fb4"),
    nullptr,
};

struct Closure {
    std::function<void()> fn;
    std::function<void(XtPointer)> call_fn;
};

void closure_trampoline(Widget, XtPointer data, XtPointer call) {
    auto* c = static_cast<Closure*>(data);
    if (c->fn) c->fn();
    else if (c->call_fn) c->call_fn(call);
}

void closure_free(Widget, XtPointer data, XtPointer) { delete static_cast<Closure*>(data); }

void timer_trampoline(XtPointer data, XtIntervalId*) {
    std::unique_ptr<std::function<void()>> fn(static_cast<std::function<void()>*>(data));
    (*fn)();
}

// Break long lines at spaces: Motif's message boxes do not wrap.
std::string wrap(const std::string& text, size_t width = 72) {
    std::string out;
    size_t line_start = 0;
    size_t last_space = std::string::npos;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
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

Widget owner_shell(Widget owner) {
    if (owner) return shell_of(owner);
    return g_ui.main_shell ? g_ui.main_shell : g_ui.root;
}


// A dialog whose owner shell is not on the screen (the unmapped root shell
// before the main window exists) would be centred on that 1x1 window at
// 0,0: centre it on the screen instead, once it has its size.
void centre_orphan(Widget bb) {
    Widget dialog_shell = XtParent(bb);
    Widget owner = XtParent(dialog_shell);
    XWindowAttributes wa;
    if (owner && XtIsRealized(owner) && XGetWindowAttributes(g_ui.dpy, XtWindow(owner), &wa) &&
        wa.map_state == IsViewable)
        return;
    XtVaSetValues(bb, XmNdefaultPosition, False, NULL);
    XtAddCallback(
        bb, XmNmapCallback,
        [](Widget w, XtPointer, XtPointer) {
            Widget sh = XtParent(w);
            Dimension width = 0, height = 0;
            XtVaGetValues(sh, XmNwidth, &width, XmNheight, &height, NULL);
            Screen* scr = XtScreen(w);
            const int x = std::max(0, (WidthOfScreen(scr) - int(width)) / 2);
            const int y = std::max(0, (HeightOfScreen(scr) - int(height)) / 3);
            XtVaSetValues(sh, XmNx, Position(x), XmNy, Position(y), NULL);
        },
        nullptr);
}

// A message box run modally. Returns the button pressed (XmCR_OK,
// XmCR_CANCEL, XmCR_HELP), XmCR_CANCEL when closed otherwise.
int run_message(Widget owner, unsigned char type, const std::string& text, const char* ok, const char* cancel,
                const char* help, bool default_cancel) {
    Arg args[6];
    int n = 0;
    XmStr msg(wrap(text));
    XmStr title("em34xx");
    XtSetArg(args[n], XmNmessageString, (XmString)msg); ++n;
    XtSetArg(args[n], XmNdialogTitle, (XmString)title); ++n;
    XtSetArg(args[n], XmNdialogType, type); ++n;
    XtSetArg(args[n], XmNdialogStyle, XmDIALOG_FULL_APPLICATION_MODAL); ++n;
    XtSetArg(args[n], XmNdefaultButtonType, default_cancel ? XmDIALOG_CANCEL_BUTTON : XmDIALOG_OK_BUTTON); ++n;
    XtSetArg(args[n], XmNnoResize, False); ++n;
    Widget box = XmCreateMessageDialog(owner_shell(owner), const_cast<char*>("message"), args, n);
    Widget shell = XtParent(box);
    XtVaSetValues(shell, XmNdeleteResponse, XmDO_NOTHING, NULL);
    // The symbol Motif picks by dialog type was not drawn under Xvfb with
    // the fallback resources; ask for the named pixmap in the box's colours.
    if (const char* sym = type == XmDIALOG_ERROR         ? "xm_error"
                          : type == XmDIALOG_WARNING     ? "xm_warning"
                          : type == XmDIALOG_QUESTION    ? "xm_question"
                          : type == XmDIALOG_INFORMATION ? "xm_information"
                                                         : nullptr) {
        Pixel fg = 0, bg = 0;
        XtVaGetValues(box, XmNforeground, &fg, XmNbackground, &bg, NULL);
        Pixmap pm = XmGetPixmap(XtScreen(box), const_cast<char*>(sym), fg, bg);
        if (pm != XmUNSPECIFIED_PIXMAP) XtVaSetValues(box, XmNsymbolPixmap, pm, NULL);
    }
    struct State {
        int result = XmCR_CANCEL;
        bool done = false;
    } st;
    auto set_label = [&](unsigned char which, const char* text) {
        Widget b = XmMessageBoxGetChild(box, which);
        if (!text) {
            XtUnmanageChild(b);
            return;
        }
        XmStr s(text);
        XtVaSetValues(b, XmNlabelString, (XmString)s, NULL);
    };
    set_label(XmDIALOG_OK_BUTTON, ok);
    set_label(XmDIALOG_CANCEL_BUTTON, cancel);
    set_label(XmDIALOG_HELP_BUTTON, help);
    auto finish = [&st](int r) {
        st.result = r;
        st.done = true;
    };
    on(box, XmNokCallback, [&] { finish(XmCR_OK); });
    on(box, XmNcancelCallback, [&] { finish(XmCR_CANCEL); });
    on(box, XmNhelpCallback, [&] { finish(XmCR_HELP); });
    const Atom wm_delete = XmInternAtom(g_ui.dpy, const_cast<char*>("WM_DELETE_WINDOW"), False);
    auto* closure = new Closure{[&] { finish(XmCR_CANCEL); }, nullptr};
    XmAddWMProtocolCallback(shell, wm_delete, closure_trampoline, closure);
    centre_orphan(box);
    XtManageChild(box);
    ++g_modal;
    while (!st.done && !g_quitting) XtAppProcessEvent(g_ui.app, XtIMAll);
    --g_modal;
    XtDestroyWidget(shell);
    delete closure;
    return st.done ? st.result : XmCR_CANCEL;
}

} // namespace

// --- The display ------------------------------------------------------------

Ui& ui() { return g_ui; }

bool open_ui(std::string& error) {
    std::setlocale(LC_ALL, "");
    XtSetLanguageProc(nullptr, nullptr, nullptr);
    XtToolkitInitialize();
    g_ui.app = XtCreateApplicationContext();
    XtAppSetFallbackResources(g_ui.app, kFallbackResources);
    int argc = 1;
    char prog[] = "em34xx-motif";
    char* argv[] = {prog, nullptr};
    // XtOpenDisplay, not XtAppInitialize: that one exits the process when
    // there is no display.
    g_ui.dpy = XtOpenDisplay(g_ui.app, nullptr, "em34xx-motif", "Em34xx", nullptr, 0, &argc, argv);
    if (!g_ui.dpy) {
        const char* d = std::getenv("DISPLAY");
        error = std::string("cannot open the X display (DISPLAY=") + (d ? d : "unset") + ")";
        XtDestroyApplicationContext(g_ui.app);
        g_ui.app = nullptr;
        return false;
    }
    g_ui.root = XtVaAppCreateShell("em34xx-motif", "Em34xx", applicationShellWidgetClass, g_ui.dpy,
                                   XmNmappedWhenManaged, False, XmNwidth, 1, XmNheight, 1, NULL);
    XtRealizeWidget(g_ui.root);
    return true;
}

void close_ui() {
    if (!g_ui.app) return;
    // Closes the display too.
    XtDestroyApplicationContext(g_ui.app);
    g_ui = Ui();
}

void set_quitting() { g_quitting = true; }
bool quitting() { return g_quitting; }

Widget shell_of(Widget w) {
    if (!w) return owner_shell(nullptr);
    while (w && !XtIsShell(w)) w = XtParent(w);
    return w ? w : owner_shell(nullptr);
}

// --- Strings ------------------------------------------------------------------

XmStr::XmStr(const std::string& text)
    : s_(XmStringGenerate(const_cast<char*>(text.c_str()), const_cast<char*>(XmFONTLIST_DEFAULT_TAG), XmCHARSET_TEXT,
                          nullptr)) {}
XmStr::~XmStr() { XmStringFree(s_); }

std::string to_utf8(XmString s) {
    if (!s) return std::string();
    char* t = static_cast<char*>(XmStringUnparse(s, nullptr, XmCHARSET_TEXT, XmCHARSET_TEXT, nullptr, 0, XmOUTPUT_ALL));
    if (!t) return std::string();
    std::string out(t);
    XtFree(t);
    return out;
}

std::string printable(const std::string& text) {
    std::string out = text;
    for (char& c : out)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = '?';
    return out;
}

// --- Callbacks ----------------------------------------------------------------

void on(Widget w, const char* callback, std::function<void()> fn) {
    auto* c = new Closure{std::move(fn), nullptr};
    XtAddCallback(w, callback, closure_trampoline, c);
    XtAddCallback(w, XmNdestroyCallback, closure_free, c);
}

void on_call(Widget w, const char* callback, std::function<void(XtPointer)> fn) {
    auto* c = new Closure{nullptr, std::move(fn)};
    XtAddCallback(w, callback, closure_trampoline, c);
    XtAddCallback(w, XmNdestroyCallback, closure_free, c);
}

XtIntervalId after(unsigned long ms, std::function<void()> fn) {
    return XtAppAddTimeOut(g_ui.app, ms, timer_trampoline, new std::function<void()>(std::move(fn)));
}

void report_exception(Widget owner, const char* what) {
    error_box(owner, what ? std::string("Unexpected error: ") + what : std::string("Unexpected error."));
}

// --- Widgets ------------------------------------------------------------------

Widget label(Widget parent, const std::string& text, const char* name) {
    XmStr s(text);
    return XtVaCreateManagedWidget(name, xmLabelWidgetClass, parent, XmNlabelString, (XmString)s, XmNalignment,
                                   XmALIGNMENT_BEGINNING, NULL);
}

Widget button(Widget parent, const std::string& text, std::function<void()> fn, const char* name) {
    XmStr s(text);
    Widget b = XtVaCreateManagedWidget(name, xmPushButtonWidgetClass, parent, XmNlabelString, (XmString)s, NULL);
    if (fn) on(b, XmNactivateCallback, [b, fn = std::move(fn)] { guarded(b, fn); });
    return b;
}

Widget toggle(Widget parent, const std::string& text, bool set, const char* name) {
    XmStr s(text);
    return XtVaCreateManagedWidget(name, xmToggleButtonWidgetClass, parent, XmNlabelString, (XmString)s, XmNset,
                                   set ? XmSET : XmUNSET, NULL);
}

bool toggle_state(Widget w) { return XmToggleButtonGetState(w); }
void set_toggle(Widget w, bool set) { XmToggleButtonSetState(w, set, False); }

Widget text_field(Widget parent, const std::string& value, int columns, const char* name) {
    Widget t = XtVaCreateManagedWidget(name, xmTextFieldWidgetClass, parent, XmNcolumns, short(columns), NULL);
    XmTextFieldSetString(t, const_cast<char*>(value.c_str()));
    return t;
}

std::string field_text(Widget w) {
    char* s = XmIsTextField(w) ? XmTextFieldGetString(w) : XmTextGetString(w);
    std::string out = s ? s : "";
    XtFree(s);
    return out;
}

void set_field_text(Widget w, const std::string& value) {
    if (XmIsTextField(w)) XmTextFieldSetString(w, const_cast<char*>(value.c_str()));
    else XmTextSetString(w, const_cast<char*>(value.c_str()));
}

Widget text_view(Widget parent, const std::string& value, int rows, int columns, const char* name) {
    Arg args[7];
    int n = 0;
    XtSetArg(args[n], XmNeditMode, XmMULTI_LINE_EDIT); ++n;
    XtSetArg(args[n], XmNscrollHorizontal, False); ++n;
    XtSetArg(args[n], XmNeditable, False); ++n;
    XtSetArg(args[n], XmNcursorPositionVisible, False); ++n;
    XtSetArg(args[n], XmNrows, short(rows)); ++n;
    XtSetArg(args[n], XmNcolumns, short(columns)); ++n;
    XtSetArg(args[n], XmNwordWrap, True); ++n;
    Widget t = XmCreateScrolledText(parent, const_cast<char*>(name), args, n);
    XmTextSetString(t, const_cast<char*>(value.c_str()));
    XtManageChild(t);
    return t;
}

Widget option_menu(Widget parent, const std::string& text, const std::vector<std::string>& items, int selected,
                   std::function<void(int)> changed, const char* name) {
    Widget pulldown = XmCreatePulldownMenu(parent, const_cast<char*>("pulldown"), nullptr, 0);
    Widget chosen = nullptr;
    auto cb = std::make_shared<std::function<void(int)>>(std::move(changed));
    for (size_t i = 0; i < items.size(); ++i) {
        XmStr s(items[i]);
        Widget b = XtVaCreateManagedWidget("item", xmPushButtonWidgetClass, pulldown, XmNlabelString, (XmString)s,
                                           XmNuserData, (XtPointer)(intptr_t)i, NULL);
        if (int(i) == selected) chosen = b;
        on(b, XmNactivateCallback, [cb, i, b] {
            if (*cb) guarded(b, [&] { (*cb)(int(i)); });
        });
    }
    XmStr l(text);
    Arg args[3];
    int n = 0;
    XtSetArg(args[n], XmNsubMenuId, pulldown); ++n;
    XtSetArg(args[n], XmNlabelString, (XmString)l); ++n;
    if (chosen) {
        XtSetArg(args[n], XmNmenuHistory, chosen); ++n;
    }
    Widget opt = XmCreateOptionMenu(parent, const_cast<char*>(name), args, n);
    if (text.empty()) XtUnmanageChild(XmOptionLabelGadget(opt));
    XtManageChild(opt);
    return opt;
}

int option_index(Widget option) {
    Widget chosen = nullptr;
    XtVaGetValues(option, XmNmenuHistory, &chosen, NULL);
    if (!chosen) return -1;
    XtPointer data = nullptr;
    XtVaGetValues(chosen, XmNuserData, &data, NULL);
    return int(intptr_t(data));
}

namespace {
Widget option_item(Widget option, int index) {
    Widget pulldown = nullptr;
    XtVaGetValues(option, XmNsubMenuId, &pulldown, NULL);
    if (!pulldown) return nullptr;
    WidgetList kids = nullptr;
    Cardinal count = 0;
    XtVaGetValues(pulldown, XmNchildren, &kids, XmNnumChildren, &count, NULL);
    for (Cardinal i = 0; i < count; ++i) {
        XtPointer data = nullptr;
        XtVaGetValues(kids[i], XmNuserData, &data, NULL);
        if (int(intptr_t(data)) == index) return kids[i];
    }
    return nullptr;
}
} // namespace

void set_option_index(Widget option, int index) {
    if (Widget b = option_item(option, index)) XtVaSetValues(option, XmNmenuHistory, b, NULL);
}

void set_option_item_sensitive(Widget option, int index, bool sensitive) {
    if (Widget b = option_item(option, index)) XtSetSensitive(b, sensitive);
}

Widget list(Widget parent, int rows, int columns, bool multiple, const char* name) {
    Arg args[5];
    int n = 0;
    XtSetArg(args[n], XmNvisibleItemCount, rows); ++n;
    XtSetArg(args[n], XmNselectionPolicy, multiple ? XmEXTENDED_SELECT : XmBROWSE_SELECT); ++n;
    XtSetArg(args[n], XmNscrollBarDisplayPolicy, XmSTATIC); ++n;
    XtSetArg(args[n], XmNlistSizePolicy, XmCONSTANT); ++n;
    Widget l = XmCreateScrolledList(parent, const_cast<char*>(name), args, n);
    // Width in characters: the list sizes to its widest item otherwise.
    Dimension w = Dimension(std::max(8, columns) * 8 + 24);
    XtVaSetValues(l, XmNwidth, w, NULL);
    XtManageChild(l);
    return l;
}

void set_list_items(Widget l, const std::vector<std::string>& items) {
    XmListDeleteAllItems(l);
    std::vector<XmString> strs;
    strs.reserve(items.size());
    for (const std::string& s : items)
        strs.push_back(
            XmStringGenerate(const_cast<char*>(s.c_str()), const_cast<char*>(XmFONTLIST_DEFAULT_TAG), XmCHARSET_TEXT, nullptr));
    if (!strs.empty()) XmListAddItems(l, strs.data(), int(strs.size()), 0);
    for (XmString s : strs) XmStringFree(s);
}

std::vector<int> list_selection(Widget l) {
    int* pos = nullptr;
    int count = 0;
    std::vector<int> out;
    if (XmListGetSelectedPos(l, &pos, &count)) {
        for (int i = 0; i < count; ++i) out.push_back(pos[i] - 1);
        XtFree(reinterpret_cast<char*>(pos));
    }
    return out;
}

void select_list_item(Widget l, int index, bool notify) {
    XmListDeselectAllItems(l);
    if (index < 0) return;
    XmListSelectPos(l, index + 1, notify ? True : False);
    XmListSetKbdItemPos(l, index + 1);
    int top = 0, visible = 0;
    XtVaGetValues(l, XmNtopItemPosition, &top, XmNvisibleItemCount, &visible, NULL);
    if (index + 1 < top) XmListSetPos(l, index + 1);
    else if (index + 1 >= top + visible) XmListSetBottomPos(l, index + 1);
}

Widget vbox(Widget parent, const char* name, int spacing) {
    return XtVaCreateManagedWidget(name, xmRowColumnWidgetClass, parent, XmNorientation, XmVERTICAL, XmNpacking,
                                   XmPACK_TIGHT, XmNspacing, Dimension(spacing), XmNmarginWidth, 0, XmNmarginHeight,
                                   0, XmNisAligned, False, NULL);
}

Widget hbox(Widget parent, const char* name, int spacing) {
    return XtVaCreateManagedWidget(name, xmRowColumnWidgetClass, parent, XmNorientation, XmHORIZONTAL, XmNpacking,
                                   XmPACK_TIGHT, XmNspacing, Dimension(spacing), XmNmarginWidth, 0, XmNmarginHeight,
                                   0, XmNentryVerticalAlignment, XmALIGNMENT_CENTER, NULL);
}

Widget group(Widget parent, const std::string& title, const char* name) {
    Widget frame = XtVaCreateManagedWidget(name, xmFrameWidgetClass, parent, XmNmarginWidth, 8, XmNmarginHeight, 6,
                                           XmNshadowType, XmSHADOW_ETCHED_IN, NULL);
    XmStr s(title);
    XtVaCreateManagedWidget("title", xmLabelWidgetClass, frame, XmNlabelString, (XmString)s, XmNframeChildType,
                            XmFRAME_TITLE_CHILD, NULL);
    return XtVaCreateManagedWidget("content", xmRowColumnWidgetClass, frame, XmNorientation, XmVERTICAL, XmNpacking,
                                   XmPACK_TIGHT, XmNspacing, 4, XmNmarginWidth, 0, XmNmarginHeight, 0,
                                   XmNframeChildType, XmFRAME_WORKAREA_CHILD, NULL);
}

Widget separator(Widget parent) { return XtVaCreateManagedWidget("sep", xmSeparatorWidgetClass, parent, NULL); }

void set_sensitive(Widget w, bool sensitive) {
    if (w && bool(XtIsSensitive(w)) != sensitive) XtSetSensitive(w, sensitive);
}

void set_label(Widget w, const std::string& text) {
    XmStr s(text);
    XtVaSetValues(w, XmNlabelString, (XmString)s, NULL);
}

void set_tooltip(Widget w, const std::string& text) {
    XmStr s(text);
    XtVaSetValues(w, XmNtoolTipString, (XmString)s, NULL);
}

void no_traversal(Widget w) { XtVaSetValues(w, XmNtraversalOn, False, NULL); }

// --- Dialogs ------------------------------------------------------------------

Dialog::Dialog(Widget owner, const std::string& title, const char* name) {
    shell_ = XtVaCreatePopupShell(name, xmDialogShellWidgetClass, owner_shell(owner), XmNtitle, title.c_str(),
                                  XmNdeleteResponse, XmDO_NOTHING, XmNallowShellResize, True, NULL);
    const Atom wm_delete = XmInternAtom(g_ui.dpy, const_cast<char*>("WM_DELETE_WINDOW"), False);
    auto* closure = new Closure{[this] { close(cancel_result_); }, nullptr};
    XmAddWMProtocolCallback(shell_, wm_delete, closure_trampoline, closure);
    XtAddCallback(shell_, XmNdestroyCallback, closure_free, closure);
    form_ = XtVaCreateWidget("form", xmFormWidgetClass, shell_, XmNdialogStyle, XmDIALOG_FULL_APPLICATION_MODAL,
                             XmNmarginWidth, 10, XmNmarginHeight, 10, XmNautoUnmanage, False, XmNnoResize, False,
                             XmNresizePolicy, XmRESIZE_ANY, NULL);
    buttons_ = XtVaCreateManagedWidget("buttons", xmRowColumnWidgetClass, form_, XmNorientation, XmHORIZONTAL,
                                       XmNpacking, XmPACK_COLUMN, XmNspacing, 8, XmNmarginWidth, 0, XmNmarginHeight,
                                       0, XmNbottomAttachment, XmATTACH_FORM, XmNrightAttachment, XmATTACH_FORM, NULL);
    Widget sep = XtVaCreateManagedWidget("sep", xmSeparatorWidgetClass, form_, XmNleftAttachment, XmATTACH_FORM,
                                         XmNrightAttachment, XmATTACH_FORM, XmNbottomAttachment, XmATTACH_WIDGET,
                                         XmNbottomWidget, buttons_, XmNbottomOffset, 8, NULL);
    content_ = XtVaCreateManagedWidget("content", xmRowColumnWidgetClass, form_, XmNorientation, XmVERTICAL,
                                       XmNpacking, XmPACK_TIGHT, XmNspacing, 6, XmNmarginWidth, 0, XmNmarginHeight, 0,
                                       XmNisAligned, False,
                                       XmNtopAttachment, XmATTACH_FORM, XmNleftAttachment, XmATTACH_FORM,
                                       XmNrightAttachment, XmATTACH_FORM, XmNbottomAttachment, XmATTACH_WIDGET,
                                       XmNbottomWidget, sep, XmNbottomOffset, 8, NULL);
}

Dialog::~Dialog() {
    if (open_) --g_modal;
    if (shell_) XtDestroyWidget(shell_);
}

Widget Dialog::add_button(const std::string& text, int result, std::function<bool()> fn, bool is_default) {
    XmStr s(text);
    Widget b = XtVaCreateManagedWidget("button", xmPushButtonWidgetClass, buttons_, XmNlabelString, (XmString)s,
                                       XmNshowAsDefault, is_default ? 1 : 0, XmNdefaultButtonShadowThickness, 1,
                                       NULL);
    on(b, XmNactivateCallback, [this, b, result, fn = std::move(fn)] {
        bool ok = true;
        if (fn) {
            ok = false;
            guarded(b, [&] { ok = fn(); });
        }
        if (ok) close(result);
    });
    XtVaSetValues(b, XmNuserData, (XtPointer)(intptr_t)(result + 1), NULL);
    if (is_default) set_default_button(b);
    return b;
}

void Dialog::set_default_button(Widget b) { XtVaSetValues(form_, XmNdefaultButton, b, NULL); }

int Dialog::run() {
    // Escape: the button whose result is the cancel result.
    WidgetList kids = nullptr;
    Cardinal count = 0;
    XtVaGetValues(buttons_, XmNchildren, &kids, XmNnumChildren, &count, NULL);
    for (Cardinal i = 0; i < count; ++i) {
        XtPointer data = nullptr;
        XtVaGetValues(kids[i], XmNuserData, &data, NULL);
        if (int(intptr_t(data)) - 1 == cancel_result_) XtVaSetValues(form_, XmNcancelButton, kids[i], NULL);
    }
    done_ = false;
    open_ = true;
    ++g_modal;
    if (!centred_) {
        centre_orphan(form_);
        centred_ = true;
    }
    XtManageChild(form_);
    if (initial_focus_) XmProcessTraversal(initial_focus_, XmTRAVERSE_CURRENT);
    while (!done_ && !g_quitting) XtAppProcessEvent(g_ui.app, XtIMAll);
    if (XtIsManaged(form_)) XtUnmanageChild(form_);
    open_ = false;
    --g_modal;
    return done_ ? result_ : cancel_result_;
}

void Dialog::close(int result) {
    result_ = result;
    done_ = true;
}

bool modal_open() { return g_modal > 0; }

void error_box(Widget owner, const std::string& text) {
    if (!g_ui.app) return;
    run_message(owner, XmDIALOG_ERROR, text, "OK", nullptr, nullptr, false);
}

void info_box(Widget owner, const std::string& text) {
    if (!g_ui.app) return;
    run_message(owner, XmDIALOG_INFORMATION, text, "OK", nullptr, nullptr, false);
}

void warning_box(Widget owner, const std::string& text) {
    if (!g_ui.app) return;
    run_message(owner, XmDIALOG_WARNING, text, "OK", nullptr, nullptr, false);
}

bool ask_yes_no(Widget owner, const std::string& text, bool warning, bool default_no) {
    if (!g_ui.app) return false;
    return run_message(owner, warning ? XmDIALOG_WARNING : XmDIALOG_QUESTION, text, "Yes", "No", nullptr,
                       default_no) == XmCR_OK;
}

SaveChoice ask_save(Widget owner, const std::string& text) {
    Dialog d(owner, "em34xx", "askSave");
    label(d.content(), wrap(text));
    d.set_cancel_result(int(SaveChoice::Cancel));
    d.add_button("Save", int(SaveChoice::Save), nullptr, true);
    d.add_button("Don't Save", int(SaveChoice::Discard));
    d.add_button("Cancel", int(SaveChoice::Cancel));
    return SaveChoice(d.run());
}

std::string choose_file(Widget owner, const std::string& title, const std::string& dir, const std::string& pattern,
                        bool save, const std::string& name) {
    XmStr t(title), d(dir), p(pattern);
    Arg args[5];
    int n = 0;
    XtSetArg(args[n], XmNdialogTitle, (XmString)t); ++n;
    XtSetArg(args[n], XmNdirectory, (XmString)d); ++n;
    XtSetArg(args[n], XmNpattern, (XmString)p); ++n;
    XtSetArg(args[n], XmNdialogStyle, XmDIALOG_FULL_APPLICATION_MODAL); ++n;
    XtSetArg(args[n], XmNmustMatch, save ? False : True); ++n;
    Widget box = XmCreateFileSelectionDialog(owner_shell(owner), const_cast<char*>("fileSelection"), args, n);
    Widget shell = XtParent(box);
    XtVaSetValues(shell, XmNdeleteResponse, XmDO_NOTHING, NULL);
    XtUnmanageChild(XmFileSelectionBoxGetChild(box, XmDIALOG_HELP_BUTTON));
    if (save && !name.empty()) {
        std::string full = dir;
        if (!full.empty() && full.back() != '/') full += '/';
        full += name;
        XmStr s(full);
        XtVaSetValues(box, XmNtextString, (XmString)s, NULL);
    }
    struct State {
        bool done = false;
        std::string chosen;
    } st;
    on_call(box, XmNokCallback, [&](XtPointer call) {
        auto* cbs = static_cast<XmFileSelectionBoxCallbackStruct*>(call);
        st.chosen = to_utf8(cbs->value);
        // A folder: Motif descends into it on double click; OK on one is not
        // a choice.
        std::error_code ec;
        if (st.chosen.empty() || std::filesystem::is_directory(st.chosen, ec)) {
            st.chosen.clear();
            return;
        }
        st.done = true;
    });
    on(box, XmNcancelCallback, [&] {
        st.chosen.clear();
        st.done = true;
    });
    const Atom wm_delete = XmInternAtom(g_ui.dpy, const_cast<char*>("WM_DELETE_WINDOW"), False);
    auto* closure = new Closure{[&] {
                                    st.chosen.clear();
                                    st.done = true;
                                },
                                nullptr};
    XmAddWMProtocolCallback(shell, wm_delete, closure_trampoline, closure);
    centre_orphan(box);
    XtManageChild(box);
    ++g_modal;
    while (!st.done && !g_quitting) XtAppProcessEvent(g_ui.app, XtIMAll);
    --g_modal;
    XtDestroyWidget(shell);
    delete closure;
    return g_quitting ? std::string() : st.chosen;
}

// --- Glyphs -------------------------------------------------------------------

Pixmap glyph(const char* name, int size, Widget on_widget) {
    Pixel bg = 0;
    XtVaGetValues(on_widget, XmNbackground, &bg, NULL);
    static std::map<std::tuple<std::string, int, Pixel>, Pixmap> cache;
    const auto key = std::make_tuple(std::string(name), size, bg);
    if (auto it = cache.find(key); it != cache.end()) return it->second;

    Display* dpy = XtDisplay(on_widget);
    const int screen = DefaultScreen(dpy);
    XColor c;
    c.pixel = bg;
    XQueryColor(dpy, DefaultColormap(dpy, screen), &c);
    const int br = c.red >> 8, bgg = c.green >> 8, bb = c.blue >> 8;
    const bool dark = (br * 299 + bgg * 587 + bb * 114) / 1000 < 128;
    auto find = [](const std::string& n) -> const GlyphData* {
        for (size_t i = 0; i < kGlyphCount; ++i)
            if (n == kGlyphs[i].name) return &kGlyphs[i];
        return nullptr;
    };
    const std::string sz = "-" + std::to_string(size);
    const GlyphData* g = dark ? find(std::string(name) + "-dark" + sz) : nullptr;
    if (!g) g = find(std::string(name) + sz);
    if (!g) {
        cache[key] = None;
        return None;
    }
    png_image img;
    std::memset(&img, 0, sizeof img);
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, g->data, g->size)) {
        cache[key] = None;
        return None;
    }
    img.format = PNG_FORMAT_RGBA;
    std::vector<unsigned char> rgba(PNG_IMAGE_SIZE(img));
    if (!png_image_finish_read(&img, nullptr, rgba.data(), 0, nullptr)) {
        png_image_free(&img);
        cache[key] = None;
        return None;
    }
    const int w = int(img.width), h = int(img.height);
    // Drawn on the widget's background: Motif's pixmap labels have no alpha.
    Visual* vis = DefaultVisual(dpy, screen);
    const int depth = DefaultDepth(dpy, screen);
    XImage* xi = XCreateImage(dpy, vis, unsigned(depth), ZPixmap, 0, nullptr, unsigned(w), unsigned(h), 32, 0);
    xi->data = static_cast<char*>(std::malloc(size_t(xi->bytes_per_line) * size_t(h)));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const unsigned char* p = &rgba[(size_t(y) * size_t(w) + size_t(x)) * 4];
            const int a = p[3];
            XColor px;
            px.red = (unsigned short)(((p[0] * a + br * (255 - a)) / 255) * 257);
            px.green = (unsigned short)(((p[1] * a + bgg * (255 - a)) / 255) * 257);
            px.blue = (unsigned short)(((p[2] * a + bb * (255 - a)) / 255) * 257);
            // TrueColor: the pixel is the channels shifted into the masks.
            auto place = [](unsigned v16, unsigned long mask) {
                if (!mask) return 0UL;
                int shift = 0;
                while (!((mask >> shift) & 1)) ++shift;
                int bits = 0;
                while ((mask >> (shift + bits)) & 1) ++bits;
                return (((unsigned long)v16 >> (16 - bits)) << shift) & mask;
            };
            XPutPixel(xi, x, y, place(px.red, vis->red_mask) | place(px.green, vis->green_mask) |
                                    place(px.blue, vis->blue_mask));
        }
    Pixmap pm = XCreatePixmap(dpy, RootWindow(dpy, screen), unsigned(w), unsigned(h), unsigned(depth));
    GC gc = XCreateGC(dpy, pm, 0, nullptr);
    XPutImage(dpy, pm, gc, xi, 0, 0, 0, 0, unsigned(w), unsigned(h));
    XFreeGC(dpy, gc);
    XDestroyImage(xi);
    png_image_free(&img);
    cache[key] = pm;
    return pm;
}

bool encode_png(const uint32_t* argb, int width, int height, std::vector<unsigned char>& out) {
    if (!argb || width <= 0 || height <= 0) return false;
    std::vector<unsigned char> rgb(size_t(width) * size_t(height) * 3);
    for (size_t i = 0; i < size_t(width) * size_t(height); ++i) {
        rgb[i * 3] = (unsigned char)(argb[i] >> 16);
        rgb[i * 3 + 1] = (unsigned char)(argb[i] >> 8);
        rgb[i * 3 + 2] = (unsigned char)argb[i];
    }
    png_image img;
    std::memset(&img, 0, sizeof img);
    img.version = PNG_IMAGE_VERSION;
    img.width = png_uint_32(width);
    img.height = png_uint_32(height);
    img.format = PNG_FORMAT_RGB;
    png_alloc_size_t size = 0;
    if (!png_image_write_to_memory(&img, nullptr, &size, 0, rgb.data(), 0, nullptr)) return false;
    out.resize(size);
    if (!png_image_write_to_memory(&img, out.data(), &size, 0, rgb.data(), 0, nullptr)) return false;
    out.resize(size);
    return true;
}

// --- Files and the desktop ----------------------------------------------------

std::string user_folder() {
    if (const char* env = std::getenv("EM34XX_USER_DIR"); env && *env) return env;
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg && xdg[0] == '/') return std::string(xdg) + "/em34xx";
    if (const char* home = std::getenv("HOME"); home && *home) return std::string(home) + "/.local/share/em34xx";
    return std::string();
}

bool file_in_folder(const std::string& file, const std::string& folder) {
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(file).parent_path();
    return std::filesystem::equivalent(dir.empty() ? std::filesystem::path(".") : dir, folder, ec) && !ec;
}

namespace {
bool on_path(const char* program) {
    const char* path = std::getenv("PATH");
    if (!path) return false;
    std::string p = path;
    size_t start = 0;
    while (start <= p.size()) {
        const size_t end = p.find(':', start);
        const std::string dir = p.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!dir.empty() && access((dir + "/" + program).c_str(), X_OK) == 0) return true;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return false;
}
} // namespace

void open_with_desktop(Widget owner, const std::string& path) {
#ifdef __APPLE__
    const char* opener = "open";
#else
    const char* opener = "xdg-open";
#endif
    if (!on_path(opener)) {
        error_box(owner, "Cannot open " + path + ": " + opener + " is not installed.\n\nThe path is " + path + ".");
        return;
    }
    // Twice forked: the opener is nobody's child here, so no zombie waits.
    const pid_t child = fork();
    if (child == 0) {
        if (fork() == 0) {
            execlp(opener, opener, path.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
        _exit(0);
    }
    if (child > 0) {
        int status = 0;
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
        }
    }
}

} // namespace em34xx::motif
