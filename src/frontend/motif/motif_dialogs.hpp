// SPDX-License-Identifier: GPL-3.0-or-later
// em34xx-motif dialogs: ROM images, settings, profile manager and editor,
// TLS settings, printer settings, the name prompt, the TLS trust prompt,
// the invalid-certificate prompt, the keymap editor and About. All modal
// (motif::Dialog); each returns once the user closes it. They follow
// em34xx-qt's (frontend/qt/qt_dialogs.hpp, docs/frontend-qt.md) and so
// em34xxw's one for one. `owner` may be null before the main window exists.
#pragma once

#include "config/profile.hpp"
#include "config/settings.hpp"
#include "config/user_dirs.hpp"
#include "input/host_keymap.hpp"
#include "telnet/tls_trust.hpp"

#include <Xm/Xm.h>

#include <string>

namespace em34xx {

class Model;
struct ModelVariant;

namespace motif {

// --- motif_dialogs_app.cpp ----------------------------------------------------

// ROM images: what each model needs and its state; import, remove,
// re-check. `required`: the model about to run (its rows come first).
// `need_any`: no model can run yet and one must (first start). True when
// `required` is ready at close; without one, when some model is ready
// (need_any) or always. `required_variant`: the variant of `required` about
// to run (null: any).
bool rom_manager_dialog(Widget owner, const UserDirs& dirs, const Model* required, bool need_any = false,
                        const ModelVariant* required_variant = nullptr);

// True when `model` has its ROM images. Otherwise a warning that names the
// files it lacks and offers to import them in the ROM manager; true when
// they are there afterwards.
bool ensure_model_roms(Widget owner, const UserDirs& dirs, const Model& model, const std::string& what,
                       const ModelVariant* variant = nullptr);

// Edit > Settings (application-wide: startup profile, default TLS
// minimum, burn-in, sound, ROM images, file association).
bool settings_dialog(Widget owner, const UserDirs& dirs, AppSettings& s);

// Help > About: version, user folder, TLS backend, Motif and X server,
// project page, notices.
void about_dialog(Widget owner, const UserDirs& dirs);

// Per-user registration of .em34xx profiles with this executable: a
// shared-mime-info type and a desktop entry under $XDG_DATA_HOME.
bool register_file_association(std::string& error);

// A name prompt (new profile, rename, Save As); `name` in and out.
bool name_dialog(Widget owner, const std::string& title, const std::string& prompt, std::string& name);

// --- motif_dialogs_profile.cpp ------------------------------------------------

enum class ProfileEditMode {
    Connect,   // the OK button says "Connect"
    Save,      // "Save"
    Apply,     // "OK" (Edit > Connection Settings)
};
bool profile_editor_dialog(Widget owner, Profile& p, ProfileEditMode mode, const AppSettings& s,
                           const UserDirs& dirs, const std::string& title);

// TLS Settings (from the profile editor): verify mode, fingerprint with a
// Fetch button that reads the first TLS session's certificate off the UI
// thread, and the optional minimum version.
bool tls_settings_dialog(Widget owner, Profile& p, const AppSettings& s);

// Printer Settings (from the profile editor) of session `session` (0-based):
// the paper under Proprinter output, and host fonts for the printer's faces
// (Courier; with `laserjet`, also Line Printer, CG Times and Univers).
bool printer_settings_dialog(Widget owner, ProfilePrinter& p, size_t session, bool laserjet);

// File > Connect to Profile: the profiles in the user folder with New,
// Edit, Rename, Copy and Delete. Returns the profile to connect, or "".
std::string profile_manager_dialog(Widget owner, const UserDirs& dirs, const AppSettings& s);

// --- motif_dialogs_trust.cpp --------------------------------------------------

// The TLS trust prompt: certificate details and Stop / Connect / Trust
// Permanently (Stop is the default).
telnet::TlsTrustDecision trust_dialog(Widget owner, const telnet::TlsTrustRequest& req, const std::string& profile);

// A certificate that is expired, not yet valid or revoked: every error, the
// certificate, Cancel or Connect Anyway behind "I understand the risk".
// True: connect, this once.
bool certificate_invalid_dialog(Widget owner, const telnet::TlsTrustRequest& req);

// Edit > Keymap: the global keymap's entries; add, edit (with key
// capture by XKB key name), remove, reset to the PCOMM default, the tn5250
// layout.
bool keymap_dialog(Widget owner, KeymapFile& file);

} // namespace motif
} // namespace em34xx
