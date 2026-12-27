// app20/lansrv/src/relay_seed.cpp -- see relay_seed.h. relay_seed.rs `impl Relay` (3.6 DURUM-ROLE), function for function;
// comments that explain a decision are relay_seed.rs's. Iteration orders: rooms ascending (relay_seed.rs sorts them),
// joiners ascending (a BTreeMap there), so the records and events come out in the Rust order.
#include <algorithm>
#include <cstdio>
#include <tuple>

#include "relay_spect.h"
#include "wm_net_crypto.h"

namespace lansrv {

using namespace wmnet;
using namespace spect;
using seed::JState;
using seed::Key;
using seed::SeedOpen;
using seed::SeedRec;
namespace sst = seed::status;
namespace srole = seed::seed_role;

namespace {

// relay_spect.rs take_bytes / refund (the same buckets as the catch-up's)
bool take_bytes(std::pair<double, uint64_t>* b, uint64_t now, uint64_t per_s, size_t n) {
  const double burst = double(per_s / CATCHUP_BURST_DIV);
  if (b->second == 0) {
    b->first = burst;
  } else {
    const double dt = double(now > b->second ? now - b->second : 0) / 1e6;
    b->first = std::min(b->first + dt * double(per_s), burst);
  }
  b->second = std::max<uint64_t>(now, 1);
  if (b->first >= double(n)) {
    b->first -= double(n);
    return true;
  }
  return false;
}
void refund(std::pair<double, uint64_t>* b, size_t n) { b->first += double(n); }

std::vector<uint8_t> status_body(uint8_t code, uint32_t xfer, Key key) {
  return SeedRec::make_status(code, xfer, key.first, key.second).encode_body();
}

const char* const ST_GRANTED = "seed_granted";
const char* const ST_SENT = "seed_sent";
const char* const ST_READY = "seed_ready";
const char* const ST_DONE = "seed_done";
const char* const ST_MISSED = "seed_missed";
const char* const ST_FAILED = "seed_failed";
const char* const ST_REFUSED = "seed_refused";
const char* const ST_CANCEL = "seed_cancel";

bool js_open(const JState& s) {   // not Refused / Failed / Cancelled / Done
  return !(s.k == JState::K::Refused || s.k == JState::K::Failed || s.k == JState::K::Cancelled || s.k == JState::K::Done);
}

}  // namespace

// ------------------------------------------------------------------ public API

bool Relay::add_spectator_at(uint64_t now, uint32_t room, uint8_t sp, const Ticket& ticket) {
  // relay_spect.rs add_spectator: SEY-7's plain ticket; on a LAN relay only the match parent's uploader has one
  if (!cfg.spectate || !spect_) return false;
  const bool ok = sp < SPECT_PER_ROOM && spect_->rooms.count(room) && !tickets_.count(ticket.id) &&
                  (spect_->tickets.size() < TICKETS_MAX || spect_->tickets.count(ticket.id));
  if (!ok) {
    ++spect_->counters.tickets_refused;
    return false;
  }
  remove_spectator_at(now, room, sp);
  auto rit = spect_->rooms.find(room);
  if (rit != spect_->rooms.end()) rit->second.slots[sp] = ticket.id;
  SpectTicket t;
  t.ticket = ticket;
  t.room = room;
  t.spect = sp;
  spect_->tickets[ticket.id] = std::move(t);
  ++spect_->counters.tickets_added;
  return true;
}

const seed::SeedCounters* Relay::seed_counters() const { return spect_ ? &spect_->seed.counters : nullptr; }

void Relay::seed_caps(size_t room, size_t relay) {
  if (!spect_) return;
  spect_->seed.room_max_set = room;
  spect_->seed.relay_max_set = relay;
}

std::optional<uint32_t> Relay::seed_ds_epoch(uint32_t room) const {
  auto r = rooms_.find(room);
  if (r == rooms_.end() || !r->second.ds) return std::nullopt;
  return r->second.ds->epoch;
}

size_t Relay::seed_bytes(std::optional<uint32_t> room) const {
  if (!spect_) return 0;
  if (!room) return spect_->seed.bytes;
  auto r = spect_->seed.rooms.find(*room);
  return r == spect_->seed.rooms.end() ? 0 : r->second.bytes;
}

std::pair<std::optional<Key>, std::optional<Key>> Relay::seed_stored(uint32_t room) const {
  if (!spect_) return {};
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return {};
  std::optional<Key> b, d;
  if (r->second.base) b = r->second.base->open.key();
  if (r->second.delta) d = r->second.delta->open.key();
  return {b, d};
}

const char* Relay::seed_joiner(uint32_t room, uint8_t sp) const {
  if (!spect_) return nullptr;
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return nullptr;
  auto j = r->second.joiners.find(sp);
  if (j == r->second.joiners.end()) return nullptr;
  switch (j->second.st.k) {
    case JState::K::Asked: return "asked";
    case JState::K::Waiting: return "waiting";
    case JState::K::Target: return j->second.st.sent ? "sent" : "target";
    case JState::K::Ready: return "ready";
    case JState::K::Done: return "done";
    case JState::K::Refused: return "refused";
    case JState::K::Failed: return "failed";
    case JState::K::Cancelled: return "cancelled";
  }
  return nullptr;
}

// RelayCmd::SeedRole: the seed role of the ticket of spectator `sp` of `room` (after its AddSpectator / AddRejoiner). Only
// with RelayConfig::seed. Returns whether it applied.
bool Relay::seed_role_at(uint64_t now, uint32_t room, uint8_t sp, uint8_t r) {
  if (!cfg.seed || !spect_ || r == srole::NONE || r > srole::WATCH) return false;
  auto rit = spect_->rooms.find(room);
  if (rit == spect_->rooms.end() || sp >= SPECT_PER_ROOM || !rit->second.slots[sp]) return false;
  auto t = spect_->tickets.find(*rit->second.slots[sp]);
  if (t == spect_->tickets.end()) return false;
  // a newcomer's / returning player's role only on its own kind of ticket; the uploader and a watcher (DURUM-YOLLAR) on a
  // plain one
  if ((r == srole::HOST || r == srole::WATCH) != !t->second.rejoin.has_value()) return false;
  t->second.seed = r;
  seed::SeedRoom& sr = spect_->seed.rooms[room];
  sr.last_use = now;
  if (r == srole::HOST) {
    sr.uploader = sp;
  } else {
    sr.joiners[sp] = seed::Joiner{};
    // 3.7 N-HOSTDONUS (H-430; relay_seed.rs): the room's host is a statue: no state will come any more in this match
    // (SeedHost is refused for the statue's seat, also after its player returned), so nobody may wait for one
    const auto rm = rooms_.find(room);
    if (rm != rooms_.end() && rm->second.hs) {
      ++spect_->seed.counters.cancelled;
      seed_joiner_end(room, sp, JState::K::Cancelled, sst::HOST_GONE, ST_CANCEL);
    } else if (r == srole::OWN || r == srole::WATCH) {
      seed_grant(now, room, sp);
    }
  }
  return true;
}

// RelayCmd::SeedAnswer: the host's answer for newcomer `sp` (only while it waits for one)
bool Relay::seed_answer_at(uint64_t now, uint32_t room, uint8_t sp, bool accept) {
  if (!spect_) return false;
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return false;
  auto j = r->second.joiners.find(sp);
  if (j == r->second.joiners.end() || j->second.st.k != JState::K::Asked) return false;
  if (accept) {
    seed_grant(now, room, sp);
  } else {
    ++spect_->seed.counters.answered_no;
    seed_joiner_end(room, sp, JState::K::Refused, sst::REFUSED, ST_REFUSED);
  }
  return true;
}

// ------------------------------------------------------------------ hooks (one line each in relay_spect.cpp)

// The WELCOME flags a ticket's session gets on top of SPECTATE
uint32_t Relay::seed_welcome_flags(const TicketId& tid) const {
  if (!spect_) return 0;
  auto t = spect_->tickets.find(tid);
  return (t != spect_->tickets.end() && t->second.seed != srole::NONE) ? seed::SERVER_FLAG_SEED : 0;
}

// A session bound on a ticket with a seed role
void Relay::seed_session(uint64_t now, uint64_t sid, const TicketId& tid) {
  (void)now;
  auto t = spect_->tickets.find(tid);
  if (t == spect_->tickets.end() || t->second.seed == srole::NONE) return;
  const uint32_t room = t->second.room;
  const uint8_t sp = t->second.spect, r = t->second.seed;
  seed::SeedSess ss;
  ss.room = room;
  ss.spect = sp;
  ss.role = r;
  spect_->seed.sess[sid] = std::move(ss);
  auto rr = spect_->seed.rooms.find(room);
  if (rr != spect_->seed.rooms.end()) {
    auto j = rr->second.joiners.find(sp);
    if (j != rr->second.joiners.end()) {
      j->second.sent_base.reset();
      j->second.sent_delta.reset();
      j->second.bad_ready = false;
      if (j->second.st.k == JState::K::Target) j->second.st.sent = false;
    }
  }
  if (r != srole::HOST) {
    // a granted newcomer that reconnects hears it again
    bool granted = false;
    if (rr != spect_->seed.rooms.end()) {
      auto j = rr->second.joiners.find(sp);
      if (j != rr->second.joiners.end()) {
        // 3.7 N-HOSTDONUS: a transfer that ended before this session was bound (its STATUS had no session to go to, and the
        // newcomer would hold its game for a state that never comes)
        if (j->second.end != 0) seed_push(sid, status_body(j->second.end, 0, {0, 0}));
        const JState::K k = j->second.st.k;
        granted = !(k == JState::K::Asked || k == JState::K::Refused || k == JState::K::Failed || k == JState::K::Cancelled);
      }
    }
    if (granted) seed_push(sid, status_body(sst::GRANTED, 0, {0, 0}));
  }
}

// A SPEC_SEED record may come from this session (its role says who may send what); false = protocol error
bool Relay::seed_allowed(uint64_t sid, const SeedRec& r) const {
  if (!spect_) return false;
  auto s = spect_->seed.sess.find(sid);
  if (s == spect_->seed.sess.end()) return false;
  return s->second.role == srole::HOST ? r.from_uploader() : r.from_newcomer();
}

// 3.6 SEED-KUYRUK (H-304): the bytes of the session's queued STATUS records (spect_flush_one adds them to the spectator
// lane's QueueCap sum; a container counts nothing here: its bytes are the room store's) and whether a record found its
// queue full (then the session is dropped with BYE QUEUE_CAP)
std::pair<size_t, bool> Relay::seed_queued(uint64_t sid) const {
  if (!spect_) return {0, false};
  auto s = spect_->seed.sess.find(sid);
  if (s == spect_->seed.sess.end()) return {0, false};
  size_t n = 0;
  for (const seed::Out& o : s->second.q)
    if (!o.is_box) n += o.rec.size();
  return {n, s->second.over};
}

// The session ended (spect_drop): its queue goes; an upload of it is dropped
void Relay::seed_session_gone(uint64_t sid) {
  if (!spect_) return;
  auto s = spect_->seed.sess.find(sid);
  if (s == spect_->seed.sess.end()) return;
  const uint32_t room = s->second.room;
  const bool host = s->second.role == srole::HOST;
  spect_->seed.sess.erase(s);
  if (host) seed_drop_upload(room, std::nullopt);
}

// RemoveSpectator / a replaced ticket: the newcomer (or the uploader) of index `sp` is forgotten
void Relay::seed_forget(uint32_t room, uint8_t sp) {
  if (!spect_) return;
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return;
  r->second.joiners.erase(sp);
  if (r->second.uploader && *r->second.uploader == sp) {
    r->second.uploader.reset();
    seed_drop_upload(room, std::nullopt);
  }
}

// The match ended (spect_ds_close) / the parent is gone (host statue, parent lost) / the room closes: every transfer and
// wait ends with `code`, the store goes.
void Relay::seed_room_end(uint32_t room, uint8_t code) {
  if (!spect_) return;
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return;
  std::vector<uint8_t> joiners;
  for (const auto& [k, j] : r->second.joiners)
    if (js_open(j.st)) joiners.push_back(k);
  for (uint8_t sp : joiners) {
    ++spect_->seed.counters.cancelled;
    seed_joiner_end(room, sp, JState::K::Cancelled, code, ST_CANCEL);
  }
  seed_drop_upload(room, code);
  r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return;
  const size_t freed = r->second.bytes;
  r->second.base.reset();
  r->second.delta.reset();
  r->second.bytes = 0;
  spect_->seed.bytes -= freed;
}

// The room closed: its seed state goes entirely (the sessions keep their last STATUS until their BYE)
void Relay::seed_close_room(uint32_t room) {
  if (!spect_) return;
  seed_room_end(room, sst::MATCH_END);
  spect_->seed.rooms.erase(room);
}

// ------------------------------------------------------------------ the uploader

// A SPEC_SEED record in R order from session `sid` (allowed by its role). False = a protocol error (the caller drops the
// session): 3.6 SEED-KUYRUK, a second stray READY (seed_ready).
bool Relay::seed_rx(uint64_t now, uint64_t sid, const SeedRec& rec) {
  auto s = spect_->seed.sess.find(sid);
  if (s == spect_->seed.sess.end()) return true;
  const uint32_t room = s->second.room;
  const uint8_t r = s->second.role;
  if (rec.sub == seed::sub::OPEN && r == srole::HOST) {
    seed_open(now, sid, room, rec.open);
  } else if (rec.sub == seed::sub::DATA && r == srole::HOST) {
    seed_data(now, sid, room, rec.xfer, rec.offset, rec.data);
  } else if (rec.sub == seed::sub::END && r == srole::HOST) {
    seed_end(now, sid, room, rec.xfer, rec.size);
  } else if (rec.sub == seed::sub::READY && r != srole::HOST) {
    return seed_ready(now, sid, room, {rec.ds_epoch, rec.n});
  }
  return true;
}

void Relay::seed_refuse(uint64_t sid, uint8_t code, uint32_t xfer, Key key) {
  ++spect_->seed.counters.refused[code];
  if (cfg.log) {
    auto s = spect_->seed.sess.find(sid);
    const uint32_t room = s == spect_->seed.sess.end() ? 0 : s->second.room;
    char b[96];
    std::snprintf(b, sizeof b, "seed room %u upload %u refused: status %u", unsigned(room), unsigned(xfer), unsigned(code));
    log_line(b);
  }
  seed_push(sid, status_body(code, xfer, key));
}

void Relay::seed_open(uint64_t now, uint64_t sid, uint32_t room, const SeedOpen& o) {
  ++spect_->seed.counters.opens;
  // a new OPEN replaces the transfer in flight
  seed_drop_upload(room, std::nullopt);
  const Key key = o.key();
  const std::optional<uint32_t> epoch = seed_ds_epoch(room);
  if (epoch != std::optional<uint32_t>(o.ds_epoch)) return seed_refuse(sid, sst::NO_SESSION, o.xfer, key);
  if (size_t(o.size) > o.cap()) return seed_refuse(sid, sst::TOO_LARGE, o.xfer, key);
  {
    auto sr = spect_->rooms.find(room);
    if (sr == spect_->rooms.end() || sr->second.watch8 != o.watch8) return seed_refuse(sid, sst::IDENTITY, o.xfer, key);
  }
  if (o.point == seed::point::P) {
    // 3.7 Y-NOKTA (G-SUNUCU-NOKTA): a replay point only while the relay records them, against the stream's newest point
    if (!replay_points_on()) return seed_refuse(sid, sst::NO_SESSION, o.xfer, key);
    const auto last = b5_point_last(room);
    if (!last || Key(std::get<0>(*last), std::get<1>(*last)) != o.base_key()) return seed_refuse(sid, sst::NO_BASE, o.xfer, key);
    // 3.7 R-TEKRAR (H-376): and only for the round start that waits for it (its R came first): NO_BASE otherwise
    if (b5_point_waiting(room) != std::optional<Key>(key)) return seed_refuse(sid, sst::NO_BASE, o.xfer, key);
  } else if (o.box_kind == seed::box_kind::DELTA) {
    std::optional<Key> base;
    auto r = spect_->seed.rooms.find(room);
    if (r != spect_->seed.rooms.end() && r->second.base) base = r->second.base->open.key();
    if (base != std::optional<Key>(o.base_key())) return seed_refuse(sid, sst::NO_BASE, o.xfer, key);
  }
  // memory: the room's cap counts what it holds plus this reservation; the relay's evicts idle rooms first
  const size_t size = o.size;
  const size_t room_max = spect_->seed.room_max(), relay_max = spect_->seed.relay_max();
  size_t held = 0;
  if (auto r = spect_->seed.rooms.find(room); r != spect_->seed.rooms.end()) held = r->second.bytes;
  if (held + size > room_max) return seed_refuse(sid, sst::FULL, o.xfer, key);
  while (spect_->seed.bytes + size > relay_max) {
    if (!seed_evict(room)) return seed_refuse(sid, sst::FULL, o.xfer, key);
  }
  seed::SeedRoom& sr = spect_->seed.rooms[room];
  sr.bytes += size;
  sr.last_use = now;
  seed::Upload u;
  u.sid = sid;
  u.open = o;
  u.buf.reserve(size);
  u.last_us = now;
  sr.upload = std::move(u);
  spect_->seed.bytes += size;
}

// Evict the store of the least recently used other room that has no newcomer in progress
bool Relay::seed_evict(uint32_t keep) {
  std::optional<uint32_t> victim;
  uint64_t best_use = 0;
  for (const auto& [id, r] : spect_->seed.rooms) {
    if (id == keep || r.stored_bytes() == 0 || r.upload) continue;
    bool busy = false;
    for (const auto& [k, j] : r.joiners)
      busy = busy || j.st.k == JState::K::Waiting || j.st.k == JState::K::Target || j.st.k == JState::K::Ready;
    if (busy) continue;
    // min_by_key (last_use, id): the first minimum in ascending id order
    if (!victim || r.last_use < best_use) {
      victim = id;
      best_use = r.last_use;
    }
  }
  if (!victim) return false;
  seed::SeedRoom& r = spect_->seed.rooms[*victim];
  const size_t freed = r.stored_bytes();
  r.base.reset();
  r.delta.reset();
  r.bytes -= freed;
  spect_->seed.bytes -= freed;
  ++spect_->seed.counters.evicted;
  return true;
}

// Drop the room's upload in flight (its reservation is freed); `code` = tell the uploader
void Relay::seed_drop_upload(uint32_t room, std::optional<uint8_t> code) {
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end() || !r->second.upload) return;
  seed::Upload u = std::move(*r->second.upload);
  r->second.upload.reset();
  const size_t res = u.open.size;
  r->second.bytes -= res;
  spect_->seed.bytes -= res;
  if (code) seed_refuse(u.sid, *code, u.open.xfer, u.open.key());
}

