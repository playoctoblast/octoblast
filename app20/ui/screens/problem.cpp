// app20/ui/screens/problem.cpp -- where the Sorun card goes (canvas Sorun.dc.html; screens.rs notice_card). Owner: track B.
// The list and settings boards show it inline at the top of their content (it pushes the list down, as U2); the others
// get it as a modal card over a scrim (ui.cpp), with the pad focus inside the card.
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

bool shows_problem_inline(AppState s) {
  switch (s) {
    case AppState::Lan:
    case AppState::Internet:
    case AppState::Room:
    case AppState::Booting:
    case AppState::Settings:
    case AppState::Advanced:
      return true;
    default:
      return false;
  }
}

// [v22-replay] Tekrarlar closes its delete confirm on B first, then sends its own Back
bool handles_back(AppState s) {
  return s == AppState::Room || s == AppState::Booting || s == AppState::Controls || s == AppState::Replays ||
         s == AppState::Events ||   // [3.5 EVT-UI] its open form / question closes on B first
         s == AppState::Leaders ||  // [3.7 W-LIDER] its open question / row closes on B first
         s == AppState::Servers ||  // [3.7 X-MASTER] its password panel closes on B first
         s == AppState::OwnKey;     // [3.7 Z-ANAHTAR] its question closes on B first
}

}  // namespace blt2::ui::screens
