// SPDX-License-Identifier: GPL-3.0-or-later
// em34xx-motif's View > Output Tray: the jobs the printer on the terminal's
// port printed (docs/output-tray.md), a preview, printing (PostScript to a
// print command, or to a file), Save Raw, read/unread, delete and clear. A
// thin window over src/tray, as em34xx-qt's (frontend/qt/qt_output_tray.hpp).
#pragma once

#include <Xm/Xm.h>

#include <functional>
#include <string>

namespace em34xx {

class Application;
struct ProfilePrinter;

namespace motif {

// Show the Output Tray window (one per main window; raised when open). It
// follows Application::output_tray(), so a profile switch shows the new
// profile's tray. `printer_for` gives a printout's printer settings by its
// source session (Profile::printer_for of the current profile).
void show_output_tray(Widget owner, Application& app,
                      std::function<ProfilePrinter(const std::string& source)> printer_for);
// The printer settings changed: an open tray shows its printout again.
void refresh_output_tray();
// The main window goes: close the tray window first.
void close_output_tray();

} // namespace motif
} // namespace em34xx
