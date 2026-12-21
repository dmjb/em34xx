// SPDX-License-Identifier: GPL-3.0-or-later
// The terminal's screen in the Motif front end: an XmDrawingArea showing
// the tube image at its real pixel size, centred on black; the host
// keyboard (by XKB key name, motif_keys.hpp) while it has the focus; the
// mouse (text selection, or the terminal's own mouse); the clipboard (X
// selections) and paste. UI thread only. See docs/frontend-motif.md.
#pragma once

#include "frontend/screen_copy.hpp"
#include "present/burn_in.hpp"
#include "present/crt_render.hpp"
#include "present/display_profile.hpp"

#include <Xm/Xm.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace em34xx {

class Emulator;

namespace motif {

// Whether the display's default visual can show the picture (TrueColor,
// 24 or 32 bits deep, 32 bits per pixel). False with the reason.
bool screen_visual_ok(Display* dpy, std::string& error);

class Screen {
public:
    Screen(Widget parent, Emulator& emu, const CrtParams& crt);
    ~Screen();
    Screen(const Screen&) = delete;
    Screen& operator=(const Screen&) = delete;

    Widget widget() const { return area_; }

    // A Ctrl+Shift chord that belongs to the window's menus (the keysym,
    // lower case): true when it ran a command, and the key does not reach
    // the terminal.
    std::function<bool(KeySym)> accelerator;
    // The right button (Shift+right with a terminal mouse): the screen's
    // Copy and Paste menu at this root position.
    std::function<void(XButtonEvent*)> context_menu;
    // A note for the status bar (paste stopped, nothing to copy).
    std::function<void(const std::string&)> message;

    // The presented frame (aspect-corrected) in pixels.
    int presented_width() const;
    int presented_height() const;
    const Framebuffer& framebuffer() const { return fb_; }
    // The drawing area's size: the window grows or shrinks around it.
    void set_size(int width, int height);

    const CrtParams& crt() const { return crt_params_; }
    void set_crt(const CrtParams& p);
    // The tube's wear to draw (null: burn-in off).
    void set_tube(const TubeWear* tube);
    // Everything again: a rebuilt machine, other CRT settings, new wear.
    void redraw();

    // The emulator reported a new picture: one fetch per refresh interval.
    void picture_changed();
    // Fallback for a missed wake-up.
    void poll_generation();

    // Take the keyboard (after a dialog or menu).
    void focus();
    // Release every host key that is down (focus lost, a menu command).
    void release_keys();

    bool copy_text(bool entire = false);
    // The picture as drawn (status row and cursor included, no selection).
    bool copy_image();
    bool select_all_text();
    // The CLIPBOARD's text, typed into the terminal (asynchronous).
    void paste();

private:
    static void on_expose(Widget, XtPointer, XtPointer);
    static void on_resize(Widget, XtPointer, XtPointer);
    static void on_event(Widget, XtPointer, XEvent*, Boolean*);
    static void on_raster_timer(XtPointer, XtIntervalId*);
    static void on_paste_timer(XtPointer, XtIntervalId*);
    static Boolean convert_selection(Widget, Atom*, Atom*, Atom*, XtPointer*, unsigned long*, int*);
    static void lose_selection(Widget, Atom*);
    static void got_selection(Widget, XtPointer, Atom*, Atom*, XtPointer, unsigned long*, int*);

    void build_keymap();
    void key(XKeyEvent& e);
    void button(XButtonEvent& e, bool down);
    void motion(XMotionEvent& e);
    void focus_lost();
    void pointer_left();
    bool raster_point(int x, int y, double& fx, double& fy) const;
    bool terminal_mouse();
    ScreenArea selection_area() const;
    void fetch();
    void render_tube(bool force_put);
    void put_rows(int row0, int row1);
    void cancel_paste();
    void paste_text(const std::string& utf8);
    bool own_clipboard();

    Emulator& emu_;
    Widget area_ = nullptr;
    GC gc_ = nullptr;
    Visual* visual_ = nullptr;
    int depth_ = 0;
    bool native_rgb_ = false;
    int shift_r_ = 0, shift_g_ = 0, shift_b_ = 0;
    unsigned long mask_r_ = 0, mask_g_ = 0, mask_b_ = 0;

    CrtParams crt_params_;
    const TubeWear* tube_ = nullptr;
    Framebuffer fb_;
    CrtRenderer crt_;
    std::vector<uint32_t> image_;   // 0xAARRGGBB, out_w_ x out_h_
    std::vector<uint32_t> conv_;    // what goes to the server (format, selection)
    XImage* ximage_ = nullptr;
    int px_w_ = -1, px_h_ = -1;     // area size the image was made for
    int out_w_ = 0, out_h_ = 0;
    bool raster_timer_ = false;
    std::chrono::steady_clock::time_point last_raster_{};
    uint64_t seen_generation_ = 0;

    std::array<uint16_t, 256> hid_of_keycode_{};
    std::array<bool, 256> key_down_{};
    bool has_focus_ = false;
    unsigned mouse_buttons_ = 0;    // 1 left, 2 right, 4 middle, as sent
    bool over_picture_ = false;
    ScreenSelection selection_;

    XtIntervalId paste_timer_ = 0;

    // What the CLIPBOARD selection holds while this widget owns it.
    std::string clip_text_;
    std::vector<unsigned char> clip_png_;
};

} // namespace motif
} // namespace em34xx
