// [GEC-1; docs/v35/GEC-1.md, research docs/v35/GEC-0.md] the seats of a running match a newcomer may join, read from the
// game's own state only (so every station of a room answers the same at the same point of the game).
//
//   0x0210E0AC + s  player kind: 0 none (an EMPTY seat), 1 human, 4 / 5 computer (Normal / Hard)   (U3_RAM_V22 §1)
//   0x0210E0B5 + s  team: 0..3 = Team 1..4, 4 = no team                                              (U3_RAM_V22 §5.2)
//
// Team mode = some present seat (kind != 0) has a team (byte != 4). In a team match joining an EMPTY seat is off (owner,
// 24 Nov 2026, GEC-0 question 3): the empty seat would play alone against the teams. This one function decides it for
// every place that asks: the round-start rule A on every station (emu_session.cpp botseat_after_frame), the match
// parent's PollRoom.free report (the room list) and the newcomer's TAKE_READY free mask (spect_session.cpp). Taking a
// computer player's seat (BOT-1) is unaffected (the seat keeps its team).
#pragma once

#include <cstdint>

namespace blt2::session::gec {

constexpr uint32_t kKinds = 0x0210E0ACu;
constexpr uint32_t kTeams = 0x0210E0B5u;

// rd(addr) -> the byte of emulated ARM9 memory at addr
template <class Rd>
bool team_match(Rd&& rd) {
  for (uint32_t s = 0; s < 8; ++s) {
    const uint8_t k = rd(kKinds + s), t = rd(kTeams + s);
    if (k > 8 || t > 4) return false;   // not the game's table (another screen's bytes): no team mode (V22_S1 §2)
  }
  for (uint32_t s = 0; s < 8; ++s)
    if (rd(kKinds + s) != 0 && rd(kTeams + s) != 4) return true;
  return false;
}

// the empty seats (aids 1..7, kind 0) outside the member byte `members`; 0 in a team match
template <class Rd>
uint8_t free_seats(Rd&& rd, uint8_t members) {
  if (team_match(rd)) return 0;
  uint8_t m = 0;
  for (uint32_t a = 1; a < 8; ++a)
    if (rd(kKinds + a) == 0 && !(members & (1u << a))) m |= uint8_t(1u << a);
  return m;
}

}  // namespace blt2::session::gec