void Relay::seed_data(uint64_t now, uint64_t sid, uint32_t room, uint32_t xfer, uint32_t offset,
                      const std::vector<uint8_t>& data) {
  std::optional<std::string> rom;
  if (auto rr = rooms_.find(room); rr != rooms_.end() && rr->second.build)
    rom = seed::hex(rr->second.build->second.data(), rr->second.build->second.size());
  // the stored base's state SHA-256 (container offset 24..56): a delta must name it as its base (offset 64..96);
  // 3.7 Y-NOKTA (G-SUNUCU-NOKTA): a replay point the state of the recording stream's newest point
  std::optional<std::vector<uint8_t>> base_sha;
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return;
  if (r->second.upload && r->second.upload->open.point == seed::point::P) {
    if (const auto last = b5_point_last(room)) base_sha = std::vector<uint8_t>(std::get<2>(*last).begin(), std::get<2>(*last).end());
  } else if (r->second.base && r->second.base->data->size() >= seed::BOX_STATE_SHA + seed::BOX_SHA_LEN) {
    const auto& d = *r->second.base->data;
    base_sha = std::vector<uint8_t>(d.begin() + seed::BOX_STATE_SHA, d.begin() + seed::BOX_STATE_SHA + seed::BOX_SHA_LEN);
  }
  if (!r->second.upload) return;
  seed::Upload& u = *r->second.upload;
  if (u.sid != sid || u.open.xfer != xfer) return;   // DATA of a transfer that is gone: ignored
  const uint32_t x = u.open.xfer;
  const Key key = u.open.key();
  if (size_t(offset) != u.buf.size()) {
    seed_drop_upload(room, std::nullopt);
    return seed_refuse(sid, sst::BAD_DATA, x, key);
  }
  if (u.buf.size() + data.size() > size_t(u.open.size)) {
    seed_drop_upload(room, std::nullopt);
    return seed_refuse(sid, sst::TOO_LARGE, x, key);
  }
  u.buf.insert(u.buf.end(), data.begin(), data.end());
  u.last_us = now;
  spect_->seed.counters.bytes_in += data.size();
  std::optional<uint8_t> bad;
  if (!u.head_ok && u.buf.size() >= seed::SEED_BOX_HEAD) {
    if (auto h = seed::box_head(u.buf)) {
      if (auto c = seed::box_check(*h, u.open)) {
        bad = *c;
      } else if (h->kind == seed::box_kind::DELTA) {
        // a delta against another capture of the same base key (the host's base changed): NO_BASE
        std::optional<std::vector<uint8_t>> got;
        if (u.buf.size() >= seed::BOX_BASE_SHA + seed::BOX_SHA_LEN)
          got = std::vector<uint8_t>(u.buf.begin() + seed::BOX_BASE_SHA, u.buf.begin() + seed::BOX_BASE_SHA + seed::BOX_SHA_LEN);
        if (got != base_sha) {
          bad = sst::NO_BASE;
        } else {
          u.head_ok = true;
        }
      } else {
        u.head_ok = true;
      }
    } else {
      bad = sst::HEADER;
    }
  }
  if (!bad && u.head_ok && !u.game_ok) {
    if (auto h = seed::box_head(u.buf)) {
      if (auto g = seed::box_game_sha1(u.buf, *h)) {
        if (g == rom) {
          u.game_ok = true;
        } else {
          bad = sst::IDENTITY;
        }
      }
    }
  }
  if (bad) {
    seed_drop_upload(room, std::nullopt);
    seed_refuse(sid, *bad, x, key);
  }
}

