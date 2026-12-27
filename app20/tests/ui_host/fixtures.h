// app20/tests/ui_host/fixtures.h -- hand-built UiFrameInput states for ui_host (owner: track B grows it).
// One fixture per AppState plus the problem/toast variants; every board is screenshotted from these, so
// they must cover the awkward data too (8 members, long names, Turkish letters, Gone/Slow members, empty lists).
#pragma once

#include <string>

#include "ui/ui_input.h"

namespace blt2::tools {

// Returns false for an unknown name. Names: home party lan internet settings advanced controls room booting
// match match_menu (AppState names, ui/ui_input.h to_string).
bool fixture_for(const std::string& name, UiFrameInput& out);

// Static parts shared by every fixture (platform, identity, settings).
UiFrameInput base_fixture();

}  // namespace blt2::tools
