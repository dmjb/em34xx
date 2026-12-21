// SPDX-License-Identifier: GPL-3.0-or-later
// The emulator's headers before any X header: X's macros (None, Status,
// Bool) would break them.
#include "input/host_keymap.hpp"
#include "machine/clipboard_paste.hpp"
#include "machine/emulator.hpp"
#include "util/log.hpp"

#include "frontend/motif/motif_screen.hpp"
#include "frontend/motif/motif_keys.hpp"
#include "frontend/motif/motif_util.hpp"

#include <Xm/DrawingA.h>
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace em34xx::motif {

namespace {

using steady = std::chrono::steady_clock;

// The machine may report a change after every execution slice; fetch the
// raster (which holds the machine lock) at most once per refresh interval.
constexpr int kMinRasterIntervalMs = 15;

// The one screen: Xt's selection procedures carry no closure.
Screen* g_screen = nullptr;

Atom atom(Display* dpy, const char* name) { return XInternAtom(dpy, name, False); }

// UTF-8 to UTF-16, for the paste queue; invalid bytes become U+FFFD.
std::u16string utf16_from_utf8(const std::string& s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        uint32_t cp = 0xFFFD;
        size_t len = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c >> 5) == 6 && i + 1 < s.size()) {
            cp = ((c & 0x1Fu) << 6) | ((unsigned char)s[i + 1] & 0x3Fu);
            len = 2;
        } else if ((c >> 4) == 14 && i + 2 < s.size()) {
            cp = ((c & 0x0Fu) << 12) | (((unsigned char)s[i + 1] & 0x3Fu) << 6) | ((unsigned char)s[i + 2] & 0x3Fu);
            len = 3;
        } else if ((c >> 3) == 30 && i + 3 < s.size()) {
            cp = ((c & 0x07u) << 18) | (((unsigned char)s[i + 1] & 0x3Fu) << 12) |
                 (((unsigned char)s[i + 2] & 0x3Fu) << 6) | ((unsigned char)s[i + 3] & 0x3Fu);
            len = 4;
        }
        i += len;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out += char16_t(0xD800 + (cp >> 10));
            out += char16_t(0xDC00 + (cp & 0x3FF));
        } else {
            out += char16_t(cp);
        }
    }
    return out;
}

std::string utf8_from_latin1(const char* s, size_t n) {
    std::string out;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            out += char(c);
        } else {
            out += char(0xC0 | (c >> 6));
            out += char(0x80 | (c & 0x3F));
        }
    }
    return out;
}

} // namespace

bool screen_visual_ok(Display* dpy, std::string& error) {
    const int screen = DefaultScreen(dpy);
    Visual* visual = DefaultVisual(dpy, screen);
    const int depth = DefaultDepth(dpy, screen);
    if (visual->c_class != TrueColor || (depth != 24 && depth != 32)) {
        error = "the X display's default visual is not 24-bit TrueColor (class " + std::to_string(visual->c_class) +
                ", depth " + std::to_string(depth) + ")";
        return false;
    }
    int count = 0;
    XPixmapFormatValues* formats = XListPixmapFormats(dpy, &count);
    int bpp = 0;
    for (int i = 0; i < count; ++i)
        if (formats[i].depth == depth) bpp = formats[i].bits_per_pixel;
    if (formats) XFree(formats);
    if (bpp != 32) {
        error = "the X display stores depth-" + std::to_string(depth) + " pixels in " + std::to_string(bpp) +
                " bits, not 32";
        return false;
    }
    return true;
}

