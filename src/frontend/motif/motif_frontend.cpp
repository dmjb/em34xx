// SPDX-License-Identifier: GPL-3.0-or-later
#include "frontend/motif/motif_frontend.hpp"

#include "app/application.hpp"
#include "frontend/motif/motif_keys.hpp"
#include "machine/emulator.hpp"
#include "present/display_profile.hpp"
#include "util/log.hpp"
#include "util/strings.hpp"

#include <Xm/CascadeB.h>
#include <Xm/DrawingA.h>
#include <Xm/Label.h>
#include <Xm/MainW.h>
#include <Xm/Protocols.h>
#include <Xm/PushB.h>
#include <Xm/RowColumn.h>
#include <Xm/Separator.h>
#include <Xm/Xm.h>
#include <X11/XKBlib.h>
#include <X11/Xutil.h>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <vector>

namespace em34xx {

namespace {

using steady = std::chrono::steady_clock;

// The machine may report a change after every execution slice; fetch the
// raster at most once per refresh interval (that fetch holds the machine
// lock), as the SDL front end does.
constexpr int kMinRasterIntervalMs = 15;
// Title, run state and quit checks when nothing else wakes the loop.
constexpr unsigned long kTickMs = 100;

// Xt's defaults are bitmap fonts in the X server's font path, which a
// current server may not have at a readable size: ask for Xft instead.
// The user's own resources (~/.Xdefaults, xrdb) still win.
String kFallbackResources[] = {
    const_cast<char*>("*renderTable: rt"),
    const_cast<char*>("*rt.fontType: FONT_IS_XFT"),
    const_cast<char*>("*rt.fontName: Sans"),
    const_cast<char*>("*rt.fontSize: 10"),
    const_cast<char*>("*drawing.background: black"),
    nullptr,
};

// The X server gone (killed, the session ended, the network dropped):
// Xlib calls this and then exits the process, so the run() that would have
// returned and let Application finish never does. Stop the emulator and
// write battery-backed RAM (--nvram) here instead. Main thread only, like
// every Xlib call that can get here.
Application* g_app_for_io_error = nullptr;

int on_x_io_error(Display* dpy) {
    LOG_ERROR("video", "lost the connection to the X display %s", dpy ? DisplayString(dpy) : "");
    if (Application* app = g_app_for_io_error) {
        g_app_for_io_error = nullptr;
        app->finish();
        std::string error;
        app->flush_persistent_state(error);   // logs its own errors
    }
    return 0;   // Xlib exits with status 1
}

class MotifFrontend : public Frontend {
public:
    MotifFrontend() = default;
    ~MotifFrontend() override {
        if (pipe_[0] >= 0) close(pipe_[0]);
        if (pipe_[1] >= 0) close(pipe_[1]);
    }
    const char* name() const override { return "motif"; }
    bool run(Application& app, const FrontendOptions& opts, std::string& error) override;
    void request_quit() override {
        quit_.store(true);
        wake();
    }
    void set_title(const std::string& title) override {
        {
            std::lock_guard<std::mutex> lock(text_mutex_);
            title_ = title;
            have_title_ = true;
        }
        wake();
    }
    void set_status(const std::string& status) override {
        {
            std::lock_guard<std::mutex> lock(text_mutex_);
            status_ = status;
        }
        wake();
    }

private:
    // Any thread: make the UI thread look at the emulator and the texts.
    // One byte in the pipe at a time.
    void wake() {
        if (pipe_[1] < 0 || wake_pending_.exchange(true)) return;
        const char b = 1;
        (void)!write(pipe_[1], &b, 1);
    }

    // --- UI thread ---------------------------------------------------------
    bool open_display(std::string& error);
    void build_window();
    void build_keymap();
    bool check_visual(std::string& error);
    void update_texts();
    void schedule_raster();
    void raster();
    void put_rows(int row0, int row1);
    void key(XKeyEvent& e);
    void release_all_keys();
    bool should_quit() const { return quit_.load() || emu_->quit_requested(); }

    static void on_pipe(XtPointer self, int* fd, XtInputId* id);
    static void on_tick(XtPointer self, XtIntervalId* id);
    static void on_raster_timer(XtPointer self, XtIntervalId* id);
    static void on_expose(Widget w, XtPointer self, XtPointer call);
    static void on_resize(Widget w, XtPointer self, XtPointer call);
    static void on_key(Widget w, XtPointer self, XEvent* e, Boolean* go_on);
    static void on_focus(Widget w, XtPointer self, XEvent* e, Boolean* go_on);
    static void on_close(Widget w, XtPointer self, XtPointer call);
    static void on_menu(Widget w, XtPointer self, XtPointer call);

