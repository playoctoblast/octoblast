// app20/host/switch/spect_switch.h -- [3.5 SEY-10] the Switch watches an internet match through the SAME shared spectator
// path as the desktop (session::spectator_link_start, SessionConfig::spectator, the app's SEY-8/9 machinery). What the Switch
// host adds is only this: the link it hands the app, and a memory guard around it. host/switch only: no room identity input
// (docs/v35/SEY-10.md).
//
// Memory guard. The link keeps every received DataSharing set the emulation has not taken yet (spect_link.cpp: a deque of
// ReplaySet, capped at kSetsMax = 400,000 sets = about 1.9 h, a cap for a desktop). On a console that is not a safe number:
// a stalled emulation (a long pause, a wedged session) would let the relay's stream pile up in the process heap. Each set
// costs 72 bytes (8 stations x 4-byte records) to 168 bytes (8 x 16) of heap (measured: tests/test_spect_switch.cpp), so the
// guard ends the watch when more than kBufferedMax sets wait: 54,000 sets = 15 minutes of match at 60 sets/s = 3.7 to 8.7 MiB. A match lasts at most about 7
// minutes and a console that is 15 minutes behind it is not catching up. The guard acts through the app's own "stop watching"
// action (the room list again), never by touching the link's internals (the session reaches its link by dynamic_cast, so the
// link cannot be wrapped).
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "session/session_api.h"

namespace blt2::switch_host::spect {

inline constexpr uint64_t kBufferedMax = 54000;   // sets waiting for the emulation (15 min at 60 sets/s)

// the decision: is the backlog too big to keep?
bool over_cap(uint64_t buffered, uint64_t cap = kBufferedMax);

class BufferGuard {
 public:
  // spectator_link_start() and remembers the link (weakly: the app owns it)
  std::shared_ptr<session::SpectatorLink> start(const session::SpectatorConfig& cfg, std::string* error);
  // remembers a link started elsewhere (tests)
  void adopt(const std::shared_ptr<session::SpectatorLink>& link) { link_ = link; tripped_ = false; }
  // once per second or so, from the host's frame loop: true ONCE when the link of the current watch has more than `cap` sets
  // waiting (the host then dispatches SpectateStop); false otherwise, also when the link is gone
  bool poll(uint64_t cap = kBufferedMax);
  bool alive() const { return !link_.expired(); }   // a link of a current watch exists
  uint64_t last_buffered() const { return last_; }
  uint64_t peak_buffered() const { return peak_; }
  bool tripped() const { return tripped_; }

 private:
  std::weak_ptr<session::SpectatorLink> link_;
  uint64_t last_ = 0, peak_ = 0;
  bool tripped_ = false;
};

}  // namespace blt2::switch_host::spect