Screen::Screen(Widget parent, Emulator& emu, const CrtParams& crt) : emu_(emu), crt_params_(crt) {
    g_screen = this;
    Display* dpy = XtDisplay(parent);
    const int screen = DefaultScreen(dpy);
    visual_ = DefaultVisual(dpy, screen);
    depth_ = DefaultDepth(dpy, screen);
    mask_r_ = visual_->red_mask;
    mask_g_ = visual_->green_mask;
    mask_b_ = visual_->blue_mask;
    native_rgb_ = mask_r_ == 0xFF0000 && mask_g_ == 0xFF00 && mask_b_ == 0xFF;
    auto shift_for = [](unsigned long mask) {
        int top = 0;
        while (top < 32 && (mask >> top) > 1) ++top;
        return top - 7;   // negative for a channel narrower than 8 bits
    };
    shift_r_ = shift_for(mask_r_);
    shift_g_ = shift_for(mask_g_);
    shift_b_ = shift_for(mask_b_);

    emu_.with_machine([&](Machine& m) { render_presented(m, fb_); });
    seen_generation_ = emu_.display_generation();
    area_ = XtVaCreateManagedWidget("drawing", xmDrawingAreaWidgetClass, parent, XmNwidth,
                                    Dimension(std::max(320, presented_width())), XmNheight,
                                    Dimension(std::max(240, presented_height())), XmNresizePolicy, XmRESIZE_NONE,
                                    XmNtraversalOn, True, XmNbackground, BlackPixel(dpy, screen), XmNmarginWidth, 0,
                                    XmNmarginHeight, 0, NULL);
    XtAddCallback(area_, XmNexposeCallback, on_expose, this);
    XtAddCallback(area_, XmNresizeCallback, on_resize, this);
    // Ahead of the translation manager, so Motif's own key bindings (Tab
    // traversal, osfHelp, F10...) never see the keys.
    XtInsertEventHandler(area_,
                         KeyPressMask | KeyReleaseMask | FocusChangeMask | ButtonPressMask | ButtonReleaseMask |
                             PointerMotionMask | LeaveWindowMask,
                         False, on_event, this, XtListHead);
    build_keymap();
}

Screen::~Screen() {
    cancel_paste();
    if (raster_timer_) raster_timer_ = false;   // the timer's callback checks g_screen
    if (ximage_) {
        ximage_->data = nullptr;
        XDestroyImage(ximage_);
    }
    if (gc_) XFreeGC(XtDisplay(area_), gc_);
    g_screen = nullptr;
}

int Screen::presented_width() const { return std::max(1, fb_.presented_width()); }
int Screen::presented_height() const { return std::max(1, fb_.presented_height()); }

void Screen::set_size(int width, int height) {
    XtVaSetValues(area_, XmNwidth, Dimension(std::max(1, width)), XmNheight, Dimension(std::max(1, height)), NULL);
}

void Screen::set_crt(const CrtParams& p) {
    crt_params_ = p;
    redraw();
}

void Screen::set_tube(const TubeWear* tube) {
    if (tube_ == tube) return;
    tube_ = tube;
    redraw();
}

void Screen::redraw() {
    crt_.invalidate();
    px_w_ = -1;
    picture_changed();
}

void Screen::picture_changed() {
    if (raster_timer_) return;
    const auto since =
        std::chrono::duration_cast<std::chrono::milliseconds>(steady::now() - last_raster_).count();
    raster_timer_ = true;
    XtAppAddTimeOut(ui().app, since >= kMinRasterIntervalMs ? 0 : (unsigned long)(kMinRasterIntervalMs - since),
                    on_raster_timer, nullptr);
}

void Screen::poll_generation() {
    if (emu_.display_generation() != seen_generation_) picture_changed();
}

void Screen::focus() {
    if (XtIsRealized(area_)) XmProcessTraversal(area_, XmTRAVERSE_CURRENT);
}

// --- keyboard -----------------------------------------------------------------

