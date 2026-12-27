// app20/lansrv/tests/test_cast.cpp -- [3.7 P-LANCAST] the cast forwarder's rules (cast_fwd.h), as net/blt2-net/src/cast_fwd.rs and its
// use in net/blt2-net/tests/lan_cast.rs: what is forwarded, the queue bound, skipping to the next SPEC_OPEN after an overflow or a lost
// uplink, the uplink's window.
#include <vector>

#include "cast_fwd.h"
#include "test_main.h"

using namespace lansrv::cast;

namespace {
std::vector<uint8_t> event(uint8_t kind) {
  std::vector<uint8_t> b(16, 0);
  b[8] = kind;
  return b;
}
}  // namespace

TEST(cast, forwards_the_game_records_and_skips_after_a_loss) {
  Fwd f;
  f.push(kOpen, std::vector<uint8_t>(30, 1));
  f.push(kAssoc, std::vector<uint8_t>(40, 2));
  f.push(kSets, std::vector<uint8_t>(100, 3));
  f.push(kEvent, event(ev::K1));
  f.push(kEvent, event(7));    // ROOM_END: the LAN relay's word to its spectator
  f.push(kEvent, event(8));    // NO_HISTORY
  f.push(kEvent, event(9));    // REJOIN_LIVE
  f.push(0x0A, std::vector<uint8_t>(12, 0));   // SPEC_REQ never goes up
  f.push(kEvent, std::vector<uint8_t>(4, 0));  // too short to be an event
  CHECK_EQ(f.pending(), size_t(4));
  CHECK_EQ(f.pending_bytes(), size_t(30 + 40 + 100 + 16));
  // the uplink takes two now, the rest later, in order
  std::vector<uint8_t> sent;
  int room = 2;
  f.pump([&](uint8_t t, const std::vector<uint8_t>&) {
    if (room == 0) return false;
    --room;
    sent.push_back(t);
    return true;
  });
  CHECK_EQ(sent.size(), size_t(2));
  CHECK_EQ(int(sent[0]), int(kOpen));
  CHECK_EQ(int(sent[1]), int(kAssoc));
  CHECK_EQ(f.counters.records_up, uint64_t(2));
  // the uplink is lost: the rest of this session goes; nothing until the next SPEC_OPEN
  f.link_lost();
  CHECK(f.skipping());
  CHECK_EQ(f.pending(), size_t(0));
  f.push(kSets, std::vector<uint8_t>(10, 4));
  f.push(kEvent, event(ev::CLOSE));
  CHECK_EQ(f.pending(), size_t(0));
  CHECK_EQ(f.counters.skipped, uint64_t(2));
  f.push(kOpen, std::vector<uint8_t>(30, 5));
  CHECK(!f.skipping());
  CHECK_EQ(f.pending(), size_t(1));
  sent.clear();
  f.pump([&](uint8_t t, const std::vector<uint8_t>&) {
    sent.push_back(t);
    return true;
  });
  CHECK_EQ(sent.size(), size_t(1));
  CHECK_EQ(f.pending_bytes(), size_t(0));
}

TEST(cast, the_queue_is_bounded) {
  Fwd f;
  f.push(kOpen, std::vector<uint8_t>(30, 1));
  const std::vector<uint8_t> big(1000, 7);
  size_t n = 0;
  while (!f.skipping() && n < 10000) {
    f.push(kSets, big);
    ++n;
  }
  CHECK(f.skipping());
  CHECK_EQ(f.counters.overflows, uint64_t(1));
  CHECK_EQ(f.pending(), size_t(0));
  CHECK(n * 1000 + 30 > kQueueMax && (n - 1) * 1000 + 30 <= kQueueMax);
  f.push(kSets, big);
  CHECK_EQ(f.pending(), size_t(0));
  f.push(kOpen, std::vector<uint8_t>(30, 1));
  CHECK_EQ(f.pending(), size_t(1));
}
