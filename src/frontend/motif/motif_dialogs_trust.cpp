// SPDX-License-Identifier: GPL-3.0-or-later
// TEMPORARY STUB: replaced by the real implementation.
#include "models/model.hpp"

#include "frontend/motif/motif_dialogs.hpp"
#include "frontend/motif/motif_util.hpp"

namespace em34xx::motif {

telnet::TlsTrustDecision trust_dialog(Widget, const telnet::TlsTrustRequest&, const std::string&) { return telnet::TlsTrustDecision::Reject; }
bool certificate_invalid_dialog(Widget, const telnet::TlsTrustRequest&) { return false; }
bool keymap_dialog(Widget o, KeymapFile&) { info_box(o, "Keymap (stub)"); return false; }

} // namespace em34xx::motif
