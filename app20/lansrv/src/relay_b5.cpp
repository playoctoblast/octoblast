// app20/lansrv/src/relay_b5.cpp -- 3.7 P-YEREL-LANSRV: the relay's half of the LAN room's match recording (net/blt2-net/src/
// relay_b5.rs, the parts a LAN room uses: no newcomer names, no voice markers; see replay_rec.h). 3.7 Y-NOKTA: the round points
// (`--replay-points on`; relay_b5.rs points_on / PointTrack, the policy in replay_points.h rpnt::Track).
//
// When a DataSharing session of a watchable room ends (its CLOSE, or the room closing while it is open) and the server
// records (`--replays on`), the session's store items are moved into a b5::Capture (copied when a returning station still
// streams that session), sanitised on the spot (friend tokens zeroed, one stable virtual MAC per device for the room, no
// SSIDs or lobby request data: SEY §13, B5-FMT2) and offered to the writer's queue. That is all the relay thread does: no
// decoding, no hashing, no file (those run on the writer's thread). A session whose store lost its head (the room cap
// pruned it) or broke is not handed over (a replay must start at set 0). With the switch off nothing here runs.
#include "relay_core.h"
#include "relay_spect.h"
#include "replay_rec.h"

#include <algorithm>
#include <iterator>
#include <tuple>
#include <utility>

