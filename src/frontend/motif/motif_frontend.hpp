// SPDX-License-Identifier: GPL-3.0-or-later
// Motif front end (em34xx-motif, X11): a main window with menus, a toolbar
// and a status bar, connection profiles, the ROM manager, the keymap
// editor, the TLS trust prompts and the output tray, after em34xx-qt
// (docs/frontend-qt.md) and so em34xxw. Must run on the main thread. See
// docs/frontend-motif.md.
//
// main_motif.cpp: motif_prepare() (display, user folder, settings, ROMs,
// command line), then Application(make_motif_frontend(), nullptr) and
// motif_run().
#pragma once

#include "config/settings.hpp"
#include "config/user_dirs.hpp"
#include "frontend/frontend.hpp"

#include <memory>
#include <string>
#include <vector>

namespace em34xx {

class Application;

struct MotifLaunch {
    MotifLaunch();
    ~MotifLaunch();   // closes the display
    std::unique_ptr<UserDirs> dirs;
    AppSettings settings;
    std::string keymap_path;    // the global keymap file, or "" for the built-in PCOMM map
    std::string profile_path;   // a .em34xx file from the command line
    // The profile start-up would open was for a model whose ROM images the
    // user did not provide: open none.
    bool skip_start_profile = false;
    std::vector<std::string> args;   // the Application's command line
    int exit_code = 0;
};

// The command line (`em34xx-motif [PROFILE.em34xx]`, --help, --version), the
// display, the user folder, settings, the ROM manager on first start.
// False: end with launch.exit_code (errors were shown in message boxes, or
// on standard error when there is no display).
bool motif_prepare(int argc, char** argv, MotifLaunch& launch);

std::unique_ptr<Frontend> make_motif_frontend(MotifLaunch& launch);

// Application::start() with launch.args (errors in a message box), then
// Application::run(). Returns the exit code.
int motif_run(Application& app, MotifLaunch& launch);

// An error that ends the program, in a message box when there is a display
// (also written to standard error).
void motif_fatal_box(const std::string& message);

} // namespace em34xx