    Application* app_ = nullptr;
    Emulator* emu_ = nullptr;
    FrontendOptions opts_;

    std::atomic<bool> quit_{false};
    std::atomic<bool> wake_pending_{false};
    int pipe_[2] = {-1, -1};
    std::mutex text_mutex_;
    std::string title_;
    bool have_title_ = false;
    std::string status_;

    XtAppContext xt_ = nullptr;
    Display* dpy_ = nullptr;
    Widget shell_ = nullptr, main_ = nullptr, drawing_ = nullptr, status_label_ = nullptr;
    GC gc_ = nullptr;
    Visual* visual_ = nullptr;
    int depth_ = 0;
    bool native_rgb_ = false;   // the server's pixels are 0x00RRGGBB in 32 bits
    int shift_r_ = 0, shift_g_ = 0, shift_b_ = 0;
    unsigned long mask_r_ = 0, mask_g_ = 0, mask_b_ = 0;

    std::array<uint16_t, 256> hid_of_keycode_{};
    std::array<bool, 256> key_down_{};

    Framebuffer fb_;
    CrtRenderer crt_;
    std::vector<uint32_t> image_;   // 0xAARRGGBB rows, out_w_ x out_h_
    std::vector<uint32_t> conv_;    // in the server's pixel format, when it differs
    XImage* ximage_ = nullptr;
    int out_w_ = 0, out_h_ = 0;
    uint64_t seen_generation_ = 0;
    bool raster_timer_ = false;
    steady::time_point last_raster_{};
    std::string last_title_;
    std::string last_status_ = "\x01";   // nothing shown yet: the first status, even "", is set
};

// --- construction -----------------------------------------------------------

bool MotifFrontend::open_display(std::string& error) {
    XtToolkitInitialize();
    xt_ = XtCreateApplicationContext();
    XtAppSetFallbackResources(xt_, kFallbackResources);
    int argc = 1;
    char prog[] = "em34xx-motif";
    char* argv[] = {prog, nullptr};
    // XtOpenDisplay, not XtAppInitialize: that one exits the process when
    // there is no display.
    dpy_ = XtOpenDisplay(xt_, nullptr, "em34xx-motif", "Em34xx", nullptr, 0, &argc, argv);
    if (!dpy_) {
        const char* d = getenv("DISPLAY");
        error = format("cannot open the X display (DISPLAY=%s)", d ? d : "unset");
        return false;
    }
    return true;
}

bool MotifFrontend::check_visual(std::string& error) {
    const int screen = DefaultScreen(dpy_);
    visual_ = DefaultVisual(dpy_, screen);
    depth_ = DefaultDepth(dpy_, screen);
    if (visual_->c_class != TrueColor || (depth_ != 24 && depth_ != 32)) {
        error = format("the X display's default visual is not 24-bit TrueColor (class %d, depth %d)",
                       visual_->c_class, depth_);
        return false;
    }
    int count = 0;
    XPixmapFormatValues* formats = XListPixmapFormats(dpy_, &count);
    int bpp = 0;
    for (int i = 0; i < count; ++i)
        if (formats[i].depth == depth_) bpp = formats[i].bits_per_pixel;
    if (formats) XFree(formats);
    if (bpp != 32) {
        error = format("the X display stores depth-%d pixels in %d bits, not 32", depth_, bpp);
        return false;
    }
    mask_r_ = visual_->red_mask;
    mask_g_ = visual_->green_mask;
    mask_b_ = visual_->blue_mask;
    native_rgb_ = mask_r_ == 0xFF0000 && mask_g_ == 0xFF00 && mask_b_ == 0xFF;
    // Shift that moves an 8-bit channel to the top of its mask.
    auto shift_for = [](unsigned long mask) {
        int top = 0;
        while (top < 32 && (mask >> top) > 1) ++top;
        return top - 7;   // negative for a channel narrower than 8 bits
    };
    shift_r_ = shift_for(mask_r_);
    shift_g_ = shift_for(mask_g_);
    shift_b_ = shift_for(mask_b_);
    return true;
}

// Keycode -> HID usage, by XKB key name (motif_keys.cpp).
void MotifFrontend::build_keymap() {
    hid_of_keycode_.fill(0);
    int opcode = 0, event = 0, err = 0, major = XkbMajorVersion, minor = XkbMinorVersion;
    if (!XkbQueryExtension(dpy_, &opcode, &event, &err, &major, &minor)) {
        LOG_WARN("input", "the X server has no XKB extension: the keyboard will not work");
        return;
    }
    XkbDescPtr xkb = XkbGetMap(dpy_, 0, XkbUseCoreKbd);
    if (!xkb) return;
    int mapped = 0, named = 0;
    if (XkbGetNames(dpy_, XkbKeyNamesMask | XkbKeyAliasesMask, xkb) == Success && xkb->names && xkb->names->keys) {
        for (int kc = xkb->min_key_code; kc <= xkb->max_key_code && kc < 256; ++kc) {
            const char* name = xkb->names->keys[kc].name;
            if (!name[0]) continue;
            ++named;
            uint32_t hid = motif::hid_from_xkb_name(name);
            // A real name the table does not know may have an alias it does.
            for (int a = 0; !hid && a < xkb->names->num_key_aliases; ++a) {
                const XkbKeyAliasRec& al = xkb->names->key_aliases[a];
                if (std::strncmp(al.real, name, XkbKeyNameLength) == 0) hid = motif::hid_from_xkb_name(al.alias);
            }
            if (hid) {
                hid_of_keycode_[size_t(kc)] = uint16_t(hid);
                ++mapped;
            } else {
                TN_LOG("input", Debug, "motif: keycode %d (%.4s) has no HID usage", kc, name);
            }
        }
    }
    XkbFreeKeyboard(xkb, 0, True);
    LOG_INFO("input", "motif: %d of %d named keys mapped by XKB key name", mapped, named);
    if (mapped == 0) LOG_WARN("input", "the X server names no keys the terminal knows: the keyboard will not work");
    // Held keys repeat as presses only, without the releases between, so a
    // repeat is a press of a key already down (the terminal does its own
    // typematic).
    Bool supported = False;
    XkbSetDetectableAutoRepeat(dpy_, True, &supported);
    if (!supported) LOG_WARN("input", "the X server cannot report key repeat as such: held keys may chatter");
}

void MotifFrontend::build_window() {
    Arg args[8];
    int n = 0;
    XtSetArg(args[n], XmNdeleteResponse, XmDO_NOTHING); ++n;
    XtSetArg(args[n], XmNtitle, opts_.title.c_str()); ++n;
    shell_ = XtAppCreateShell("em34xx-motif", "Em34xx", applicationShellWidgetClass, dpy_, args, n);
    const Atom wm_delete = XmInternAtom(dpy_, const_cast<char*>("WM_DELETE_WINDOW"), False);
    XmAddWMProtocolCallback(shell_, wm_delete, on_close, this);

    main_ = XmCreateMainWindow(shell_, const_cast<char*>("main"), nullptr, 0);
    XtManageChild(main_);

    // Menu bar: one Terminal menu. No mnemonics and no F10 accelerator: the
    // keyboard belongs to the terminal.
    n = 0;
    XtSetArg(args[n], XmNtraversalOn, False); ++n;
    Widget bar = XmCreateMenuBar(main_, const_cast<char*>("menubar"), args, n);
    XtVaSetValues(bar, XmNmenuAccelerator, "", NULL);
    Widget menu = XmCreatePulldownMenu(bar, const_cast<char*>("terminalMenu"), nullptr, 0);
    struct Item {
        const char* name;
        const char* label;
        intptr_t id;
    };
    const Item items[] = {
        {"powerOn", "Power On", 1}, {"powerOff", "Power Off", 2}, {"reset", "Reset", 3},
        {nullptr, nullptr, 0},      {"quit", "Quit", 4},
    };
    for (const Item& it : items) {
        if (!it.name) {
            XtManageChild(XmCreateSeparator(menu, const_cast<char*>("sep"), nullptr, 0));
            continue;
        }
        XmString label = XmStringCreateLocalized(const_cast<char*>(it.label));
        Widget b = XtVaCreateManagedWidget(it.name, xmPushButtonWidgetClass, menu, XmNlabelString, label,
                                           XmNuserData, reinterpret_cast<XtPointer>(it.id), NULL);
        XmStringFree(label);
        XtAddCallback(b, XmNactivateCallback, on_menu, this);
    }
    XmString tlabel = XmStringCreateLocalized(const_cast<char*>("Terminal"));
    XtVaCreateManagedWidget("terminal", xmCascadeButtonWidgetClass, bar, XmNlabelString, tlabel, XmNsubMenuId, menu,
                            NULL);
    XmStringFree(tlabel);
    XtManageChild(bar);

    // The picture: the aspect-corrected frame times the scale factor, shrunk
    // to fit the screen.
    emu_->with_machine([&](Machine& m) { render_presented(m, fb_); });
    int w = fb_.presented_width() * std::max(1, opts_.scale);
    int h = fb_.presented_height() * std::max(1, opts_.scale);
    const int screen = DefaultScreen(dpy_);
    const double fit = std::min(0.9 * DisplayWidth(dpy_, screen) / w, 0.85 * DisplayHeight(dpy_, screen) / h);
    if (fit < 1.0) {
        w = int(w * fit);
        h = int(h * fit);
    }
    drawing_ = XtVaCreateManagedWidget("drawing", xmDrawingAreaWidgetClass, main_, XmNwidth, Dimension(w),
                                       XmNheight, Dimension(h), XmNresizePolicy, XmRESIZE_NONE, XmNtraversalOn, True,
                                       XmNbackground, BlackPixel(dpy_, screen), NULL);
    XtAddCallback(drawing_, XmNexposeCallback, on_expose, this);
    XtAddCallback(drawing_, XmNresizeCallback, on_resize, this);
    // Ahead of the translation manager, so Motif's own key bindings (Tab
    // traversal, osfHelp...) never see the keys.
    XtInsertEventHandler(drawing_, KeyPressMask | KeyReleaseMask, False, on_key, this, XtListHead);
    XtInsertEventHandler(drawing_, FocusChangeMask, False, on_focus, this, XtListHead);

    status_label_ = XtVaCreateManagedWidget("status", xmLabelWidgetClass, main_, XmNalignment, XmALIGNMENT_BEGINNING,
                                            NULL);
    XmMainWindowSetAreas(main_, bar, nullptr, nullptr, nullptr, drawing_);
    XtVaSetValues(main_, XmNmessageWindow, status_label_, NULL);

    XtRealizeWidget(shell_);
    gc_ = XCreateGC(dpy_, XtWindow(drawing_), 0, nullptr);
    XmProcessTraversal(drawing_, XmTRAVERSE_CURRENT);
}

// --- texts --------------------------------------------------------------------

void MotifFrontend::update_texts() {
    std::string title, status;
    {
        std::lock_guard<std::mutex> lock(text_mutex_);
        title = format("%s - %s", (have_title_ ? title_ : opts_.title).c_str(),
                       emu_->running() ? "running" : "stopped");
        status = status_;
    }
    if (title != last_title_) {
        XtVaSetValues(shell_, XmNtitle, title.c_str(), NULL);
        last_title_ = title;
    }
    if (status != last_status_) {
        // A label with no text collapses: keep a space.
        XmString s = XmStringCreateLocalized(const_cast<char*>(status.empty() ? " " : status.c_str()));
        XtVaSetValues(status_label_, XmNlabelString, s, NULL);
        XmStringFree(s);
        last_status_ = status;
    }
}

// --- picture ------------------------------------------------------------------

void MotifFrontend::schedule_raster() {
    if (raster_timer_) return;
    const auto due = last_raster_ + std::chrono::milliseconds(kMinRasterIntervalMs);
    const auto now = steady::now();
    const long ms = due > now ? long(std::chrono::duration_cast<std::chrono::milliseconds>(due - now).count()) + 1 : 0;
    raster_timer_ = true;
    XtAppAddTimeOut(xt_, (unsigned long)ms, on_raster_timer, this);
}

void MotifFrontend::raster() {
    last_raster_ = steady::now();
    seen_generation_ = emu_->display_generation();
    emu_->with_machine([&](Machine& m) { render_presented(m, fb_); });

    Dimension ww = 0, wh = 0;
    XtVaGetValues(drawing_, XmNwidth, &ww, XmNheight, &wh, NULL);
    int out_w = 1, out_h = 1;
    crt_fit(fb_, std::max(1, int(ww)), std::max(1, int(wh)), out_w, out_h);
    if (!ximage_ || out_w != out_w_ || out_h != out_h_) {
        if (ximage_) {
            ximage_->data = nullptr;   // ours, not Xlib's to free
            XDestroyImage(ximage_);
        }
        out_w_ = out_w;
        out_h_ = out_h;
        image_.assign(size_t(out_w) * size_t(out_h), 0);
        if (!native_rgb_) conv_.assign(image_.size(), 0);
        ximage_ = XCreateImage(dpy_, visual_, unsigned(depth_), ZPixmap, 0, nullptr, unsigned(out_w),
                               unsigned(out_h), 32, out_w * 4);
        // The rows are in this machine's byte order; Xlib swaps if the
        // server's differs.
        const uint32_t one = 1;
        unsigned char first = 0;
        std::memcpy(&first, &one, 1);
        ximage_->byte_order = first ? LSBFirst : MSBFirst;
        crt_.invalidate();
        XClearWindow(dpy_, XtWindow(drawing_));
    }
    const CrtRenderer::Rows rows = crt_.render(fb_, out_w_, out_h_, opts_.crt, image_);
    if (!rows.empty()) put_rows(rows.row0, rows.row1);
}

void MotifFrontend::put_rows(int row0, int row1) {
    if (!ximage_ || row0 >= row1) return;
    if (native_rgb_) {
        ximage_->data = reinterpret_cast<char*>(image_.data());
    } else {
        auto place = [](uint32_t c, int shift, unsigned long mask) -> uint32_t {
            return uint32_t((shift >= 0 ? (unsigned long)c << shift : (unsigned long)c >> -shift) & mask);
        };
        for (size_t i = size_t(row0) * size_t(out_w_); i < size_t(row1) * size_t(out_w_); ++i) {
            const uint32_t p = image_[i];
            conv_[i] = place((p >> 16) & 0xFF, shift_r_, mask_r_) | place((p >> 8) & 0xFF, shift_g_, mask_g_) |
                       place(p & 0xFF, shift_b_, mask_b_);
        }
        ximage_->data = reinterpret_cast<char*>(conv_.data());
    }
    Dimension ww = 0, wh = 0;
    XtVaGetValues(drawing_, XmNwidth, &ww, XmNheight, &wh, NULL);
    // 1:1 in window pixels, centred (letterboxed on the black background).
    const int x = (int(ww) - out_w_) / 2, y = (int(wh) - out_h_) / 2;
    XPutImage(dpy_, XtWindow(drawing_), gc_, ximage_, 0, row0, x, y + row0, unsigned(out_w_), unsigned(row1 - row0));
    XFlush(dpy_);
}

// --- keyboard -----------------------------------------------------------------

void MotifFrontend::key(XKeyEvent& e) {
    const bool pressed = e.type == KeyPress;
    const unsigned kc = e.keycode & 0xFF;
    TN_LOG("input", Trace, "motif %s keycode %u state %04X t=%lu ms", pressed ? "down" : "up  ", kc, e.state,
           (unsigned long)e.time);
    if (pressed == key_down_[kc]) return;   // a repeat (or a release we never saw pressed)
    key_down_[kc] = pressed;
    const uint32_t hid = hid_of_keycode_[kc];
    if (!hid) return;
    HostKeyEvent ev;
    ev.hid_usage = hid;
    ev.pressed = pressed;
    emu_->with_machine([&](Machine& m) { m.key_event(ev); });
}

// Focus gone (a menu, another window): the keys held now will be let go
// where the terminal cannot see it.
void MotifFrontend::release_all_keys() {
    for (unsigned kc = 0; kc < 256; ++kc) {
        if (!key_down_[kc]) continue;
        key_down_[kc] = false;
        if (const uint32_t hid = hid_of_keycode_[kc]) {
            HostKeyEvent ev;
            ev.hid_usage = hid;
            ev.pressed = false;
            emu_->with_machine([&](Machine& m) { m.key_event(ev); });
        }
    }
}

// --- callbacks ----------------------------------------------------------------

void MotifFrontend::on_pipe(XtPointer p, int* fd, XtInputId*) {
    auto* self = static_cast<MotifFrontend*>(p);
    char buf[64];
    while (read(*fd, buf, sizeof buf) > 0) {
    }
    self->wake_pending_.store(false);
    if (self->should_quit()) {
        XtAppSetExitFlag(self->xt_);
        return;
    }
    self->update_texts();
    if (self->emu_->display_generation() != self->seen_generation_) self->schedule_raster();
}

void MotifFrontend::on_tick(XtPointer p, XtIntervalId*) {
    auto* self = static_cast<MotifFrontend*>(p);
    if (self->should_quit()) {
        XtAppSetExitFlag(self->xt_);
        return;
    }
    self->update_texts();
    if (self->emu_->display_generation() != self->seen_generation_) self->schedule_raster();
    XtAppAddTimeOut(self->xt_, kTickMs, on_tick, self);
}

void MotifFrontend::on_raster_timer(XtPointer p, XtIntervalId*) {
    auto* self = static_cast<MotifFrontend*>(p);
    self->raster_timer_ = false;
    self->raster();
}

void MotifFrontend::on_expose(Widget, XtPointer p, XtPointer call) {
    auto* self = static_cast<MotifFrontend*>(p);
    auto* cbs = static_cast<XmDrawingAreaCallbackStruct*>(call);
    // The last of a series of exposures repaints the whole picture.
    if (cbs && cbs->event && cbs->event->xexpose.count != 0) return;
    if (self->ximage_) self->put_rows(0, self->out_h_);
    else self->schedule_raster();
}

void MotifFrontend::on_resize(Widget, XtPointer p, XtPointer) {
    auto* self = static_cast<MotifFrontend*>(p);
    if (!XtIsRealized(self->drawing_)) return;
    self->schedule_raster();
}

void MotifFrontend::on_key(Widget, XtPointer p, XEvent* e, Boolean* go_on) {
    static_cast<MotifFrontend*>(p)->key(e->xkey);
    *go_on = False;
}

void MotifFrontend::on_focus(Widget, XtPointer p, XEvent* e, Boolean*) {
    auto* self = static_cast<MotifFrontend*>(p);
    TN_LOG("input", Debug, "motif focus %s", e->type == FocusIn ? "in" : "out");
    if (e->type == FocusOut) self->release_all_keys();
}

void MotifFrontend::on_close(Widget, XtPointer p, XtPointer) {
    auto* self = static_cast<MotifFrontend*>(p);
    self->emu_->request_quit(self->emu_->exit_code());
    XtAppSetExitFlag(self->xt_);
}

void MotifFrontend::on_menu(Widget w, XtPointer p, XtPointer) {
    auto* self = static_cast<MotifFrontend*>(p);
    XtPointer data = nullptr;
    XtVaGetValues(w, XmNuserData, &data, NULL);
    switch (reinterpret_cast<intptr_t>(data)) {
    case 1: self->app_->power_on(); break;
    case 2: self->app_->power_off(); break;
    case 3: self->app_->reset(); break;
    case 4:
        self->emu_->request_quit(self->emu_->exit_code());
        XtAppSetExitFlag(self->xt_);
        break;
    default: break;
    }
    self->update_texts();
}

// --- run ----------------------------------------------------------------------

bool MotifFrontend::run(Application& app, const FrontendOptions& opts, std::string& error) {
    app_ = &app;
    emu_ = &app.emulator();
    opts_ = opts;

    if (pipe(pipe_) != 0) {
        error = "cannot create the wake-up pipe";
        return false;
    }
    for (int fd : pipe_) {
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    if (!open_display(error)) return false;
    g_app_for_io_error = &app;
    XSetIOErrorHandler(on_x_io_error);
    struct Teardown {
        MotifFrontend& f;
        ~Teardown() {
            g_app_for_io_error = nullptr;
            f.emu_->set_display_callback(nullptr);
            if (f.ximage_) {
                f.ximage_->data = nullptr;
                XDestroyImage(f.ximage_);
                f.ximage_ = nullptr;
            }
            if (f.gc_) XFreeGC(f.dpy_, f.gc_);
            if (f.shell_) XtDestroyWidget(f.shell_);
            // Closes the display too.
            XtDestroyApplicationContext(f.xt_);
            f.xt_ = nullptr;
            f.dpy_ = nullptr;
        }
    } teardown{*this};
    if (!check_visual(error)) return false;
    LOG_INFO("video", "motif: %s, X server %s %d, %s, depth %d, %s pixels", XmVERSION_STRING, ServerVendor(dpy_),
             VendorRelease(dpy_), DisplayString(dpy_), depth_, native_rgb_ ? "native" : "converted");
    build_keymap();
    build_window();

    XtAppAddInput(xt_, pipe_[0], reinterpret_cast<XtPointer>(XtInputReadMask), on_pipe, this);
    XtAppAddTimeOut(xt_, kTickMs, on_tick, this);
    emu_->set_display_callback([this](uint64_t) { wake(); });
    update_texts();

    while (!XtAppGetExitFlag(xt_) && !should_quit()) XtAppProcessEvent(xt_, XtIMAll);
    return true;
}

} // namespace

std::unique_ptr<Frontend> make_motif_frontend() { return std::make_unique<MotifFrontend>(); }

} // namespace em34xx