namespace lansrv {

using namespace wmnet;
using namespace spect;

bool Relay::set_spect_sim(uint32_t room, const std::array<uint8_t, 8>& sim8) {
  if (!spect_) return false;
  auto it = spect_->rooms.find(room);
  if (it == spect_->rooms.end()) return false;
  it->second.sim8 = sim8;
  return true;
}

void Relay::replays_enable(bool on) {
  const bool lan_host = cfg.mode == mode::LAN && cfg.rejoin;
  const bool v = on && cfg.spectate && spect_ && (cfg.mode == mode::DEDICATED || lan_host);
  if (!b5_) {
    if (!v) return;
    b5_ = std::make_unique<b5::RelayState>();
  }
  b5_->on = v;
}

bool Relay::replays_on() const { return b5_ && b5_->on; }

// 3.7 Y-NOKTA (relay_b5.rs replay_points_enable): keep the round-start containers of the recorded sessions and hand them over
// with the capture (the writer stores them as `<id>.b5p`). Only while the relay records; off by default.
void Relay::replay_points_enable(bool on) {
  if (!b5_) return;
  b5_->points_on = on && b5_->on;
  if (!b5_->points_on) {
    std::vector<uint32_t> rooms;
    for (const auto& [r, t] : b5_->points) rooms.push_back(r);
    for (uint32_t r : rooms) b5_points_close(r, std::nullopt);
  }
}

bool Relay::replay_points_on() const { return b5_ && b5_->points_on; }

void Relay::replay_points_sink(std::function<bool(b5::PointMsg&&)> offer) {
  if (!b5_) b5_ = std::make_unique<b5::RelayState>();
  b5_->offer_point = std::move(offer);
}

std::tuple<uint64_t, uint64_t, size_t, size_t> Relay::replay_points_counts() const {
  if (!b5_) return {0, 0, 0, 0};
  size_t waiting = 0;
  for (const auto& [r, t] : b5_->points) waiting += t.waiting() ? 1 : 0;
  return {b5_->points_sent, b5_->points_dropped, b5_->points.size(), waiting};
}

std::vector<b5::PointMsg> Relay::take_replay_points() {
  if (!b5_) return {};
  return std::exchange(b5_->points_out, {});
}

void Relay::replay_point_lost(uint32_t room) {
  if (!b5_) return;
  auto t = b5_->points.find(room);
  if (t != b5_->points.end()) t->second.lost(&b5_->points_dropped);
}

// the emitter of `room`'s chosen points: the writer's queue (a refusal is a lost point) or, without one, points_out
std::function<bool(const rpnt::PointBox&)> Relay::b5_point_emit(uint32_t room) {
  return [this, room](const rpnt::PointBox& p) {
    b5::PointMsg m;
    m.room = room;
    m.point = p;
    if (b5_->offer_point) return b5_->offer_point(std::move(m));
    b5_->points_out.push_back(std::move(m));
    return true;
  };
}

// relay_b5.rs points_close: the session's capture is made (`ds_epoch`: the capture names the room's stream) or not (the stream
// is dropped): the waiting round start goes first, then the room's track ends either way. The room when the capture names it.
std::optional<uint32_t> Relay::b5_points_close(uint32_t room, std::optional<uint32_t> ds_epoch) {
  if (!b5_) return std::nullopt;
  auto it = b5_->points.find(room);
  if (it == b5_->points.end()) return std::nullopt;
  const bool named = it->second.close(ds_epoch, b5_point_emit(room), &b5_->points_sent, &b5_->points_dropped);
  const size_t count = it->second.count();
  b5_->points.erase(it);
  if (named) return room;
  if (count > 0) {
    b5::PointMsg m;
    m.abort = true;
    m.room = room;
    if (b5_->offer_point) {
      b5_->offer_point(std::move(m));
    } else {
      b5_->points_out.push_back(std::move(m));
    }
  }
  return std::nullopt;
}

// relay_b5.rs b5_point_last: the newest point of `room`'s stream (ds_epoch, set, state SHA-256): the base a replay point must
// name. nullopt without a stream, or after a lost point.
std::optional<std::tuple<uint32_t, uint32_t, rpnt::Id>> Relay::b5_point_last(uint32_t room) const {
  if (!b5_) return std::nullopt;
  auto it = b5_->points.find(room);
  if (it == b5_->points.end() || !it->second.last()) return std::nullopt;
  return std::make_tuple(it->second.epoch(), it->second.last()->first, it->second.last()->second);
}

// relay_b5.rs b5_point_waiting (3.7 R-TEKRAR, H-376): the key of the round start that waits for its replay point
std::optional<std::pair<uint32_t, uint32_t>> Relay::b5_point_waiting(uint32_t room) const {
  if (!b5_) return std::nullopt;
  auto it = b5_->points.find(room);
  if (it == b5_->points.end()) return std::nullopt;
  return it->second.pending_key();
}

// relay_b5.rs b5_point: an R container was stored for `room` (seed_end; its key and bytes, shared with the seed store)
void Relay::b5_point(uint32_t room, uint32_t ds_epoch, uint32_t n, const std::shared_ptr<const std::vector<uint8_t>>& data) {
  if (!b5_ || !b5_->points_on) return;
  // a new session of the room: the older session's stream never reaches a capture
  auto it = b5_->points.find(room);
  if (it != b5_->points.end() && it->second.epoch() != ds_epoch) b5_points_close(room, std::nullopt);
  it = b5_->points.find(room);
  if (it == b5_->points.end()) it = b5_->points.emplace(room, rpnt::Track(ds_epoch)).first;
  it->second.round_start(n, data, b5_point_emit(room), &b5_->points_sent, &b5_->points_dropped);
}

// relay_b5.rs b5_replay_point: the host's replay point of `room` (its checks are done): whether the stream took it
bool Relay::b5_replay_point(uint32_t room, uint32_t ds_epoch, uint32_t n, const std::shared_ptr<const std::vector<uint8_t>>& data) {
  if (!b5_ || !b5_->points_on) return false;
  auto it = b5_->points.find(room);
  if (it == b5_->points.end()) return false;
  return it->second.replay_point(ds_epoch, n, data, b5_point_emit(room), &b5_->points_sent, &b5_->points_dropped);
}

void Relay::replays_sink(std::function<bool(b5::Capture&&)> offer, std::function<size_t()> queued_bytes) {
  if (!b5_) b5_ = std::make_unique<b5::RelayState>();
  b5_->offer = std::move(offer);
  b5_->queued = std::move(queued_bytes);
}

std::vector<b5::Capture> Relay::take_replay_captures() {
  if (!b5_) return {};
  b5_->out_bytes = 0;
  return std::exchange(b5_->out, {});
}

uint64_t Relay::replay_mac_overflow() const { return b5_ ? b5_->mac_overflow : 0; }

void Relay::b5_session_end(uint32_t room_id) {
  // 3.7 Y-NOKTA (relay_b5.rs b5_capture): the session's capture, then its point stream: finished by the capture, or dropped
  if (replays_on() && !b5_capture(room_id, b5::END_CLOSE)) b5_points_close(room_id, std::nullopt);
}

void Relay::b5_room_closing(uint32_t room_id) {
  if (!replays_on()) return;
  auto sr = spect_->rooms.find(room_id);
  if (sr != spect_->rooms.end() && sr->second.open) {
    spect_cut(room_id);
    if (!b5_capture(room_id, b5::END_ROOM_CLOSED)) b5_points_close(room_id, std::nullopt);
  }
  b5_->macs.erase(room_id);   // B5-FMT2: the room's real MACs leave the memory with the room
  b5_points_close(room_id, std::nullopt);   // 3.7 Y-NOKTA: a stream no capture took is dropped
}

bool Relay::b5_capture(uint32_t room_id, uint8_t end) {
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end() || !sr->second.open) return false;
  const uint32_t serial = *sr->second.open;
  // a returning station still streaming this session needs its items: copy them; otherwise take them (the store drops a
  // closed session nobody streams at once, and the whole room store when the room closes)
  bool streamed = false;
  for (const auto& [sid, s] : spect_->sessions)
    streamed = streamed || (s.room == room_id && s.state.k == SState::K::Stream && s.state.serial == serial);
  SpectRoom& r = sr->second;
  SessStore* st = r.store_mut(serial);
  if (!st || st->items.empty() || !st->newest) return false;
  if (st->broken || st->base != 0) {
    ++spect_->counters.b5_incomplete;
    return false;
  }
  const size_t bytes = st->bytes;
  const size_t queued = b5_->queued ? b5_->queued() : 0;
  if (queued + b5_->out_bytes + bytes > b5::INFLIGHT_BYTES_MAX) {
    ++spect_->counters.b5_dropped;
    return false;
  }
  b5::Capture cap;
  if (streamed) {
    cap.items.assign(st->items.begin(), st->items.end());
  } else {
    // the store's accounting follows the items out
    st->bytes = 0;
    r.bytes -= std::min(r.bytes, bytes);
    spect_->store_bytes -= std::min(spect_->store_bytes, bytes);
    cap.items.assign(std::make_move_iterator(st->items.begin()), std::make_move_iterator(st->items.end()));
    st->items.clear();
  }
  std::vector<b5::Mac>& map = b5_->macs[room_id];
  for (Item& it : cap.items) {
    if (it.k == Item::K::Setup) {
      b5::sanitize_setup(&it.data);
    } else if (it.k == Item::K::Assoc) {
      b5_->mac_overflow += b5::sanitize_assoc_stable(&it.assoc, &map);
    }
  }
  cap.open = st->open;
  cap.last_n = st->newest;
  cap.end = end;
  cap.watch8 = r.watch8;
  cap.sim8 = r.sim8;   // REPLAY-SIMID
  cap.bytes = bytes;
  // 3.7 Y-NOKTA: the session's point stream (already on its way to the writer, point by point) ends with it
  cap.points_room = b5_points_close(room_id, cap.open.ds_epoch);
  ++spect_->counters.b5_captures;
  if (b5_->offer) {
    // the writer's own check (budget, queue length) may still refuse it: counted there (Writer::dropped); a lost capture drops
    // its stream (relay_b5.rs: the server loop's PointMsg::Abort)
    const std::optional<uint32_t> pr = cap.points_room;
    if (!b5_->offer(std::move(cap)) && pr && b5_->offer_point) {
      b5::PointMsg m;
      m.abort = true;
      m.room = *pr;
      b5_->offer_point(std::move(m));
    }
  } else {
    b5_->out_bytes += cap.bytes;
    b5_->out.push_back(std::move(cap));
  }
  return true;
}

}  // namespace lansrv
