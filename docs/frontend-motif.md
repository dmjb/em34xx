# em34xx-motif: the Motif front end (experimental)

`em34xx-motif` is a minimal X11 window written with Motif (Xm) on Xt and
Xlib. It exists to find out what a Motif front end costs before deciding
whether to build one with em34xxw's functions ([frontend-win32.md](frontend-win32.md)).
Like the other GUI builds it links `em34xx_runtime` only (no monitor, no
GDB stub).

Sources: `src/main_motif.cpp`, `src/frontend/motif/`:

| File | What |
| --- | --- |
| `motif_frontend.*` | the display, the window (menu bar, picture, status line), the picture, the keyboard, the wake-up pipe |
| `motif_keys.*` | XKB key name to USB HID usage |

## Build

Off by default: `-DEM34XX_FRONTEND_MOTIF=ON`. Xlib and Xt are found with
pkg-config (`x11`, `xt`), Motif's header and library beside them; all come
from the system (`libmotif-dev` on Debian and Ubuntu, `motif-devel` on
Fedora, `openmotif` in Homebrew), not from vcpkg. On macOS the Homebrew
libraries must all come from one prefix: Homebrew's Motif links Homebrew's
libX11, not XQuartz's.

## What it does

- **Command line:** the emulator's (`em34xx --help`, less the developer
  options), since `Application::main` parses it.
- **Display:** `XtOpenDisplay`, not `XtAppInitialize` (which exits the
  process without a display): with none the error names `DISPLAY`. The
  default visual must be TrueColor, depth 24 or 32, 32 bits per pixel;
  other masks than `0xRRGGBB` are converted.
- **Window:** `XmMainWindow` with a menu bar (Terminal: Power On, Power
  Off, Reset, Quit), an `XmDrawingArea` for the picture and an `XmLabel`
  status line (`Frontend::set_status`). The title carries the run state.
  Closing the window (`WM_DELETE_WINDOW`) quits. Fonts are asked of Xft
  (`renderTable` fallback resources); the user's X resources win.
- **Picture:** `CrtRenderer` at the drawing area's size, centred on black,
  sent with `XPutImage`, only the rows that changed. No MIT-SHM.
- **Threads:** Xt is not thread-safe. The emulator's display callback,
  `set_title`, `set_status` and `request_quit` write one byte to a pipe
  that `XtAppAddInput` watches; the raster is fetched at most every 15 ms,
  as in the SDL front end, and a 100 ms timer checks the run state and
  quit.
- **Keyboard:** keycodes are mapped by XKB key name (`AE01`, `RTRN`, `KP7`:
  positions, whatever keycode set the server uses), with the keymap's
  aliases as a fallback. `XkbSetDetectableAutoRepeat` makes held keys
  repeat as presses only, and a press of a key already down is dropped:
  the terminal does its own typematic. Key events are taken ahead of the
  translation manager, so Motif's bindings (Tab traversal, F10 to the menu
  bar) never see them. Losing focus releases every key held.
- **Losing the X server:** Xlib ends the process from its I/O error
  handler, so `run()` never returns. The front end's handler stops the
  emulator (`Application::finish()`) and writes battery-backed RAM
  (`flush_persistent_state`) first; the exit status is Xlib's, 1.

## Tested (observed, macOS 27, Homebrew Motif 2.3.8, XQuartz's Xvfb over TCP)

- The 3477 and the 3487 reach Offline Setup and show it.
- Keys sent with XTest by XKB name move the Setup cursor; with a key held
  1.5 s the server sent 24 repeat presses and no releases, the terminal got
  one make and repeated on its own.
- The menu: Power Off and Power On change the title's run state; Quit ends
  the process with exit code 0.
- A resized window refits and recentres the picture.
- Without a display the program ends with the error above.

## Tested (observed, FreeBSD 15.2 arm64, open-motif 2.3.8, Xvfb, xdotool)

- Builds with the base clang, no warnings; Qt's front end configures
  beside it.
- As on macOS: the 3477 and the 3487 reach Offline Setup; xdotool keys
  move the cursor; a held key gave 24 presses from the server and one
  make to the terminal; Power Off / Power On change the title; Quit exits
  with 0; a resized window refits.
- The user's X resources win over the Xft fallbacks: with a CDE/VUE
  `~/.Xdefaults` naming Bitstream bitmap fonts Xvfb lacks, Motif warns
  ("Cannot convert string ... to type FontStruct") and the menu falls back
  to the server's default font.
- Before the I/O error handler, killing the X server ended the process
  and `--nvram` was not written; quitting from the menu wrote it.

## Not done / untested

- A real keyboard on XQuartz or on Linux (only XTest under Xvfb, whose
  keymap is the evdev one); a window manager (title bar, close box).
- Connections, profiles, settings, ROM manager, keymap editor, output
  tray, printing, clipboard, sound settings: none.
- HiDPI, MIT-SHM, keymap changes while running (`MappingNotify`).
