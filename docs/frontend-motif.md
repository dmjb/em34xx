# em34xx-motif: the Motif front end

`em34xx-motif` is the end-user build for X11 desktops without Qt: Linux
and the BSDs, in particular the classic Motif/CDE ones. It has em34xx-qt's
functions and layout ([frontend-qt.md](frontend-qt.md), which in turn
follows em34xxw, [frontend-win32.md](frontend-win32.md)): the menus,
toolbar and status bar, connection profiles, the ROM manager, Settings,
the TLS prompts, the keymap editor and the output tray. Like the other GUI
builds it links `em34xx_runtime` and its own front end only (no monitor,
no GDB stub). This document lists what differs from em34xx-qt; anything
not named here behaves as em34xx-qt's description says.

Sources: `src/main_motif.cpp`, `src/frontend/motif/`:

| File | What |
| --- | --- |
| `motif_frontend.*` | launch (command line, user folder, settings, start model, first-start ROM check), the main window (menus, toolbar, status bar, placement), profiles and connections, the TLS trust queue, the wake-up pipe, signals and the X I/O error handler |
| `motif_screen.*` | the picture (`CrtRenderer` to `XPutImage`), keyboard, mouse, selection and the clipboard |
| `motif_keys.*` | XKB key name to USB HID usage |
| `motif_dialogs_app.cpp` | ROM images, Settings, About, file association, the name prompt |
| `motif_dialogs_profile.cpp` | Connect to Profile (manager), profile editor, TLS Settings, Printer Settings |
| `motif_dialogs_trust.cpp` | the trust prompt, the invalid-certificate prompt, the keymap editor |
| `motif_dialogs.hpp` | the dialogs' interface (em34xx-qt's, with an owner `Widget`) |
| `motif_output_tray.*` | the Output Tray window, the Print dialog, the PostScript writer |
| `motif_printer_fonts.*` | the printer's host fonts: fontconfig to find them, FreeType to rasterise |
| `motif_util.*` | display, string and callback helpers, widget builders, the modal `Dialog`, message boxes, the file chooser, glyphs, PNG encoding, the fallback resources |
| `notices.txt` | third-party licence notices, embedded at build time (`embed_text.cmake`) and shown in Help > About |
| `embed_glyphs.cmake` | embeds em34xx-qt's toolbar and status glyphs (`src/frontend/qt/res/glyphs/`) |

## Build

`EM34XX_FRONTEND_MOTIF` is `AUTO` (default), `ON` or `OFF`. `AUTO` builds
it on Linux and the BSDs when everything is found and skips it quietly
otherwise (and on macOS); `ON` fails configuration without it. Xlib, Xt,
libpng, fontconfig and FreeType are found with pkg-config (`x11`, `xt`,
`libpng`, `fontconfig`, `freetype2`), Motif's header and library beside
them; all come from the system, not vcpkg: `libmotif-dev libxt-dev
libpng-dev libfontconfig-dev` on Debian and Ubuntu, `motif-devel` on
Fedora, `open-motif` on FreeBSD, `openmotif` in Homebrew. On macOS the
Homebrew libraries must all come from one prefix: Homebrew's Motif links
Homebrew's libX11, not XQuartz's. Motif 2.3 is assumed (Xft fonts,
`XmComboBox`, tooltips).

## What differs from em34xx-qt

- **Log file:** `em34xx-motif.log` in the user folder, which is the folder
  em34xx-qt uses (`~/.local/share/em34xx`, or `$EM34XX_USER_DIR`):
  profiles, settings, ROMs and the tray are shared between the two.
- **Display:** `XtOpenDisplay`, not `XtAppInitialize` (which exits the
  process without a display); with none the error names `DISPLAY`. The
  default visual must be TrueColor, depth 24 or 32, 32 bits per pixel;
  other channel masks than `0xRRGGBB` are converted.
- **Threads:** Xt is not thread-safe. The emulator thread and the trust
  queue wake the UI by writing to a pipe that `XtAppAddInput` watches;
  TLS Fetch, page previews and printing run on worker threads whose state
  an Xt timer polls. The raster is fetched at most every 15 ms.
- **Menus:** no mnemonics, because Motif grabs Alt+letter on the shell
  and the terminal needs Alt. The Ctrl+Shift accelerators are em34xx-qt's
  and are taken by the picture's key handler; every other key goes to the
  terminal. F10 does not open the menu bar (`menuAccelerator` is empty).
