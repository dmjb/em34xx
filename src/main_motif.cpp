// SPDX-License-Identifier: GPL-3.0-or-later
// em34xx-motif: the Motif (X11) GUI executable (end-user build: no monitor,
// no GDB stub). See docs/frontend-motif.md.
#include "app/application.hpp"
#include "frontend/motif/motif_frontend.hpp"

#include <exception>
#include <string>

int main(int argc, char** argv) {
    // Nothing may throw out of main; menu commands and dialogs catch their
    // own exceptions (motif::guarded).
    try {
        em34xx::MotifLaunch launch;
        if (!em34xx::motif_prepare(argc, argv, launch)) return launch.exit_code;
        em34xx::Application app(em34xx::make_motif_frontend(launch), nullptr);
        return em34xx::motif_run(app, launch);
    } catch (const std::exception& e) {
        em34xx::motif_fatal_box(std::string("em34xx-motif ran into an unexpected error and has to close.\n\n") + e.what());
        return 3;
    } catch (...) {
        em34xx::motif_fatal_box("em34xx-motif ran into an unexpected error and has to close.");
        return 3;
    }
}
