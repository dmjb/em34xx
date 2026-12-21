// SPDX-License-Identifier: GPL-3.0-or-later
// TEMPORARY STUB: replaced by the real implementation.
#include "models/model.hpp"

#include "frontend/motif/motif_output_tray.hpp"
#include "frontend/motif/motif_util.hpp"

namespace em34xx::motif {

void show_output_tray(Widget o, Application&, std::function<ProfilePrinter(const std::string&)>) { info_box(o, "Output tray (stub)"); }
void refresh_output_tray() {}
void close_output_tray() {}

} // namespace em34xx::motif