// Keycode -> HID usage, by XKB key name (motif_keys.cpp).
void Screen::build_keymap() {
    Display* dpy = XtDisplay(area_);
    hid_of_keycode_.fill(0);
    int opcode = 0, event = 0, err = 0, major = XkbMajorVersion, minor = XkbMinorVersion;
    if (!XkbQueryExtension(dpy, &opcode, &event, &err, &major, &minor)) {
        LOG_WARN("input", "the X server has no XKB extension: the keyboard will not work");
        return;
    }
    XkbDescPtr xkb = XkbGetMap(dpy, 0, XkbUseCoreKbd);
    if (!xkb) return;
    int mapped = 0, named = 0;
    if (XkbGetNames(dpy, XkbKeyNamesMask | XkbKeyAliasesMask, xkb) == Success && xkb->names && xkb->names->keys) {
        for (int kc = xkb->min_key_code; kc <= xkb->max_key_code && kc < 256; ++kc) {
            const char* name = xkb->names->keys[kc].name;
            if (!name[0]) continue;
            ++named;
            uint32_t hid = hid_from_xkb_name(name);
            // A real name the table does not know may have an alias it does.
            for (int a = 0; !hid && a < xkb->names->num_key_aliases; ++a) {
                const XkbKeyAliasRec& al = xkb->names->key_aliases[a];
                if (std::strncmp(al.real, name, XkbKeyNameLength) == 0) hid = hid_from_xkb_name(al.alias);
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
    XkbSetDetectableAutoRepeat(dpy, True, &supported);
    if (!supported) LOG_WARN("input", "the X server cannot report key repeat as such: held keys may chatter");
}

void Screen::key(XKeyEvent& e) {
    const bool pressed = e.type == KeyPress;
    const unsigned kc = e.keycode & 0xFF;
    const uint32_t hid = hid_of_keycode_[kc];
    TN_LOG("input", Trace, "motif %s keycode %u -> HID %02X state %04X t=%lu ms", pressed ? "down" : "up  ", kc,
           unsigned(hid), e.state, (unsigned long)e.time);
    // The window's Ctrl+Shift chords run their commands instead.
    if (pressed && (e.state & ControlMask) && (e.state & ShiftMask) && accelerator && !key_down_[kc]) {
        const KeySym ks = XLookupKeysym(&e, 0);
        if (ks != NoSymbol && accelerator(ks)) return;
    }
    if (pressed == key_down_[kc]) return;   // a repeat, or a release we never saw pressed
    key_down_[kc] = pressed;
    if (!hid) return;
    if (pressed) {
        cancel_paste();
        if (!host_modifier_bit(hid) && selection_.active()) {
            selection_.clear();
            render_tube(true);
        }
    }
    HostKeyEvent ev;
    ev.hid_usage = hid;
    ev.pressed = pressed;
    ev.name = host_key_name(hid);
    emu_.with_machine([&](Machine& m) { m.key_event(ev); });
}

void Screen::release_keys() {
    cancel_paste();
    std::vector<uint32_t> held;
    for (unsigned kc = 0; kc < 256; ++kc) {
        if (!key_down_[kc]) continue;
        key_down_[kc] = false;
        if (const uint32_t hid = hid_of_keycode_[kc]) held.push_back(hid);
    }
    if (held.empty()) return;
    emu_.with_machine([&](Machine& m) {
        for (uint32_t hid : held) {
            HostKeyEvent ev;
            ev.hid_usage = hid;
            ev.pressed = false;
            ev.cancel_tap = true;   // a forced release is not a tap (Enter, Reset)
            ev.name = host_key_name(hid);
            m.key_event(ev);
        }
    });
}

// --- mouse --------------------------------------------------------------------

bool Screen::terminal_mouse() {
    return emu_.with_machine([](Machine& m) { return m.pointer() != nullptr; });
}

// A point of the area as fractions of the display raster: the picture is
// drawn letterboxed at out_w_ x out_h_, the raster inside the tube's border
// (Framebuffer::border_x/y). False outside the raster.
bool Screen::raster_point(int x, int y, double& fx, double& fy) const {
    if (out_w_ <= 0 || out_h_ <= 0 || fb_.width <= 0 || fb_.height <= 0) return false;
    const double ox = (double(x) - double((px_w_ - out_w_) / 2)) / out_w_;
    const double oy = (double(y) - double((px_h_ - out_h_) / 2)) / out_h_;
    const double bx = fb_.border_x, by = fb_.border_y;
    fx = (ox - bx) / (1.0 - 2.0 * bx);
    fy = (oy - by) / (1.0 - 2.0 * by);
    return fx >= 0.0 && fx < 1.0 && fy >= 0.0 && fy < 1.0;
}

ScreenArea Screen::selection_area() const {
    return text_area(fb_, {double((px_w_ - out_w_) / 2), double((px_h_ - out_h_) / 2), double(out_w_),
                           double(out_h_)});
}

void Screen::pointer_left() {
    over_picture_ = false;
    emu_.with_machine([&](Machine& m) {
        if (PointerSink* p = m.pointer()) p->pointer_left();
    });
}

// The mouse selects text, unless the profile plugs a mouse into the
// terminal: then the host's mouse is that mouse and Shift+drag selects text
// (docs/frontend-qt.md, "Mouse").
void Screen::button(XButtonEvent& e, bool down) {
    const bool shift = e.state & ShiftMask;
    const bool tmouse = terminal_mouse();
    if (e.button == Button4 || e.button == Button5) return;   // the wheel
    if (down && e.button == Button3 && (!tmouse || shift)) {
        release_keys();
        if (context_menu) context_menu(&e);
        return;
    }
    if (!tmouse || shift || (!down && selection_.dragging())) {
        if (e.button != Button1) return;
        if (down) {
            focus();
            release_keys();
            const auto snapshot = emu_.with_machine([](Machine& m) { return m.screen_text(); });
            selection_.begin(snapshot, selection_area(), e.x, e.y);
        } else if (selection_.dragging()) {
            selection_.drag(selection_area(), e.x, e.y);
            selection_.finish();
        }
        render_tube(true);
        return;
    }
    const unsigned bit = e.button == Button1 ? 1u : e.button == Button3 ? 2u : e.button == Button2 ? 4u : 0u;
    if (!bit) return;
    if (down) focus();
    double fx = 0.0, fy = 0.0;
    const bool inside = raster_point(e.x, e.y, fx, fy);
    if (down && !inside) return;
    if (!down && !(mouse_buttons_ & bit)) return;
    if (down) mouse_buttons_ |= bit;
    else mouse_buttons_ &= ~bit;
    const unsigned buttons = mouse_buttons_;
    emu_.with_machine([&](Machine& m) {
        PointerSink* p = m.pointer();
        if (!p) return;
        if (inside) p->pointer_at(fx, fy, buttons);
        else p->pointer_event(0, 0, buttons);
    });
}

void Screen::motion(XMotionEvent& e) {
    if (selection_.dragging()) {
        selection_.drag(selection_area(), e.x, e.y);
        render_tube(true);
        return;
    }
    double fx = 0.0, fy = 0.0;
    if (!raster_point(e.x, e.y, fx, fy)) {
        if (over_picture_) pointer_left();   // onto the border: as leaving
        return;
    }
    over_picture_ = true;
    const unsigned buttons = mouse_buttons_;
    emu_.with_machine([&](Machine& m) {
        if (PointerSink* p = m.pointer()) p->pointer_at(fx, fy, buttons);
    });
}

void Screen::focus_lost() {
    release_keys();
    // A press whose release goes elsewhere must not leave the terminal's
    // buttons down or a drag following the pointer.
    selection_.finish();
    if (mouse_buttons_) {
        mouse_buttons_ = 0;
        emu_.with_machine([](Machine& m) {
            if (PointerSink* ps = m.pointer()) ps->pointer_event(0, 0, 0);
        });
    }
}

void Screen::on_event(Widget, XtPointer self, XEvent* e, Boolean* go_on) {
    auto* s = static_cast<Screen*>(self);
    switch (e->type) {
    case KeyPress:
    case KeyRelease:
        guarded(s->area_, [&] { s->key(e->xkey); });
        *go_on = False;
        break;
    case FocusIn:
        TN_LOG("input", Debug, "motif focus in");
        s->has_focus_ = true;
        break;
    case FocusOut:
        TN_LOG("input", Debug, "motif focus out");
        s->has_focus_ = false;
        s->focus_lost();
        break;
    case ButtonPress:
    case ButtonRelease:
        guarded(s->area_, [&] { s->button(e->xbutton, e->type == ButtonPress); });
        break;
    case MotionNotify:
        s->motion(e->xmotion);
        break;
    case LeaveNotify:
        if (!s->selection_.dragging()) s->pointer_left();
        break;
    default:
        break;
    }
}

// --- picture ------------------------------------------------------------------

void Screen::fetch() {
    last_raster_ = steady::now();
    seen_generation_ = emu_.display_generation();
    emu_.with_machine([&](Machine& m) {
        render_presented(m, fb_);
        if (selection_.active() && !selection_.matches(m.screen_text())) selection_.clear();
    });
}

// The tube image at the area's size; puts the rows that changed (all of
// them with force_put: the selection moved).
void Screen::render_tube(bool force_put) {
    if (!XtIsRealized(area_)) return;
    Display* dpy = XtDisplay(area_);
    if (!gc_) gc_ = XCreateGC(dpy, XtWindow(area_), 0, nullptr);
    Dimension ww = 0, wh = 0;
    XtVaGetValues(area_, XmNwidth, &ww, XmNheight, &wh, NULL);
    const int px_w = std::max(1, int(ww)), px_h = std::max(1, int(wh));
    int out_w = 1, out_h = 1;
    crt_fit(fb_, px_w, px_h, out_w, out_h);
    const bool resized = !ximage_ || px_w != px_w_ || px_h != px_h_ || out_w != out_w_ || out_h != out_h_;
    if (resized) {
        if (ximage_) {
            ximage_->data = nullptr;   // ours, not Xlib's to free
            XDestroyImage(ximage_);
        }
        px_w_ = px_w;
        px_h_ = px_h;
        out_w_ = out_w;
        out_h_ = out_h;
        image_.assign(size_t(out_w) * size_t(out_h), 0);
        conv_.assign(image_.size(), 0);
        ximage_ = XCreateImage(dpy, visual_, unsigned(depth_), ZPixmap, 0, nullptr, unsigned(out_w), unsigned(out_h),
                               32, out_w * 4);
        // The rows are in this machine's byte order; Xlib swaps if the
        // server's differs.
        const uint32_t one = 1;
        unsigned char first = 0;
        std::memcpy(&first, &one, 1);
        ximage_->byte_order = first ? LSBFirst : MSBFirst;
        crt_.invalidate();
        XClearWindow(dpy, XtWindow(area_));
    }
    const CrtRenderer::Rows rows = crt_.render(fb_, out_w_, out_h_, crt_params_, image_, tube_);
    if (resized || force_put) put_rows(0, out_h_);
    else if (!rows.empty()) put_rows(rows.row0, rows.row1);
}

// The rows [row0, row1) of the image to the window, in the server's pixel
// format, with the selection's highlight blended in.
void Screen::put_rows(int row0, int row1) {
    if (!ximage_ || row0 >= row1 || !XtIsRealized(area_)) return;
    const int x0 = (px_w_ - out_w_) / 2, y0 = (px_h_ - out_h_) / 2;
    int hx0 = 0, hy0 = 0, hx1 = 0, hy1 = 0;
    if (selection_.active()) {
        const ScreenArea h = selection_.highlight(selection_area());
        hx0 = int(std::floor(h.x)) - x0;
        hy0 = int(std::floor(h.y)) - y0;
        hx1 = int(std::ceil(h.x + h.w)) - x0;
        hy1 = int(std::ceil(h.y + h.h)) - y0;
    }
    auto place = [](uint32_t c, int shift, unsigned long mask) -> uint32_t {
        return uint32_t((shift >= 0 ? (unsigned long)c << shift : (unsigned long)c >> -shift) & mask);
    };
    for (int y = row0; y < row1; ++y) {
        const bool hl_row = y >= hy0 && y < hy1;
        for (int x = 0; x < out_w_; ++x) {
            const size_t i = size_t(y) * size_t(out_w_) + size_t(x);
            uint32_t p = image_[i];
            if (hl_row && x >= hx0 && x < hx1) {
                // Light blue over the text, as em34xx-qt's (100,170,255) at 37%.
                const uint32_t r = (((p >> 16) & 0xFF) * 160 + 100 * 95) / 255;
                const uint32_t g = (((p >> 8) & 0xFF) * 160 + 170 * 95) / 255;
                const uint32_t b = ((p & 0xFF) * 160 + 255 * 95) / 255;
                p = (r << 16) | (g << 8) | b;
            }
            conv_[i] = native_rgb_ ? (p & 0xFFFFFF)
                                   : place((p >> 16) & 0xFF, shift_r_, mask_r_) | place((p >> 8) & 0xFF, shift_g_, mask_g_) |
                                         place(p & 0xFF, shift_b_, mask_b_);
        }
    }
    ximage_->data = reinterpret_cast<char*>(conv_.data());
    XPutImage(XtDisplay(area_), XtWindow(area_), gc_, ximage_, 0, row0, x0, y0 + row0, unsigned(out_w_),
              unsigned(row1 - row0));
}

void Screen::on_raster_timer(XtPointer, XtIntervalId*) {
    Screen* s = g_screen;
    if (!s || !s->raster_timer_) return;
    s->raster_timer_ = false;
    s->fetch();
    s->render_tube(false);
}

void Screen::on_expose(Widget, XtPointer self, XtPointer call) {
    auto* s = static_cast<Screen*>(self);
    auto* cbs = static_cast<XmDrawingAreaCallbackStruct*>(call);
    // The last of a series of exposures repaints the whole picture.
    if (cbs && cbs->event && cbs->event->xexpose.count != 0) return;
    if (s->ximage_) s->put_rows(0, s->out_h_);
    else s->picture_changed();
}

void Screen::on_resize(Widget, XtPointer self, XtPointer) {
    auto* s = static_cast<Screen*>(self);
    if (XtIsRealized(s->area_)) s->picture_changed();
}

// --- clipboard ----------------------------------------------------------------

bool Screen::own_clipboard() {
    Display* dpy = XtDisplay(area_);
    return XtOwnSelection(area_, atom(dpy, "CLIPBOARD"), XtLastTimestampProcessed(dpy), convert_selection,
                          lose_selection, nullptr);
}

bool Screen::copy_text(bool entire) {
    const auto snapshot = emu_.with_machine([](Machine& m) { return m.screen_text(); });
    const auto text = screen_copy_text(snapshot, entire ? nullptr : &selection_);
    if (!text) return false;
    clip_text_ = *text;
    clip_png_.clear();
    if (!own_clipboard()) {
        LOG_WARN("ui", "could not take the X clipboard");
        return false;
    }
    return true;
}

bool Screen::copy_image() {
    if (image_.empty() || out_w_ <= 0 || out_h_ <= 0) return false;
    std::vector<unsigned char> png;
    if (!encode_png(image_.data(), out_w_, out_h_, png)) return false;
    clip_png_ = std::move(png);
    clip_text_.clear();
    return own_clipboard();
}

bool Screen::select_all_text() {
    const auto snapshot = emu_.with_machine([](Machine& m) { return m.screen_text(); });
    const bool ok = selection_.select_all(snapshot);
    render_tube(true);
    return ok;
}

Boolean Screen::convert_selection(Widget w, Atom*, Atom* target, Atom* type_return, XtPointer* value_return,
                                  unsigned long* length_return, int* format_return) {
    Screen* s = g_screen;
    if (!s) return Boolean(False);
    Display* dpy = XtDisplay(w);
    const Atom targets = atom(dpy, "TARGETS"), utf8 = atom(dpy, "UTF8_STRING"), text = atom(dpy, "TEXT"),
               plain = atom(dpy, "text/plain;charset=utf-8"), png = atom(dpy, "image/png");
    const bool has_text = !s->clip_png_.size();
    if (*target == targets) {
        std::vector<Atom> list = {targets};
        if (has_text) list.insert(list.end(), {utf8, plain, text, XA_STRING});
        else list.push_back(png);
        auto* out = reinterpret_cast<Atom*>(XtMalloc(Cardinal(sizeof(Atom) * list.size())));
        std::copy(list.begin(), list.end(), out);
        *value_return = out;
        *length_return = list.size();
        *type_return = XA_ATOM;
        *format_return = 32;
        return Boolean(True);
    }
    auto give = [&](const void* data, size_t n, Atom type) {
        char* out = XtMalloc(Cardinal(n ? n : 1));
        if (n) std::memcpy(out, data, n);
        *value_return = out;
        *length_return = n;
        *type_return = type;
        *format_return = 8;
        return Boolean(True);
    };
    if (has_text && (*target == utf8 || *target == plain || *target == text))
        return give(s->clip_text_.data(), s->clip_text_.size(), *target == text ? utf8 : *target);
    if (has_text && *target == XA_STRING) {
        // Latin-1: anything beyond it becomes '?'.
        std::string latin;
        const std::u16string u = utf16_from_utf8(s->clip_text_);
        for (char16_t c : u) latin += c < 0x100 ? char(c) : '?';
        return give(latin.data(), latin.size(), XA_STRING);
    }
    if (!has_text && *target == png) return give(s->clip_png_.data(), s->clip_png_.size(), png);
    return Boolean(False);
}

void Screen::lose_selection(Widget, Atom*) {
    if (Screen* s = g_screen) {
        s->clip_text_.clear();
        s->clip_png_.clear();
    }
}

void Screen::paste() {
    Display* dpy = XtDisplay(area_);
    // UTF-8 first; got_selection falls back to STRING.
    XtGetSelectionValue(area_, atom(dpy, "CLIPBOARD"), atom(dpy, "UTF8_STRING"), got_selection, (XtPointer)1,
                        XtLastTimestampProcessed(dpy));
}

void Screen::got_selection(Widget w, XtPointer attempt, Atom*, Atom* type, XtPointer value, unsigned long* length,
                           int* format) {
    Screen* s = g_screen;
    Display* dpy = XtDisplay(w);
    const bool failed = !value || *type == None || *type == XT_CONVERT_FAIL || (*format != 8);
    if (failed) {
        if (value) XtFree(static_cast<char*>(value));
        if (s && intptr_t(attempt) == 1) {
            XtGetSelectionValue(w, atom(dpy, "CLIPBOARD"), XA_STRING, got_selection, (XtPointer)2,
                                XtLastTimestampProcessed(dpy));
            return;
        }
        if (s && s->message) s->message(kClipboardPasteError);
        return;
    }
    const char* data = static_cast<const char*>(value);
    const std::string text =
        *type == XA_STRING ? utf8_from_latin1(data, *length) : std::string(data, size_t(*length));
    XtFree(static_cast<char*>(value));
    if (s) guarded(s->area_, [&] { s->paste_text(text); });
}

void Screen::paste_text(const std::string& utf8) {
    selection_.clear();
    render_tube(true);
    cancel_paste();
    ClipboardPaste queue;
    const std::u16string u = utf16_from_utf8(utf8);
    if (!queue.start(std::u16string_view(u))) {
        if (message) message(kClipboardPasteError);
        return;
    }
    if (queue.empty()) return;
    if (!emu_.with_machine([&](Machine& m) { return m.start_paste(std::move(queue)); })) {
        if (message) message(kClipboardPasteStopped);
        return;
    }
    paste_timer_ = XtAppAddTimeOut(ui().app, kClipboardPasteIntervalMs, on_paste_timer, nullptr);
}

void Screen::cancel_paste() {
    if (!paste_timer_) return;
    XtRemoveTimeOut(paste_timer_);
    paste_timer_ = 0;
    emu_.with_machine([](Machine& m) { m.cancel_paste(); });
}

void Screen::on_paste_timer(XtPointer, XtIntervalId*) {
    Screen* s = g_screen;
    if (!s) return;
    s->paste_timer_ = 0;
    if (!s->has_focus_) {
        s->emu_.with_machine([](Machine& m) { m.cancel_paste(); });
        return;
    }
    const auto status = s->emu_.with_machine([](Machine& m) { return m.paste_status(); });
    if (status == PasteStatus::Running) {
        s->paste_timer_ = XtAppAddTimeOut(ui().app, kClipboardPasteIntervalMs, on_paste_timer, nullptr);
        return;
    }
    if (status == PasteStatus::Failed && s->message) s->message(kClipboardPasteStopped);
}

} // namespace em34xx::motif
