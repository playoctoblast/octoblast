// app20/ui/screens/build_label.h -- [3.5 SURUM-YAZI] "3.5 (1234)": the version and the build number, small, in the bottom right corner of
// the Ana ekran (desktop, Switch, PS4, phone, tablet). Drawn text only: no item, no focus, no input. Digits and punctuation only,
// so it carries no translatable string. The version is UiIdentity::version, the build number UiIdentity::build (the ui_host's fixed
// value) or, when that is empty (the real app), ui::build_stamp_number().
#pragma once

#include <string>

#include "ui/screens/common.h"

namespace blt2::ui::screens {

// the label's text ("" when there is neither version nor build)
std::string build_label_text(const Ctx& c);
// the height (design points) of the strip at the bottom of the window the layouts keep free of cards and rows, so the label never
// overlaps anything (desktop 24, mobile 30: a phone's rounded corner takes a little more)
float build_label_strip(const Ctx& c);
// paints the label right-aligned in the window's bottom right corner (inside the strip above); returns its rectangle (empty when
// nothing is drawn). `content_bottom` = the lowest y the board's own cards / rows / pill reach: when they run into the strip (a
// window too short for the board, where the cards are cut off by the window anyway) the label is not drawn rather than overlap them.
Rect draw_build_label(Ctx& c, float content_bottom);

// [CLEAN-TAK-2] R-3 the marks after "Sürüm <label>" on Hakkında and Gelişmiş: " (TEST)" as before, plus the network layer of a TEST
// build (" (TEST · ağ v2)" / " (TEST · ağ v1)"; [3.7 T-CILA5] rulings 346/347, was "temiz ağ" / "eski ağ") and of any old-layer build
// (" (ağ v1)"), so a clean TEST app is never mistaken for an
// old-layer one. A clean live build and a build that does not know its layer (UiIdentity::net_layer empty) show what they showed before.
std::string build_marks(const Ctx& c);

// [3.5 SURUM-BILDIRIM] this app's own build number (the one the label shows: UiIdentity::build, else ui::build_stamp_number())
std::string own_build_number(const Ctx& c);
// an internet server announced a newer release than this app (UiFrameInput::update; ui/update_notice.h update_is_newer)
bool update_newer(const Ctx& c);

}  // namespace blt2::ui::screens
