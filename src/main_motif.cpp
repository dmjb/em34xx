// SPDX-License-Identifier: GPL-3.0-or-later
// em34xx-motif: the experimental Motif (X11) executable. Minimal: the
// emulator's command line, no developer tooling. See docs/frontend-motif.md.
#include "app/application.hpp"
#include "frontend/motif/motif_frontend.hpp"

int main(int argc, char** argv) {
    em34xx::Application app(em34xx::make_motif_frontend(), nullptr);
    return app.main(argc, argv);
}