- **Keyboard:** keycodes are mapped by XKB key name (`AE01`, `RTRN`,
  `KP7`: positions, whatever keycode set the server uses), with the
  keymap's aliases as a fallback; the Japanese and Korean keys (`JPCM`,
  `KATA`, `HIRA`, `ZEHA`, `HNGL`, `HJCV`) are included.
  `XkbSetDetectableAutoRepeat` makes held keys repeat as presses only, and
  a press of a key already down is dropped: the terminal does its own
  typematic. Key events are taken ahead of the translation manager, so
  Motif's bindings (Tab traversal) never see them. Losing focus releases
  every key held. The keymap editor captures keys the same way, Tab
  included.
- **Clipboard:** the `CLIPBOARD` selection (`UTF8_STRING`,
  `text/plain;charset=utf-8`, `TEXT`, `STRING`; Copy Screen as Image
  offers `image/png`). X keeps no clipboard of its own: closing
  em34xx-motif empties it unless a clipboard manager kept a copy.
  `PRIMARY` (middle-button paste) is not offered.
- **Fonts and colours:** the fallback resources ask Xft for "Sans" 10 and
  "Monospace" 10 and give toggles a check-box indicator; the user's X
  resources (`~/.Xdefaults`, `xrdb`) win, so a CDE or VUE look applies as
  set. There is no dark mode of its own; glyphs switch to their dark
  variants when the widget background is dark.
- **Dialogs:** full-application modal `XmDialogShell`s, as em34xx-qt's
  (`QDialog::exec`), centred on their owner (on the screen before the main
  window exists); one whose content makes it grow keeps its centre. Escape
  is the cancel button and the window manager's close box gives the cancel
  result. Message boxes do not wrap by themselves: text is broken at 72
  columns, a path longer than a line after its slashes. A list outside an
  `XmForm` sits in a fixed-size form of its own, because an `XmRowColumn`
  lays a list out as wide as its widest item. `XmList` has one column, so tables (ROM images, keymap, tray
  jobs) are padded into columns in the monospaced font. The profile
  editor's session tabs are a row of toggle buttons. Motif labels have no
  links: About shows the project page with an Open button.
- **ROM import:** several files at once, from a file selection box with
  extended selection; the filter is `*`.
- **Printer Settings:** the host font families come from fontconfig, less
  the names starting with `.` (private macOS system fonts).
- **Output tray:** a transient window beside the terminal. Unread jobs are
  bold when a monospaced family with a real bold face is installed,
  otherwise marked `* `. There is no system print dialog: Print... sends
  Level 2 PostScript (one image per page, ASCII85 and RunLength) to a
  command (default `lpr`, or `lp` when only that is installed; the
  PostScript on its standard input) or to a file. Paper is Letter, A4 or
  Legal, by default from `$PAPERSIZE` or `/etc/papersize`. Printing runs
  on a worker thread; quitting waits for a print in progress, and stops a
  print command still running after 10 seconds (SIGTERM to its process
  group, SIGKILL 2 seconds later).
- **File association:** `~/.local/share/applications/em34xx-motif.desktop`
  ("em34xx (Motif)", running this executable by its absolute path) and
  the same MIME type as em34xx-qt; then `update-mime-database`,
  `update-desktop-database` and `xdg-mime default`, each skipped when not
  installed.
- **Placement:** position, size and zoom are saved as em34xx-qt's are;
  maximized is not detected.
- **End of the session:** the shell is a `SessionShell`: the session
  manager's save request writes battery-backed RAM, the tube and
  `settings.toml`, and its die request quits. SIGINT and SIGTERM close
  the window as File > Exit does.
- **Losing the X server:** Xlib ends the process from its I/O error
  handler, so the main loop never returns. The front end's handler stops
  the emulator (`Application::finish()`) and writes battery-backed RAM,
  the tube and settings first; the exit status is Xlib's, 1.

## Tested (observed)

On macOS 27 with Homebrew Motif 2.3.8 and XQuartz's Xvfb over TCP, no
window manager, keys and mouse sent with XTest:

- Start: with an empty user folder the ROM dialog opens centred on the
  screen; Close without ROMs ends with the error box. Importing three
  files at once listed them as known good. With one 3477 ROM missing the
  warning named it and the dialog listed the 3477 first.
- A profile given on the command line switched to the 3477 and set the
  title ("local - IBM 3477-FG - em34xx") and the status bar; the session
  retried its connection with backoff; Disconnect turned the menu item
  and toolbar button into Reconnect.
