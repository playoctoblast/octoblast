// app20/host/switch/ldn/ldn_cards.h -- [v3.1 LDN-7] the error cards of the Switch's local wireless (Kablosuz, LDN) as the
// app's Sorun card shows them (UiProblem: title, one action sentence, the technical line behind "Ayrıntı").
// docs/v31/w1_LDN7.md §3 listed the drafts; the shown texts are the owner's final ones ("Lokal oyun", ruling 139,
// docs/v31/w1_LDN7T.md); ldn_ui.h decides when each one is shown.
//
// Pure (ui/ui_input.h only), so tests/ui_host builds the same cards for its screenshots (ldn_cards_ui_host.cpp).
// host/switch/** is outside the room identity.
#pragma once

#include <string>

#include "ui/ui_input.h"

namespace blt2::switch_host::ldn {

enum class Card : int {
  Identity,       // ldn:u refused, or the LCID is not the forwarder's: "Lokal oyun için Octoblast'ı ana menü simgesinden aç."
  Lost,           // a joined network went away (see LostWhy)
  Full,           // the network holds 8 consoles (or the host turned this console away)
  JoinFailed,     // the room's network could not be joined (not found any more, no answer in 5 s, refused)
  CreateFailed,   // this console's network did not come up
  Mitm,           // ldn_mitm looks installed (it takes ldn:u over; L5-4 was a log line only)
  Controllers,    // [3.5 LDN-KART] 2203-0144: the room (create or join) was refused because of the wireless controllers
};

enum class LostWhy : int {
  HostClosed,     // DestroyedByUser: the host closed its room / network
  HostSlept,      // DestroyedBySystem: the host slept, pressed HOME too long or quit the game
  SignalLost,     // SignalLost: too far apart, or something in between
  ThisConsole,    // DisconnectedBySystem: this console slept or left the network itself
  Other,
};

const char* card_name(Card c);       // "identity", "lost", "full", "join_failed", "create_failed", "mitm", "controllers" (logs, ui_host)
const char* lost_name(LostWhy w);    // "host_closed", "host_slept", "signal_lost", "this_console", "other"
bool card_from_name(const std::string& s, Card* c);
bool lost_from_name(const std::string& s, LostWhy* w);

// The card. `detail` goes behind "Ayrıntı" (the Result, the reason's name, the program ID).
UiProblem make_card(Card c, LostWhy why = LostWhy::Other, const std::string& detail = std::string());

}  // namespace blt2::switch_host::ldn
