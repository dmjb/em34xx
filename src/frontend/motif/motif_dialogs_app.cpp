// SPDX-License-Identifier: GPL-3.0-or-later
// TEMPORARY STUB: replaced by the real implementation.
#include "models/model.hpp"

#include "frontend/motif/motif_dialogs.hpp"
#include "frontend/motif/motif_util.hpp"

namespace em34xx::motif {

bool rom_manager_dialog(Widget, const UserDirs& dirs, const Model* required, bool, const ModelVariant* v) {
    return required ? model_roms_ready(*required, dirs.roms(), v) : !ready_models(dirs.roms()).empty();
}
bool ensure_model_roms(Widget o, const UserDirs& dirs, const Model& m, const std::string& what, const ModelVariant* v) {
    if (model_roms_ready(m, dirs.roms(), v)) return true;
    error_box(o, what + ": ROM images missing (stub).");
    return false;
}
bool settings_dialog(Widget o, const UserDirs&, AppSettings&) { info_box(o, "Settings (stub)"); return false; }
void about_dialog(Widget o, const UserDirs&) { info_box(o, "About (stub)"); }
bool register_file_association(std::string& e) { e = "stub"; return false; }
bool name_dialog(Widget o, const std::string& title, const std::string& prompt, std::string& name) {
    Dialog d(o, title);
    label(d.content(), prompt);
    Widget t = text_field(d.content(), name, 30);
    d.set_cancel_result(0);
    d.add_button("OK", 1, nullptr, true);
    d.add_button("Cancel", 0);
    d.set_initial_focus(t);
    if (d.run() != 1) return false;
    name = field_text(t);
    return !name.empty();
}

} // namespace em34xx::motif