- Ctrl+Shift+A selected the screen and Ctrl+Shift+C copied it: another
  client read `TARGETS` and the 1943-byte `UTF8_STRING`. A mouse drag
  selected one field, highlighted; the right-click menu's Copy put
  exactly that text on the clipboard; Copy Screen as Image gave an
  819x614 PNG of the picture. Paste of the multi-line screen text showed
  the paste rule in the status bar and sent nothing.
- View > Zoom 2x grew the window (fitted to the screen) and greyed Zoom
  In.
- SIGTERM wrote the 3477's NVRAM, `tube.burn` and `settings.toml` (zoom
  2, placement) and exited.
- Connect to Profile: New, the editor (terminal list in em34xx-qt's order,
  models without ROMs greyed; three session tabs on the 3487; Printer
  Settings on the printer session), Save and Connect to a local port: the
  terminal switched to the 3487 and the status bar showed the profile and
  three session orbs. Copy and Delete (asked); Rename through the name
  prompt, which refuses `/`. An invalid port stops a tab switch.
- TLS Settings: Fetch against `openssl s_server` showed the certificate,
  whose SHA-256 matched openssl's; a server that closes without TLS
  showed the error; cancelling during a 4 s fetch did not crash.
- Trust prompt against a self-signed `s_server`: Trust Permanently wrote
  `cert_sha256` and `verify = 'fingerprint'` to the profile. Invalid-
  certificate prompt against an expired certificate: both errors listed,
  Connect Anyway greyed until the box was ticked, then it connected; on
  the reconnect the prompt came back unticked.
- Keymap editor: captures of Shift+Tab, Alt+F5 and Right Ctrl alone; an
  unknown terminal key keeps the entry dialog open with the parser's
  error; Remove, Use tn5250 Layout and Reset to Default asked and worked;
  OK wrote `keymap.toml`.
- Settings: startup profile and burn-in saved and applied at the next
  start. About shows Network.framework as TLS, Motif 2.3.8 and the X
  server. File association (with `HOME` in a scratch folder) wrote both
  files.
- Output tray: the status bar count fell as jobs were shown; preview with
  page navigation, fanfold paper with tractor holes, landscape pages
  upright; several selected; the Delete key and Clear Tray asked; Save
  Raw wrote the exact bytes. Print to a file and to `cat > file`: every
  page image decodes to its full size (checked with a decoder;
  Ghostscript not installed); a missing command reported exit status 127
  and its message.

On FreeBSD 15.2 arm64 with open-motif 2.3.8, Xvfb and xdotool:

- Builds with the base clang, no warnings, Qt's front end beside it.
- The minimal version (before the dialogs): the 3477 and the 3487 reach
  Offline Setup; keys move the cursor; a held key gave 24 presses from
  the server and one make to the terminal; a resized window refits;
  killing the X server writes `--nvram` (exit status 1).
- The full version: the window with menus, toolbar and status bar; the
  Connect to Profile manager at start over the running 3483; SIGTERM
  exits with NVRAM, tube and settings written.
- With the 3483, 3477 and 3487 images (ROM Images shows them present),
  a profile for each boots its model: the 3483 to its TN3270 screen
  ("TN3270 failed", no host listening), the 3477 and the 3487 to Offline
  Setup, the status bar showing one orb per session (three on the 3487);
  SIGTERM wrote each model's NVRAM.
- The user's X resources win over the Xft fallbacks: with a CDE/VUE
  `~/.Xdefaults` naming Bitstream bitmap fonts Xvfb lacks, Motif warns
  ("Cannot convert string ... to type FontStruct") and falls back to the
  server's fonts.
- With that `~/.Xdefaults` the first-start ROM dialog crashed (SIGSEGV in
  `XmStringExtent`): its font resources landed in the Xft renditions the
  code creates for the ROM table and About's heading, and Motif measured
  the bitmap font as an Xft one. Renditions made in code now pass
  `XmNfont` NULL; the ROM dialog, About, Settings, the keymap editor and
  the output tray then open with those resources.

## Not done / untested

- A window manager (focus, the close box, Escape in a dialog not clicked
  first), a real keyboard on Linux or XQuartz, a session manager's save
  and die requests.
- Linux at all; the BSD and Linux branches of the executable path in the
  file association; `xdg-open` (Show Folder, Open User Folder) and the
  desktop database tools.
- A real TN5250 host; printing to a real `lpr`; the tray following a
  profile switch, or printer settings changed while it is open.
- HiDPI (no scaling of fonts or glyphs beyond what the resources give),
  MIT-SHM, keymap changes while running (`MappingNotify`), `PRIMARY`.
