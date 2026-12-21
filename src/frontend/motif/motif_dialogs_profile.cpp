// SPDX-License-Identifier: GPL-3.0-or-later
// TEMPORARY STUB: replaced by the real implementation.
#include "models/model.hpp"

#include "frontend/motif/motif_dialogs.hpp"
#include "frontend/motif/motif_util.hpp"

namespace em34xx::motif {

bool profile_editor_dialog(Widget o, Profile&, ProfileEditMode, const AppSettings&, const UserDirs&, const std::string&) {
    info_box(o, "Profile editor (stub)"); return false;
}
bool tls_settings_dialog(Widget, Profile&, const AppSettings&) { return false; }
std::string profile_manager_dialog(Widget o, const UserDirs&, const AppSettings&) { info_box(o, "Connect to Profile (stub)"); return ""; }
bool printer_settings_dialog(Widget, ProfilePrinter&, size_t, bool) { return false; }

} // namespace em34xx::motif