void Relay::seed_end(uint64_t now, uint64_t sid, uint32_t room, uint32_t xfer, uint32_t size) {
  auto rit = spect_->seed.rooms.find(room);
  if (rit == spect_->seed.rooms.end()) return;
  seed::SeedRoom& sr = rit->second;
  if (!sr.upload || sr.upload->sid != sid || sr.upload->open.xfer != xfer) return;
  seed::Upload u = std::move(*sr.upload);
  sr.upload.reset();
  const size_t res = u.open.size;
  bool ok = size == u.open.size && u.buf.size() == res && u.head_ok && u.game_ok;
  if (ok) {
    std::array<uint8_t, 32> d{};
    wmnet::sha256(u.buf.data(), u.buf.size(), d.data());
    ok = d == u.open.sha256;
  }
  if (!ok) {
    sr.bytes -= res;
    spect_->seed.bytes -= res;
    const uint8_t code = (u.buf.size() == res && u.head_ok && !u.game_ok) ? sst::IDENTITY : sst::BAD_SHA;
    return seed_refuse(sid, code, u.open.xfer, u.open.key());
  }
  const Key key = u.open.key();
  const uint8_t pt = u.open.point;
  // 3.7 Y-NOKTA (G-SUNUCU-NOKTA): a replay point goes to the recording's stream, never into the store (its reservation is freed)
  if (pt == seed::point::P) {
    sr.bytes -= res;
    spect_->seed.bytes -= res;
    const auto data = std::make_shared<const std::vector<uint8_t>>(std::move(u.buf));
    const bool took = b5_replay_point(room, key.first, key.second, data);
    if (took) {
      ++spect_->seed.counters.stored_p;
    } else {
      ++spect_->seed.counters.refused[sst::NO_BASE];
    }
    seed_push(sid, status_body(took ? sst::STORED : sst::NO_BASE, xfer, key));
    if (cfg.log) {
      char b[128];
      std::snprintf(b, sizeof b, "seed room %u replay point %u/%u (%zu bytes): %s", unsigned(room), unsigned(key.first),
                    unsigned(key.second), res, took ? "kept" : "no base");
      log_line(b);
    }
    return;
  }
  // store: an R replaces the base and the delta, a J the delta (the reservation becomes the stored bytes)
  seed::Stored st;
  st.open = u.open;
  st.data = std::make_shared<const std::vector<uint8_t>>(std::move(u.buf));
  if (pt == seed::point::R) b5_point(room, key.first, key.second, st.data);   // 3.7 Y-NOKTA: a round point of the recording
  size_t freed = 0;
  if (pt == seed::point::R) {
    freed = sr.stored_bytes();
    sr.base = std::move(st);
    sr.delta.reset();
    for (auto& [k, j] : sr.joiners) j.sent_base.reset();   // a new base (also another capture under the same key) goes out again
  } else {
    freed = sr.delta ? sr.delta->data->size() : 0;
    sr.delta = std::move(st);
    sr.j_at = now;
  }
  sr.bytes -= freed;
  sr.last_use = now;
  spect_->seed.bytes -= freed;
  if (pt == seed::point::R) {
    ++spect_->seed.counters.stored_r;
  } else {
    ++spect_->seed.counters.stored_j;
  }
  seed_push(sid, status_body(sst::STORED, xfer, key));
  if (cfg.log) {
    char b[128];
    std::snprintf(b, sizeof b, "seed room %u stored %s %u/%u (%zu bytes)", unsigned(room), pt == seed::point::R ? "R" : "J",
                  unsigned(key.first), unsigned(key.second), res);
    log_line(b);
  }
  if (pt == seed::point::R) {
    seed_round_start(now, room);
  } else {
    seed_new_j(now, room);
  }
}

