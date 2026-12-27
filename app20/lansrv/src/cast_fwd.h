// app20/lansrv/src/cast_fwd.h -- [3.7 P-LANCAST] the cast forwarder's rules (docs/v37/P-LANCAST.md), the C++ twin of
// net/blt2-net/src/cast_fwd.rs, record for record, on raw records (type, body) as the spectator lane carries them.
//
// The LAN host's app watches its own LAN relay as a spectator and gets the room's records in R order. The forwarder keeps the
// ones a watcher needs (SPEC_OPEN, SPEC_ASSOC, SPEC_SETUP, SPEC_SETS and the match events CLOSE, JOIN, LEFT, K1, HOST_STATUE,
// PARENT_LOST) and queues them, unchanged, for the uplink session to the internet relay (the cast source). What the uplink
// cannot take waits here, at most kQueueMax bytes; past that, and after a lost uplink, the waiting records and the rest of
// that DataSharing session are dropped: forwarding starts again with the next SPEC_OPEN. It never slows the LAN match.
// Pure (std only): every platform's app links it with lansrv.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <utility>
#include <vector>

namespace lansrv::cast {

constexpr size_t kQueueMax = size_t(4) << 20;   // cast_fwd.rs FWD_QUEUE_MAX
// spect_wire.rs record types and event kinds (SEY_PROTOCOL §5.3)
constexpr uint8_t kOpen = 0x0B, kSetup = 0x0C, kSets = 0x0D, kEvent = 0x0E, kAssoc = 0x0F;
namespace ev {
constexpr uint8_t CLOSE = 1, JOIN = 2, LEFT = 3, K1 = 4, HOST_STATUE = 5, PARENT_LOST = 6;
}

struct Counters {
  uint64_t records_in = 0, records_up = 0, bytes_up = 0, dropped = 0, overflows = 0, skipped = 0;
};

// a record the cast carries (the LAN relay's words to its own spectator, ROOM_END, NO_HISTORY, the REJOIN events, are not the
// game's); an event body shorter than its kind's offset is not one
bool forwarded(uint8_t type, const std::vector<uint8_t>& body);

class Fwd {
 public:
  void push(uint8_t type, std::vector<uint8_t> body);   // one record of the local spectator session, in R order
  void link_lost();                                       // the uplink session was lost: the rest of the session goes
  // moves waiting records to the uplink while `send` takes them (false = its window is full now)
  void pump(const std::function<bool(uint8_t, const std::vector<uint8_t>&)>& send);
  size_t pending_bytes() const { return pending_bytes_; }
  size_t pending() const { return pending_.size(); }
  bool skipping() const { return skip_; }
  Counters counters;

 private:
  void overflow();
  std::deque<std::pair<uint8_t, std::vector<uint8_t>>> pending_;
  size_t pending_bytes_ = 0;
  bool skip_ = false;
};

}  // namespace lansrv::cast