// ------------------------------------------------------------------ newcomers

void Relay::seed_event(uint32_t room, uint8_t sp, const char* state) {
  RelayEvent e;
  e.kind = RelayEvent::Kind::SpectState;
  e.room = room;
  e.slot = sp;
  e.state = state;
  events_.push_back(e);
}

void Relay::seed_grant(uint64_t now, uint32_t room, uint8_t sp) {
  ++spect_->seed.counters.granted;
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return;
  const uint64_t j_at = r->second.j_at;
  std::optional<Key> delta;
  if (r->second.delta) delta = r->second.delta->open.key();
  auto j = r->second.joiners.find(sp);
  if (j == r->second.joiners.end()) return;
  j->second.st = JState{JState::K::Waiting, {0, 0}, false};
  j->second.bad_ready = false;
  // the J stored now, while its cap runs: this one; else the next J
  if (delta && now < j_at + seed::SYNC_CAP_US) {
    j->second.st = JState{JState::K::Target, *delta, false};
    j->second.deadline = j_at + seed::SYNC_CAP_US;
  }
  if (auto sid = seed_sid(room, sp)) seed_push(*sid, status_body(sst::GRANTED, 0, delta.value_or(Key{0, 0})));
  seed_event(room, sp, ST_GRANTED);
}

// A J was stored: every waiting newcomer targets it
void Relay::seed_new_j(uint64_t now, uint32_t room) {
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end() || !r->second.delta) return;
  const Key k = r->second.delta->open.key();
  for (auto& [sp, j] : r->second.joiners) {
    if (j.st.k == JState::K::Waiting) {
      j.st = JState{JState::K::Target, k, false};
      j.deadline = now + seed::SYNC_CAP_US;
      j.bad_ready = false;
    }
  }
}

// A round start was stored: READY newcomers are done; the ones still on their J missed it
void Relay::seed_round_start(uint64_t now, uint32_t room) {
  (void)now;
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return;
  std::vector<std::pair<uint8_t, JState>> list;
  for (const auto& [k, j] : r->second.joiners) list.emplace_back(k, j.st);
  for (const auto& [sp, st] : list) {
    if (st.k == JState::K::Ready) {
      ++spect_->seed.counters.done;
      auto rr = spect_->seed.rooms.find(room);
      if (rr != spect_->seed.rooms.end()) {
        auto j = rr->second.joiners.find(sp);
        if (j != rr->second.joiners.end()) j->second.st = JState{JState::K::Done, {0, 0}, false};
      }
      seed_event(room, sp, ST_DONE);
    } else if (st.k == JState::K::Target) {
      seed_miss(room, sp);
    }
  }
}

void Relay::seed_miss(uint32_t room, uint8_t sp) {
  ++spect_->seed.counters.missed;
  const std::optional<uint64_t> sid = seed_sid(room, sp);
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return;
  auto j = r->second.joiners.find(sp);
  if (j == r->second.joiners.end()) return;
  const Key key = j->second.st.k == JState::K::Target ? j->second.st.key : Key{0, 0};
  ++j->second.misses;
  if (j->second.misses >= seed::SEED_MISSES_MAX) {
    ++spect_->seed.counters.failed;
    return seed_joiner_end(room, sp, JState::K::Failed, sst::FAILED, ST_FAILED);
  }
  j->second.st = JState{JState::K::Waiting, {0, 0}, false};
  j->second.sent_delta.reset();
  j->second.bad_ready = false;
  if (sid) {
    auto s = spect_->seed.sess.find(*sid);
    if (s != spect_->seed.sess.end()) {
      auto& q = s->second.q;
      q.erase(std::remove_if(q.begin(), q.end(), [](const seed::Out& o) { return !(o.is_box && o.base); }), q.end());
    }
    seed_push(*sid, status_body(sst::MISSED, 0, key));
  }
  seed_event(room, sp, ST_MISSED);
}

void Relay::seed_joiner_end(uint32_t room, uint8_t sp, JState::K to, uint8_t code, const char* ev) {
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return;
  auto j = r->second.joiners.find(sp);
  if (j == r->second.joiners.end()) return;
  j->second.st = JState{to, {0, 0}, false};
  j->second.end = code;
  if (auto sid = seed_sid(room, sp)) {
    auto s = spect_->seed.sess.find(*sid);
    if (s != spect_->seed.sess.end()) s->second.q.clear();
    seed_push(*sid, status_body(code, 0, {0, 0}));
  }
  seed_event(room, sp, ev);
}

// 3.6 SEED-KUYRUK (H-304): a READY that is not for the joiner's current J gets READY_BAD once; another one before its
// state moves on (a new J, a miss, a grant, a new session) answers nothing and returns false: a protocol error
bool Relay::seed_ready(uint64_t now, uint64_t sid, uint32_t room, Key key) {
  (void)now;
  auto s = spect_->seed.sess.find(sid);
  if (s == spect_->seed.sess.end()) return true;
  const uint8_t sp = s->second.spect;
  auto r = spect_->seed.rooms.find(room);
  if (r == spect_->seed.rooms.end()) return true;
  auto j = r->second.joiners.find(sp);
  if (j == r->second.joiners.end()) return true;
  if (j->second.st.k == JState::K::Target && j->second.st.key == key) {
    j->second.st = JState{JState::K::Ready, key, false};
    ++spect_->seed.counters.ready;
    seed_push(sid, status_body(sst::READY_OK, 0, key));
    seed_event(room, sp, ST_READY);
  } else if (j->second.bad_ready) {
    return false;
  } else {
    j->second.bad_ready = true;
    seed_push(sid, status_body(sst::READY_BAD, 0, key));
  }
  return true;
}

// The live session of spectator `sp` of `room`
std::optional<uint64_t> Relay::seed_sid(uint32_t room, uint8_t sp) const {
  auto r = spect_->rooms.find(room);
  if (r == spect_->rooms.end() || sp >= SPECT_PER_ROOM || !r->second.slots[sp]) return std::nullopt;
  auto t = spect_->tickets.find(*r->second.slots[sp]);
  if (t == spect_->tickets.end() || !t->second.live) return std::nullopt;
  const uint64_t sid = *t->second.live;
  if (!spect_->seed.sess.count(sid)) return std::nullopt;
  return sid;
}

// Queue a STATUS record for session `sid`. 3.6 SEED-KUYRUK (H-304): never past SEED_QUEUE_MAX items; a record that finds
// the queue full is not queued and marks the session, which spect_flush_one then drops (QUEUE_CAP)
void Relay::seed_push(uint64_t sid, std::vector<uint8_t> body) {
  auto s = spect_->seed.sess.find(sid);
  if (s == spect_->seed.sess.end()) return;
  if (s->second.q.size() >= seed::SEED_QUEUE_MAX) {
    s->second.over = true;
    return;
  }
  seed::Out o;
  o.rec = std::move(body);
  s->second.q.push_back(std::move(o));
}

// ------------------------------------------------------------------ timers and the down-link

// spect_poll: a stalled upload; newcomers past their cap; what each newcomer's session needs queued
void Relay::seed_poll(uint64_t now) {
  if (!cfg.seed || !spect_) return;
  std::vector<uint32_t> rooms;
  for (const auto& [id, r] : spect_->seed.rooms) rooms.push_back(id);
  for (uint32_t room : rooms) {
    {
      auto r = spect_->seed.rooms.find(room);
      const bool stalled = r != spect_->seed.rooms.end() && r->second.upload &&
                           now > r->second.upload->last_us + seed::SEED_UPLOAD_IDLE_US;
      if (stalled) seed_drop_upload(room, sst::TIMEOUT);
    }
    std::vector<uint8_t> late;
    for (const auto& [k, j] : spect_->seed.rooms[room].joiners)
      if (j.st.k == JState::K::Target && now > j.deadline) late.push_back(k);
    for (uint8_t sp : late) seed_miss(room, sp);
    seed_up_gone(now, room);
    // queue the containers a newcomer's session lacks (the base as soon as granted, its J's delta)
    std::vector<uint8_t> spects;
    for (const auto& [k, j] : spect_->seed.rooms[room].joiners) spects.push_back(k);
    for (uint8_t sp : spects) {
      const std::optional<uint64_t> sid = seed_sid(room, sp);
      if (!sid) continue;
      seed::SeedRoom& r = spect_->seed.rooms[room];
      seed::Joiner& j = r.joiners[sp];
      struct Add {
        SeedOpen open;
        std::shared_ptr<const std::vector<uint8_t>> data;
        bool base;
      };
      std::vector<Add> add;
      std::optional<Key> sent_base = j.sent_base, sent_delta = j.sent_delta;
      const bool want = j.st.k == JState::K::Waiting || j.st.k == JState::K::Target;
      if (want && r.base && std::optional<Key>(r.base->open.key()) != j.sent_base) {
        add.push_back({r.base->open, r.base->data, true});
        sent_base = r.base->open.key();
        sent_delta.reset();
      }
      if (j.st.k == JState::K::Target) {
        const Key key = j.st.key;
        if (r.delta && r.delta->open.key() == key && sent_delta != std::optional<Key>(key)) {
          if (sent_base == std::optional<Key>(r.delta->open.base_key())) {
            add.push_back({r.delta->open, r.delta->data, false});
            sent_delta = key;
          }
        }
      }
      if (add.empty()) continue;
      j.sent_base = sent_base;
      j.sent_delta = sent_delta;
      auto& q = spect_->seed.sess[*sid].q;
      for (auto& a : add) {
        if (a.base) {
          // a newer base replaces an older one still queued (and the delta against it)
          q.erase(std::remove_if(q.begin(), q.end(), [](const seed::Out& o) { return o.is_box && !o.opened; }), q.end());
        }
        seed::Out o;
        o.is_box = true;
        o.open = a.open;
        o.data = a.data;
        o.off = 0;
        o.opened = false;
        o.base = a.base;
        q.push_back(std::move(o));
      }
    }
  }
}

// 3.7 N-CILA (N-HOSTDONUS KI-2, relay_seed.rs seed_up_gone): the host still plays, but nobody sends its states any more. After
// SEED_UP_GONE_US whoever still waits for an answer or a J hears HOST_GONE and plays from set 0; a new SeedHost before that serves
// them as if nothing happened
void Relay::seed_up_gone(uint64_t now, uint32_t room) {
  auto it = spect_->seed.rooms.find(room);
  if (it == spect_->seed.rooms.end()) return;
  seed::SeedRoom& r = it->second;
  if (r.uploader && seed_sid(room, *r.uploader)) {
    r.up_gone_at.reset();
    return;
  }
  if (!r.up_gone_at) r.up_gone_at = now;
  if (now <= *r.up_gone_at + seed::SEED_UP_GONE_US) return;
  std::vector<uint8_t> waiting;
  for (const auto& [k, j] : r.joiners)
    if (j.st.k == JState::K::Asked || j.st.k == JState::K::Waiting) waiting.push_back(k);
  for (uint8_t sp : waiting) {
    ++spect_->seed.counters.cancelled;
    seed_joiner_end(room, sp, JState::K::Cancelled, sst::HOST_GONE, ST_CANCEL);
  }
}

// spect_flush_one, before the link builds: move what the pacing allows from the session's seed queue into its link (STATUS
// records at once; containers while its unacked R bytes are below SEED_INFLIGHT_MAX)
void Relay::seed_pump(uint64_t now, uint64_t sid) {
  if (!cfg.seed || !spect_) return;
  const uint64_t per_s = cfg.mode == mode::LAN ? seed::SEED_BYTES_PER_S_LAN : seed::SEED_BYTES_PER_S;
  auto ssit = spect_->seed.sess.find(sid);
  if (ssit == spect_->seed.sess.end()) return;
  auto sit = spect_->sessions.find(sid);
  if (sit == spect_->sessions.end()) return;
  seed::SeedSess& ss = ssit->second;
  SpectSession& sess = sit->second;
  std::optional<Key> done_target;
  for (int guard = 0; guard < 4096; ++guard) {
    if (ss.q.empty()) break;
    seed::Out& front = ss.q.front();
    std::vector<uint8_t> body;
    if (!front.is_box) {
      body = front.rec;
    } else {
      if (sess.link->r_unacked_bytes() >= seed::SEED_INFLIGHT_MAX) break;
      if (!front.opened) {
        ss.xfer += 1;
        front.open.xfer = ss.xfer;
        body = SeedRec::make_open(front.open).encode_body();
      } else if (front.off < front.data->size()) {
        const size_t end = std::min(front.off + seed::SEED_DATA_MAX, front.data->size());
        body = SeedRec::make_data(front.open.xfer, uint32_t(front.off),
                                  std::vector<uint8_t>(front.data->begin() + front.off, front.data->begin() + end))
                   .encode_body();
      } else {
        body = SeedRec::make_end(front.open.xfer, uint32_t(front.data->size())).encode_body();
      }
    }
    const bool paced = front.is_box;
    if (paced) {
      if (!take_bytes(&spect_->seed.bucket, now, seed::SEED_BYTES_PER_S_RELAY, body.size())) break;
      if (!take_bytes(&ss.bucket, now, per_s, body.size())) {
        refund(&spect_->seed.bucket, body.size());
        break;
      }
    }
    if (!sess.link->queue_r_raw(seed::SPEC_SEED, body, 0, now)) {
      if (paced) {
        refund(&spect_->seed.bucket, body.size());
        refund(&ss.bucket, body.size());
      }
      if (front.is_box && !front.opened && paced) ss.xfer -= 1;
      break;
    }
    ++spect_->seed.counters.records_out;
    spect_->seed.counters.bytes_out += body.size();
    if (!front.is_box) {
      ss.q.pop_front();
    } else if (!front.opened) {
      front.opened = true;
    } else if (front.off < front.data->size()) {
      front.off = std::min(front.off + seed::SEED_DATA_MAX, front.data->size());
    } else {
      if (!front.base) done_target = front.open.key();
      ss.q.pop_front();
    }
  }
  if (done_target) {
    auto r = spect_->seed.rooms.find(ss.room);
    if (r != spect_->seed.rooms.end()) {
      auto j = r->second.joiners.find(ss.spect);
      if (j != r->second.joiners.end() && j->second.st == JState{JState::K::Target, *done_target, false}) {
        j->second.st.sent = true;
        seed_event(ss.room, ss.spect, ST_SENT);
      }
    }
  }
}

}  // namespace lansrv
