// app20/lansrv/src/relay_spect.cpp -- see relay_spect.h. relay_spect.rs `impl Relay` (and the parts of spect_wire.rs it
// uses), function for function; comments that explain a decision are relay_spect.rs's.
#include "relay_spect.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace lansrv {

using namespace wmnet;
using namespace spect;

namespace {

inline uint64_t sat_sub(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }

uint64_t wall_ms() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

OutItem control(const Record& r) {
  OutItem it;
  it.bytes = encode_framed(std::nullopt, r);
  it.prio = prio::CONTROL;
  return it;
}

// relay_spect.rs take_bytes / refund: a byte bucket with a quarter-second burst
bool take_bytes(std::pair<double, uint64_t>* b, uint64_t now, uint64_t per_s, size_t n) {
  const double burst = double(per_s / CATCHUP_BURST_DIV);
  if (b->second == 0) {
    b->first = burst;
  } else {
    const double dt = double(sat_sub(now, b->second)) / 1e6;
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

// spect_wire.rs spect_welcome (REJOIN-LAN: the spectator lane's WELCOME names the dedicated lane on a LAN relay too;
// the decoders require it)
Welcome spect_welcome(uint8_t spect, uint32_t t_drop_ms) {
  Welcome w;
  w.proto = PROTO_VERSION;
  w.role = ROLE_SPECTATOR;
  w.slot = spect;
  w.mode = mode::DEDICATED;
  w.max_stations = static_cast<uint8_t>(MAX_STATIONS);
  w.t_drop_ms = t_drop_ms;
  w.server_flags = SERVER_FLAG_SPECTATE;
  return w;
}

struct SpectHello {
  uint16_t proto = 0;
  std::array<uint8_t, 16> ticket_id{};
  std::array<uint8_t, 8> watch8{};
  std::array<uint8_t, 20> rom_sha1{};
  uint64_t client_time_ms = 0;
};

// spect_wire.rs decode_spect_hello: exactly flags 1, mac zero, reserved zero, padding zero
bool decode_spect_hello(const uint8_t* p, size_t n, SpectHello* out) {
  if (n != HELLO_LEN - HEADER_LEN - TAG_LEN) return false;
  Reader r(p, n);
  out->proto = r.u16();
  if (r.u16() != HELLO_FLAG_SPECTATOR) return false;
  const uint8_t* q = nullptr;
  if (!r.take(16, &q)) return false;
  std::memcpy(out->ticket_id.data(), q, 16);
  if (!r.take(6, &q)) return false;
  for (int i = 0; i < 6; ++i)
    if (q[i] != 0) return false;
  if (r.u16() != 0) return false;
  if (!r.take(8, &q)) return false;
  std::memcpy(out->watch8.data(), q, 8);
  if (!r.take(20, &q)) return false;
  std::memcpy(out->rom_sha1.data(), q, 20);
  out->client_time_ms = r.u64();
  if (!r.ok) return false;
  for (size_t i = r.pos; i < n; ++i)
    if (p[i] != 0) return false;
  return true;
}

void encode_table(Writer& w, const AssocTable& t) {
  w.u32(t.bss_epoch);
  w.u8(t.aid_mask);
  w.u8(t.kind);
  w.u16(0);
  for (size_t a = 0; a < 8; ++a) {
    if (t.aid_mask & (1u << a)) {
      w.bytes(t.entries[a].first.data(), 6);
      w.bytes(t.entries[a].second.data(), 30);
    } else {
      w.zeros(ASSOC_ENTRY_BYTES);
    }
  }
}

// SPEC_REQ's strict decoder (spect_wire.rs SpectRecord::decode_body, SPEC_REQ arm)
bool decode_req(const uint8_t* b, size_t n, SpecReq* q) {
  if (n != 12) return false;
  Reader r(b, n);
  q->flags = r.u8();
  q->codecs = r.u8();
  const uint16_t res = r.u16();
  q->resume_epoch = r.u32();
  q->resume_n = r.u32();
  const uint8_t m = q->flags & (req_flags::FROM_START | req_flags::NEXT_SESSION);
  if (res != 0) return false;
  if (m != req_flags::FROM_START && m != req_flags::NEXT_SESSION) return false;
  if (q->flags & ~(req_flags::FROM_START | req_flags::NEXT_SESSION)) return false;
  if (q->codecs != 0x01) return false;
  if (q->resume_epoch == 0 && q->resume_n != 0) return false;
  if (q->resume_epoch != 0 && m != req_flags::FROM_START) return false;
  return true;
}

}  // namespace

// ------------------------------------------------------------------ wire (spect_wire.rs)

namespace spect {

std::vector<uint8_t> open_body(const SpecOpen& x) {
  std::vector<uint8_t> b;
  Writer w(b);
  w.u32(x.ds_epoch);
  w.u32(x.bss_epoch);
  w.u8(x.port);
  w.u8(x.l);
  w.u16(x.aid_bitmap);
  w.u16(x.data_len);
  w.u8(x.ds_flags);
  w.u8(x.host_engine);
  w.u8(x.spec_flags);
  w.u8(x.codec);
  w.u16(static_cast<uint16_t>(CHUNK_SETS));
  w.u16(BATCH_MS);
  w.u16(0);
  w.u32(x.first_n);
  w.u32(x.live_n);
  return b;
}

std::vector<uint8_t> setup_body(uint32_t ds_epoch, uint32_t at_n, const std::vector<uint8_t>& block) {
  std::vector<uint8_t> b;
  Writer w(b);
  w.u32(ds_epoch);
  w.u32(at_n);
  w.u16(static_cast<uint16_t>(block.size()));
  w.u16(0);
  w.bytes(block);
  return b;
}

std::vector<uint8_t> assoc_body(const SpecAssoc& x) {
  std::vector<uint8_t> b;
  Writer w(b);
  w.u32(x.ds_epoch);
  w.u32(x.at_n);
  w.u8(static_cast<uint8_t>(x.tables.size()));
  w.u8(0);
  w.u16(0);
  for (const auto& t : x.tables) encode_table(w, t);
  return b;
}

std::vector<uint8_t> sets_body(uint32_t ds_epoch, uint32_t first_n, uint16_t count, uint8_t flags, uint8_t codec,
                               uint64_t t_us, uint32_t live_n, const std::vector<uint8_t>& data) {
  std::vector<uint8_t> b;
  b.reserve(SETS_HEAD + data.size());
  Writer w(b);
  w.u32(ds_epoch);
  w.u32(first_n);
  w.u16(count);
  w.u8(flags);
  w.u8(codec);
  w.u64(t_us);
  w.u32(live_n);
  w.bytes(data);
  return b;
}

std::vector<uint8_t> event_body(const SpecEvent& x) {
  std::vector<uint8_t> b;
  Writer w(b);
  w.u32(x.ds_epoch);
  w.u32(x.n);
  w.u8(x.kind);
  w.u8(x.aid);
  w.u8(x.reason);
  w.u8(0);
  w.u32(x.arg);
  return b;
}

bool parse_uplink(const uint8_t* payload, size_t n, std::vector<Up>* out) {
  Reader r(payload, n);
  while (r.remaining() > 0) {
    const uint8_t t = r.u8();
    const Lane lane = lane_of(t);
    if (lane == Lane::Invalid) return false;
    const size_t len = r.u16();
    std::optional<uint32_t> rseq;
    if (lane == Lane::R) rseq = r.u32();
    if (!r.ok) return false;
    if (3 + (rseq ? 4 : 0) + len > MAX_RECORD) return false;
    const uint8_t* body = nullptr;
    if (!r.take(len, &body)) return false;
    Up u;
    u.rseq = rseq;
    if (t == srt::SPEC_REQ) {
      u.k = Up::K::Req;
      if (!decode_req(body, len, &u.req)) return false;
    } else if (t == srt::REJOIN_READY) {
      if (len != 12) return false;
      Reader q(body, len);
      u.k = Up::K::RejoinReady;
      u.ds_epoch = q.u32();
      u.n = q.u32();
      if (q.u32() != 0) return false;
    } else if (t == srt::TAKE_READY) {   // 3.5 BOT-2 (spect_wire.rs TakeReady::decode_body, BOT-1)
      if (len != 12) return false;
      Reader q(body, len);
      u.k = Up::K::TakeReady;
      u.ds_epoch = q.u32();
      u.n = q.u32();
      u.com_mask = q.u8();
      u.free_mask = q.u8();   // 3.5 GEC-1: the empty seats (0 = BOT-1's record)
      if (q.u16() != 0 || !q.ok) return false;
      if (u.com_mask & 1) return false;
      if ((u.free_mask & 1) || (u.free_mask & u.com_mask)) return false;
    } else if (t == srt::REJOIN_KEYS) {
      Reader q(body, len);
      u.k = Up::K::RejoinKeys;
      u.ds_epoch = q.u32();
      u.n = q.u32();
      const size_t count = q.u8();
      if (!q.ok || q.u8() != 0 || q.u16() != 0 || !q.ok) return false;
      if (count < 1 || count > REJOIN_KEYS_MAX) return false;
      if (uint64_t(u.n) + count > UINT32_MAX) return false;
      for (size_t i = 0; i < count; ++i) u.keys.push_back(q.u16());
      if (!q.ok || q.remaining() != 0) return false;
    } else if (t == seed::SPEC_SEED) {   // 3.6 DURUM-LANSRV (spect_wire.rs Up::Seed): strict, read only from a seed role
      u.k = Up::K::Seed;
      if (!seed::SeedRec::decode_body(body, len, &u.seed)) return false;
    } else if (t == rt::NOP || t == rt::BYE || t == rt::SACK_EXT || t == rt::ECHO || t == rt::PATH_RESPONSE) {
      Record rec;
      if (decode_body(t, body, len, &rec) != WireError::None) return false;
      if (std::holds_alternative<Nop>(rec)) {
        u.k = Up::K::Nop;
      } else if (std::holds_alternative<Bye>(rec)) {
        u.k = Up::K::Bye;
      } else if (std::holds_alternative<SackExt>(rec)) {
        u.k = Up::K::SackExt;
      } else if (const Echo* e = std::get_if<Echo>(&rec)) {
        u.k = Up::K::Echo;
        u.echo = *e;
      } else if (const PathResponse* p = std::get_if<PathResponse>(&rec)) {
        u.k = Up::K::PathResponse;
        u.path = p->data;
      } else {
        return false;
      }
    } else {
      return false;
    }
    out->push_back(std::move(u));
  }
  return r.ok;
}

std::vector<std::pair<uint8_t, std::pair<const uint8_t*, size_t>>> subpackets(const std::vector<uint8_t>& f) {
  std::vector<std::pair<uint8_t, std::pair<const uint8_t*, size_t>>> out;
  if (f.size() < 2) return out;
  auto le16 = [](const uint8_t* b, size_t i) { return uint16_t(b[i] | (b[i + 1] << 8)); };
  const uint16_t wmh = le16(f.data(), 0);
  const uint8_t* d = f.data() + 2;
  const size_t dlen = f.size() - 2;
  long long rest = static_cast<long long>(dlen);
  size_t pos = 0;
  bool first = true;
  while (rest > 0) {
    uint16_t hdr;
    if (first) {
      first = false;
      hdr = wmh;
    } else {
      if (pos + 2 > dlen) break;
      hdr = le16(d, pos);
      pos += 2;
      rest -= 2;
    }
    size_t len = size_t(hdr & 0xFF) << 1;
    if (len == 0) len = 512;
    const bool dstf = (hdr & 0x1000) != 0, seqf = (hdr & 0x800) != 0;
    const size_t plen = len + (seqf ? 2 : 0) + (dstf ? 2 : 0);
    rest -= static_cast<long long>(plen);
    if (rest < 0 || pos + len > dlen) break;
    out.push_back({static_cast<uint8_t>((hdr >> 8) & 0xF), {d + pos, len}});
    pos += plen;
  }
  return out;
}

std::optional<std::vector<uint8_t>> find_setup_block(const std::vector<uint8_t>& f) {
  for (const auto& [port, body] : subpackets(f)) {
    const uint8_t* b = body.first;
    const size_t n = body.second;
    if (port == 14 && n >= 8 + SETUP_BYTES) {
      const uint16_t ty = uint16_t(b[0] | (b[1] << 8));
      const uint16_t fl = uint16_t(b[2] | (b[3] << 8));
      const uint32_t total = uint32_t(b[4]) | (uint32_t(b[5]) << 8) | (uint32_t(b[6]) << 16) | (uint32_t(b[7]) << 24);
      if (ty == 1 && (fl & 3) == 3 && total == SETUP_BYTES) return std::vector<uint8_t>(b + 8, b + 8 + SETUP_BYTES);
    }
  }
  return std::nullopt;
}

std::optional<std::pair<size_t, std::array<uint8_t, 6>>> find_mb_piece(const std::vector<uint8_t>& f) {
  for (const auto& [port, body] : subpackets(f)) {
    const uint8_t* b = body.first;
    if (port == 1 && body.second >= 8 && b[0] == 7 && b[1] < 5) {
      std::array<uint8_t, 6> p{};
      std::memcpy(p.data(), b + 2, 6);
      return std::make_pair(size_t(b[1]), p);
    }
  }
  return std::nullopt;
}

std::string rejoin_json(const Rejoin& r) {
  auto opt = [](const std::optional<uint64_t>& v) { return v ? std::to_string(*v) : std::string("null"); };
  return "{\"aid\":" + std::to_string(unsigned(r.aid)) + ",\"owner\":" + std::to_string(r.owner) + ",\"from\":" +
         std::to_string(r.from) + ",\"rx\":" + std::to_string(r.rx) + ",\"late\":" + std::to_string(r.late) +
         ",\"refused\":" + std::to_string(r.refused) + ",\"records\":" + std::to_string(r.records) +
         ",\"records_keys\":" + std::to_string(r.records_keys) + ",\"first_keys_n\":" + opt(r.first_keys_n) +
         ",\"last_n\":" + opt(r.last_n) + (r.missing ? ",\"missing\":" + std::to_string(r.missing) : std::string()) +
         (r.repeated ? ",\"repeated\":" + std::to_string(r.repeated) : std::string()) +   // 3.6 A-YERINE-GEC
         (r.takeover ? ",\"takeover\":true" : "") + (r.done ? ",\"done\":true" : "") +
         (r.touch_rx ? ",\"touch_rx\":" + std::to_string(r.touch_rx) : std::string()) +   // 3.7 M-DONUS (RJ-TOUCH)
         (r.records_touch ? ",\"records_touch\":" + std::to_string(r.records_touch) : std::string()) + "}";
}

std::vector<std::pair<std::string, uint64_t>> SpectCounters::fields() const {
  std::vector<std::pair<std::string, uint64_t>> f = {
      {"hello_rx", hello_rx}, {"hello_ok", hello_ok}, {"hello_unknown_ticket", hello_unknown_ticket},
      {"hello_flag_mismatch", hello_flag_mismatch}, {"hello_rate_limited", hello_rate_limited},
      {"hello_bad_tag", hello_bad_tag}, {"hello_stale", hello_stale}, {"hello_retransmit", hello_retransmit},
      {"hello_no_build", hello_no_build}, {"reject_version", reject_version}, {"reject_room_closed", reject_room_closed},
      {"reject_build", reject_build}, {"reject_full", reject_full}, {"tickets_added", tickets_added},
      {"tickets_refused", tickets_refused}, {"rx_dgrams", rx_dgrams}, {"tx_dgrams", tx_dgrams}, {"tx_bytes", tx_bytes},
      {"drop_left", drop_left}, {"drop_timeout", drop_timeout}, {"drop_protocol", drop_protocol},
      {"drop_queue_cap", drop_queue_cap}, {"drop_replaced", drop_replaced}, {"drop_room_closed", drop_room_closed},
      {"drop_removed", drop_removed}, {"requests", requests}, {"opens_sent", opens_sent}, {"resumes", resumes},
      {"no_history", no_history}, {"sets_records", sets_records}, {"catchup_records", catchup_records},
      {"live_records", live_records}, {"record_bytes", record_bytes}, {"sessions_captured", sessions_captured},
      {"batches", batches}, {"setups", setups}, {"assocs", assocs}, {"events", events},
      {"chunks_pruned", chunks_pruned}, {"pending_lost", pending_lost}, {"path_validated", path_validated}};
  // REJOIN-1's counters only when not zero (serde skip_serializing_if = "is_zero")
  const std::pair<const char*, uint64_t> rj[] = {{"rejoin_tickets", rejoin_tickets}, {"rejoin_ready", rejoin_ready},
                                                 {"rejoin_live", rejoin_live},       {"rejoin_refused", rejoin_refused},
                                                 {"rejoin_keys_rx", rejoin_keys_rx}, {"rejoin_keys_taken", rejoin_keys_taken},
                                                 {"rejoin_stops", rejoin_stops},
                                                 // 3.5 BOT-2 (BOT-1): the takeover's counters, the same rule
                                                 {"take_tickets", take_tickets},     {"take_ready", take_ready},
                                                 {"take_live", take_live},           {"take_refused", take_refused},
                                                 {"take_done", take_done},
                                                 // 3.7 P-YEREL-LANSRV (relay_b5.rs): the recording's counters, the same rule
                                                 {"b5_captures", b5_captures},       {"b5_incomplete", b5_incomplete},
                                                 {"b5_dropped", b5_dropped}};
  for (const auto& [k, v] : rj)
    if (v != 0) f.emplace_back(k, v);
  return f;
}

AssocTable BssTab::table(uint32_t bss, uint8_t kind) const {
  AssocTable t;
  t.entries[0].first = parent_mac;
  for (size_t a = 1; a < 8; ++a) {
    if ((mask & (1u << a)) == 0) continue;
    t.entries[a].first = macs[a];
    if (kind == table_kind::MATCH) {
      std::memcpy(t.entries[a].second.data(), ssid[a].data(), SSID_LEN);
    } else if (mb_pieces[a] == 0x1F) {
      t.entries[a].second = mb[a];
    }
  }
  t.bss_epoch = bss;
  t.aid_mask = static_cast<uint8_t>(mask | 1);
  t.kind = kind;
  return t;
}

size_t Item::bytes() const {
  size_t b = 0;
  switch (k) {
    case K::Batch:
    case K::Setup:
      b = data.size();
      break;
    case K::Assoc:
      b = assoc.tables.size() * ASSOC_TABLE_BYTES;
      break;
    case K::Event:
      b = 16;
      break;
  }
  return ITEM_OVERHEAD + b;
}

size_t SessStore::push_item(Item it, SpectCounters& c) {
  bytes += it.bytes();
  switch (it.k) {
    case Item::K::Batch:
      ++c.batches;
      break;
    case Item::K::Setup:
      ++c.setups;
      break;
    case Item::K::Assoc:
      ++c.assocs;
      break;
    case Item::K::Event:
      ++c.events;
      break;
  }
  items.push_back(std::move(it));
  return items.size() - 1 + base;
}

size_t SessStore::close_batch(SpectCounters& c) {
  if (!batch) return 0;
  const OpenBatch b = *batch;
  batch.reset();
  std::vector<uint8_t> data = enc.take_batch();
  if (data.empty()) return 0;
  uint8_t flags = 0;
  if (b.chunk_start) flags |= sets_flags::CHUNK_START;
  if ((b.first_n % CHUNK_SETS + b.count) % CHUNK_SETS == 0) flags |= sets_flags::CHUNK_END;
  const size_t before = bytes;
  Item it;
  it.k = Item::K::Batch;
  it.first_n = b.first_n;
  it.count = b.count;
  it.flags = flags;
  it.t_us = b.t_us;
  it.data = std::move(data);
  push_item(std::move(it), c);
  return bytes - before;
}

size_t SessStore::add_set(uint32_t n, uint16_t bitmap, const std::vector<uint8_t>& data, uint64_t t, SpectCounters& c) {
  newest = n;
  if (broken || closed) return 0;
  size_t added = 0;
  const uint32_t ch = n / CHUNK_SETS;
  // a gap or another chunk ends the open batch first
  if (batch && (batch->last_n + 1 != n || chunk != ch)) added += close_batch(c);
  if (chunk != ch) {
    enc.reset();
    chunk = ch;
    fresh_chunk = n % CHUNK_SETS == 0;
  }
  if (!batch) {
    const bool cs = fresh_chunk;
    fresh_chunk = false;
    OpenBatch b;
    b.first_n = n;
    b.last_n = n;
    b.count = 0;
    b.t_us = sat_sub(t, open_us);
    b.started_us = t;
    b.chunk_start = cs;
    batch = b;
  }
  enc.push(open.ds_epoch, n, bitmap, open.data_len, data);
  if (enc.failed()) {
    // SEY-6: a set the codec cannot carry (never from the capture, whose sets pass ds_slots_ok): drop the open
    // batch, stop here
    broken = true;
    batch.reset();
    enc.take_batch();
    return added;
  }
  if (batch) {
    ++batch->count;
    batch->last_n = n;
  }
  if (n % CHUNK_SETS == CHUNK_SETS - 1) {
    added += close_batch(c);
    chunk.reset();
  } else if (enc.open_len() >= BATCH_SOFT_MAX) {
    added += close_batch(c);
  }
  return added;
}

size_t SessStore::prune_front() {
  const size_t before = bytes;
  while (!items.empty()) {
    Item it = std::move(items.front());
    items.pop_front();
    bytes -= it.bytes();
    ++base;
    if (it.k == Item::K::Batch && (it.flags & sets_flags::CHUNK_END)) break;
  }
  return before - bytes;
}

std::optional<size_t> SessStore::chunk_index(uint32_t c) const {
  for (size_t i = 0; i < items.size(); ++i) {
    const Item& it = items[i];
    if (it.k == Item::K::Batch && it.first_n == c * CHUNK_SETS && (it.flags & sets_flags::CHUNK_START)) return i + base;
  }
  return std::nullopt;
}

const SessStore* SpectRoom::store(uint32_t serial) const {
  for (const auto& s : sessions)
    if (s.serial == serial) return &s;
  return nullptr;
}
SessStore* SpectRoom::store_mut(uint32_t serial) {
  for (auto& s : sessions)
    if (s.serial == serial) return &s;
  return nullptr;
}
SessStore* SpectRoom::open_store_mut() { return open ? store_mut(*open) : nullptr; }

std::vector<AssocTable> SpectRoom::assoc_tables(uint32_t b) const {
  auto it = bss.find(b);
  if (it == bss.end()) return {BssTab().table(b, table_kind::MATCH)};
  std::vector<AssocTable> v{it->second.table(b, table_kind::MATCH)};
  // table 1 = the newest older BSS of the same parent session (the Download Play lobby) when known
  for (auto r = std::make_reverse_iterator(it); r != bss.rend(); ++r) {
    if (r->second.psid == it->second.psid) {
      v.push_back(r->second.table(r->first, table_kind::LOBBY));
      break;
    }
  }
  return v;
}

BssTab& SpectRoom::tab_mut(uint32_t b, std::optional<uint64_t> psid) {
  auto it = bss.find(b);
  const bool fresh = it == bss.end() || it->second.psid != psid;
  if (fresh) {
    BssTab t;
    t.psid = psid;
    bss[b] = t;
    while (bss.size() > BSS_KEEP) {
      const uint32_t k = bss.begin()->first;
      if (k == b) break;
      bss.erase(bss.begin());
    }
  }
  return bss[b];
}

size_t RelaySpect::bound_in_room(std::optional<uint32_t> room) const {
  size_t c = 0;
  for (const auto& [id, s] : sessions)
    if ((!room || s.room == *room) && s.state.k != SState::K::Closing) ++c;
  return c;
}

}  // namespace spect

// ------------------------------------------------------------------ public API

void Relay::spect_seed(uint64_t seed) {
  if (spect_) spect_->rand = Rng(seed ^ 0x5E150005ull);
}

void Relay::spect_fill_rand(uint8_t* b, size_t n) {
  if (spect_->rand) {
    spect_->rand->fill(b, n);
  } else if (!os_random(b, n)) {
    Rng r(static_cast<uint64_t>(last_now_) ^ 0x5E150005ull ^ reinterpret_cast<uintptr_t>(this));
    r.fill(b, n);
  }
}

bool Relay::spect_has(uint64_t sid) const { return spect_ && spect_->sessions.count(sid); }

const SpectCounters* Relay::spect_counters() const { return spect_ ? &spect_->counters : nullptr; }

size_t Relay::spect_session_count() const { return spect_ ? spect_->sessions.size() : 0; }

size_t Relay::spect_store_bytes(std::optional<uint32_t> room) const {
  if (!spect_) return 0;
  if (!room) return spect_->store_bytes;
  auto it = spect_->rooms.find(*room);
  return it == spect_->rooms.end() ? 0 : it->second.bytes;
}

bool Relay::set_spect(uint32_t room, const std::array<uint8_t, 8>& watch8, uint8_t engine) {
  // REJOIN-LAN: a LAN relay is watchable-for-returns only: it needs `--rejoin on` (the lobby adds no plain spectator)
  if (!cfg.spectate || !spect_ || !(cfg.mode == mode::DEDICATED || cfg.rejoin) || !host_engine_valid(engine)) return false;
  if (!rooms_.count(room)) return false;
  SpectRoom& r = spect_->rooms[room];
  r.watch8 = watch8;
  r.sim8.reset();   // 3.7 P-YEREL-LANSRV (REPLAY-SIMID): a match whose parent sends no sim8 is keyed by watch8 only
  r.host_engine = engine;
  return true;
}

bool Relay::add_rejoiner_at(uint64_t now, uint32_t room, uint8_t sp, const Ticket& ticket, uint8_t aid) {
  // 3.5 BOT-2 (BOT-1): TAKE_AID = a newcomer's ticket (`--takeover on` only); its TAKE_READY gets it a seat
  const bool take = aid == TAKE_AID && cfg.takeover;
  if (!cfg.rejoin || !cfg.spectate || !spect_ || (aid > MAX_AID && !take)) return false;
  if (take) ++spect_->counters.take_tickets;
  // relay_spect.rs add_spectator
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
  t.rejoin = aid;
  spect_->tickets[ticket.id] = std::move(t);
  ++spect_->counters.tickets_added;
  ++spect_->counters.rejoin_tickets;
  return true;
}

void Relay::remove_spectator_at(uint64_t now, uint32_t room, uint8_t sp) {
  if (!spect_) return;
  seed_forget(room, sp);   // 3.6 DURUM-LANSRV: its newcomer / uploader state goes with the ticket
  if (sp >= SPECT_PER_ROOM) return;
  auto rit = spect_->rooms.find(room);
  if (rit == spect_->rooms.end() || !rit->second.slots[sp]) return;
  const std::array<uint8_t, 16> id = *rit->second.slots[sp];
  rit->second.slots[sp].reset();
  auto t = spect_->tickets.find(id);
  if (t == spect_->tickets.end()) return;
  const std::optional<uint64_t> live = t->second.live;
  spect_->tickets.erase(t);
  if (live) spect_drop(now, *live, SDrop::Removed);
}

// ------------------------------------------------------------------ capture hooks

std::unique_ptr<Relay::SpectPending> Relay::spect_pending_for(uint32_t room) const {
  if (!cfg.spectate || !spect_ || !spect_->rooms.count(room)) return nullptr;
  return std::make_unique<SpectPending>();
}

void Relay::spect_ds_open(uint64_t now, uint32_t room_id, const DsOpen& d, uint16_t bitmap, uint32_t l) {
  if (!cfg.spectate || !spect_) return;
  uint32_t bss = 0;
  if (auto rr = rooms_.find(room_id); rr != rooms_.end()) bss = rr->second.bss_epoch;
  auto it = spect_->rooms.find(room_id);
  if (it == spect_->rooms.end()) return;
  SpectRoom& r = it->second;
  const uint32_t serial = r.next_serial++;
  SessStore st;
  st.serial = serial;
  st.open.ds_epoch = d.ds_epoch;
  st.open.bss_epoch = bss;
  st.open.port = d.port;
  st.open.l = static_cast<uint8_t>(std::clamp<uint32_t>(l, 1, 16));
  st.open.aid_bitmap = bitmap;
  st.open.data_len = d.data_len;
  st.open.ds_flags = d.flags & ds_open_flags::KNOWN;
  st.open.host_engine = r.host_engine;
  st.open.spec_flags = 0;
  st.open.codec = splr::Splr1::CODEC_ID;
  st.open_us = now;
  SpecAssoc a;
  a.ds_epoch = d.ds_epoch;
  a.tables = r.assoc_tables(bss);
  Item ai;
  ai.k = Item::K::Assoc;
  ai.assoc = a;
  const size_t i = st.push_item(std::move(ai), spect_->counters);
  st.assocs.emplace_back(i, a);
  if (r.pending_setup) {
    std::vector<uint8_t> block = std::move(*r.pending_setup);
    r.pending_setup.reset();
    Item si;
    si.k = Item::K::Setup;
    si.at_n = 0;
    si.data = block;
    const size_t j = st.push_item(std::move(si), spect_->counters);
    st.setups.emplace_back(j, 0, std::move(block));
  }
  ++spect_->counters.sessions_captured;
  const size_t b = st.bytes;
  r.sessions.push_back(std::move(st));
  r.open = serial;
  r.bytes += b;
  spect_->store_bytes += b;
  spect_drain(room_id);
}

void Relay::spect_drain(uint32_t room_id) {
  if (!spect_) return;
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end() || !rit->second.ds) return;
  RoomDs& ds = *rit->second.ds;
  if (!ds.spect) return;
  SpectPending& p = *ds.spect;
  if (p.sets.empty() && p.lost == 0) return;
  auto sets = std::move(p.sets);
  p.sets.clear();
  const uint64_t lost = p.lost;
  p.lost = 0;
  const uint32_t epoch = ds.epoch;
  // REJOIN-1: a returning station streams this room: every drain closes the batch (one set per SPEC_SETS live)
  bool per_set = false;
  for (const auto& [id, s] : spect_->sessions)
    if (s.room == room_id && s.rejoin) per_set = true;
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end()) return;
  SpectRoom& r = sr->second;
  SessStore* st = r.open_store_mut();
  if (!st || st->open.ds_epoch != epoch) return;
  if (lost > 0) {
    st->broken = true;
    spect_->counters.pending_lost += lost;
  }
  size_t added = 0;
  for (auto& [n, bm, data, t] : sets) added += st->add_set(n, bm, data, t, spect_->counters);
  if (per_set) added += st->close_batch(spect_->counters);
  r.bytes += added;
  spect_->store_bytes += added;
  if (added > 0) spect_bound(room_id);
}

void Relay::spect_cut(uint32_t room_id) {
  spect_drain(room_id);
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end()) return;
  SessStore* st = sr->second.open_store_mut();
  if (!st) return;
  const size_t b = st->close_batch(spect_->counters);
  sr->second.bytes += b;
  spect_->store_bytes += b;
}

void Relay::spect_push(uint32_t room_id, Item it) {
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end()) return;
  SpectRoom& r = sr->second;
  SessStore* st = r.open_store_mut();
  if (!st) return;
  if (it.k == Item::K::Event) {
    if (st->events >= EVENTS_MAX) return;
    ++st->events;
  }
  const size_t before = st->bytes;
  const Item copy = it;
  const size_t i = st->push_item(std::move(it), spect_->counters);
  if (copy.k == Item::K::Setup) {
    st->setups.emplace_back(i, copy.at_n, copy.data);
  } else if (copy.k == Item::K::Assoc) {
    st->assocs.emplace_back(i, copy.assoc);
    if (st->assocs.size() > ASSOCS_MAX) st->assocs.erase(st->assocs.begin() + 1);
  }
  const size_t add = st->bytes - before;
  r.bytes += add;
  spect_->store_bytes += add;
}

void Relay::spect_event(uint32_t room_id, uint8_t kind, uint8_t aid, uint8_t reason, uint32_t arg,
                        std::optional<uint64_t> n) {
  if (!cfg.spectate || !spect_) return;
  spect_cut(room_id);
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end()) return;
  SessStore* st = sr->second.open_store_mut();
  if (!st) return;
  Item it;
  it.k = Item::K::Event;
  it.event.ds_epoch = st->open.ds_epoch;
  it.event.n = n ? static_cast<uint32_t>(*n) : st->live_n();
  it.event.kind = kind;
  it.event.aid = aid;
  it.event.reason = reason;
  it.event.arg = arg;
  spect_push(room_id, std::move(it));
}

void Relay::spect_ds_close(uint32_t room_id, uint8_t reason) {
  if (!cfg.spectate || !spect_) return;
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end() || !rit->second.ds) return;
  spect_event(room_id, ev::CLOSE, ev::NO_AID, reason, 0, std::nullopt);
  seed_room_end(room_id, seed::status::MATCH_END);   // 3.6 DURUM-LANSRV (relay_spect.rs DURUM-ROLE)
  b5_session_end(room_id);   // 3.7 P-YEREL-LANSRV: the closed session to the replay writer (`--replays on` only)
  auto sr = spect_->rooms.find(room_id);
  if (sr != spect_->rooms.end()) {
    if (SessStore* st = sr->second.open_store_mut()) st->closed = true;
    sr->second.open.reset();
  }
  spect_gc(room_id);
}

void Relay::spect_statue(uint32_t room_id, uint8_t kind, uint8_t aid, const std::vector<ComposedSet>& sets) {
  if (cfg.spectate) {
    spect_event(room_id, kind, aid, 0, 0, sets.empty() ? std::nullopt : std::optional<uint64_t>(sets.front().n));
    if (kind == ev::HOST_STATUE) seed_room_end(room_id, seed::status::HOST_GONE);   // 3.6 DURUM-LANSRV: host migration
  }
}

void Relay::spect_join(uint32_t room_id, uint8_t aid, uint64_t k) {
  if (cfg.spectate) spect_event(room_id, ev::JOIN, aid, 0, static_cast<uint32_t>(std::min<uint64_t>(k, UINT32_MAX)), std::nullopt);
}

void Relay::spect_child_left(uint32_t room_id, uint8_t slot, uint8_t origin) {
  if (!cfg.spectate) return;
  auto rit = rooms_.find(room_id);
  if (rit != rooms_.end() && slot < 8 && rit->second.slot_aid[slot]) spect_aid_left(room_id, *rit->second.slot_aid[slot], origin);
}

void Relay::spect_aid_left(uint32_t room_id, uint8_t aid, uint8_t origin) {
  if (!cfg.spectate || aid < 1 || aid > MAX_AID) return;
  auto rit = rooms_.find(room_id);
  const bool member = rit != rooms_.end() && rit->second.ds && rit->second.ds->seq->member_kj(aid).has_value();
  if (member) spect_event(room_id, ev::LEFT, aid, std::min<uint8_t>(origin, disassoc_origin::RELAY_RESET), 0, std::nullopt);
}

void Relay::spect_parent_lost(uint32_t room_id) {
  auto rit = rooms_.find(room_id);
  if (cfg.spectate && rit != rooms_.end() && rit->second.ds) {
    spect_event(room_id, ev::PARENT_LOST, 0, 0, 0, std::nullopt);
    seed_room_end(room_id, seed::status::HOST_GONE);   // 3.6 DURUM-LANSRV
  }
}

void Relay::spect_parent_started(uint32_t room_id, uint32_t bss, const std::array<uint8_t, 6>& mac) {
  if (!cfg.spectate || !spect_) return;
  std::optional<uint64_t> psid;
  if (auto rit = rooms_.find(room_id); rit != rooms_.end()) psid = rit->second.parent_sid();
  auto sr = spect_->rooms.find(room_id);
  if (sr != spect_->rooms.end()) sr->second.tab_mut(bss, psid).parent_mac = mac;
}

void Relay::spect_assoc(uint32_t room_id, uint32_t bss, uint8_t aid, const std::array<uint8_t, 6>& mac,
                        const std::array<uint8_t, SSID_LEN>& ssid) {
  if (!cfg.spectate || !spect_ || aid < 1 || aid > MAX_AID) return;
  std::optional<uint64_t> psid;
  if (auto rit = rooms_.find(room_id); rit != rooms_.end()) psid = rit->second.parent_sid();
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end()) return;
  SpectRoom& r = sr->second;
  BssTab& t = r.tab_mut(bss, psid);
  t.mask = static_cast<uint8_t>(t.mask | (1u << aid));
  t.macs[aid] = mac;
  t.ssid[aid] = ssid;
  // a later association in the open session's BSS: the table again
  SessStore* st = r.open_store_mut();
  if (!st) return;
  const uint32_t epoch = st->open.ds_epoch, open_bss = st->open.bss_epoch;
  std::optional<std::vector<AssocTable>> last;
  if (!st->assocs.empty()) last = st->assocs.back().second.tables;
  if (open_bss != bss) return;
  std::vector<AssocTable> tables = r.assoc_tables(bss);
  if (last && *last == tables) return;
  spect_cut(room_id);
  uint32_t at_n = 0;
  if (auto s2 = spect_->rooms.find(room_id); s2 != spect_->rooms.end())
    if (SessStore* o = s2->second.open_store_mut()) at_n = o->live_n();
  Item it;
  it.k = Item::K::Assoc;
  it.assoc.ds_epoch = epoch;
  it.assoc.at_n = at_n;
  it.assoc.tables = std::move(tables);
  spect_push(room_id, std::move(it));
}

void Relay::spect_reply(uint32_t room_id, uint32_t bss, uint8_t aid, const std::vector<Packet>& pkts) {
  if (!cfg.spectate || !spect_ || aid < 1 || aid > MAX_AID) return;
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end()) return;
  for (const Packet& p : pkts) {
    if (auto piece = find_mb_piece(p.data)) {
      auto t = sr->second.bss.find(bss);
      if (t == sr->second.bss.end()) return;
      std::memcpy(t->second.mb[aid].data() + 6 * piece->first, piece->second.data(), 6);
      t->second.mb_pieces[aid] = static_cast<uint8_t>(t->second.mb_pieces[aid] | (1u << piece->first));
    }
  }
}

void Relay::spect_round(uint32_t room_id, const WmRound& r) {
  if (!cfg.spectate || !spect_ || !spect_->rooms.count(room_id)) return;
  for (const Packet& p : r.pkts) {
    auto block = find_setup_block(p.data);
    if (!block) continue;
    auto sr = spect_->rooms.find(room_id);
    if (sr == spect_->rooms.end()) return;
    SessStore* st = sr->second.open_store_mut();
    if (st) {
      if (!st->setups.empty() && std::get<2>(st->setups.back()) == *block) continue;
      if (st->setups.size() >= SETUPS_MAX) continue;
      const uint32_t n = st->live_n();
      spect_cut(room_id);
      Item it;
      it.k = Item::K::Setup;
      it.at_n = n;
      it.data = std::move(*block);
      spect_push(room_id, std::move(it));
    } else {
      sr->second.pending_setup = std::move(*block);
    }
  }
}

void Relay::spect_close_room(uint64_t now, uint32_t room_id) {
  if (!cfg.spectate || !spect_) return;
  b5_room_closing(room_id);   // 3.7 P-YEREL-LANSRV: a session still open when the room closes (`--replays on` only)
  seed_close_room(room_id);   // 3.6 DURUM-LANSRV
  uint32_t newest = 0;
  if (auto sr = spect_->rooms.find(room_id); sr != spect_->rooms.end() && !sr->second.sessions.empty())
    newest = sr->second.sessions.back().live_n();
  SpecEvent e;
  e.ds_epoch = 0;
  e.n = newest;
  e.kind = ev::ROOM_END;
  e.aid = ev::NO_AID;
  const std::vector<uint8_t> body = event_body(e);
  for (auto& [sid, s] : spect_->sessions) {
    if (s.room != room_id) continue;
    s.backlog.clear();
    s.backlog_bytes = 0;
    s.backlog.emplace_back(srt::SPEC_EVENT, body);
    s.backlog_bytes += body.size();
    s.state.k = SState::K::Closing;
    s.state.until = now + CLOSING_US;
  }
  if (auto sr = spect_->rooms.find(room_id); sr != spect_->rooms.end()) {
    spect_->store_bytes -= sr->second.bytes;
    for (const auto& id : sr->second.slots)
      if (id) spect_->tickets.erase(*id);
    spect_->rooms.erase(sr);
  }
  for (auto it = spect_->tickets.begin(); it != spect_->tickets.end();)
    it = it->second.room == room_id ? spect_->tickets.erase(it) : std::next(it);
}

void Relay::spect_bound(uint32_t room_id) {
  for (;;) {
    std::optional<uint32_t> target;
    auto sr = spect_->rooms.find(room_id);
    if (sr != spect_->rooms.end() && sr->second.bytes > spect_->room_max) {
      target = room_id;
    } else if (spect_->store_bytes > spect_->relay_max) {
      // the largest room (the lowest id on a tie: max_by_key keeps the last maximum of (bytes, Reverse(id)))
      size_t best = 0;
      for (const auto& [id, r] : spect_->rooms) {
        if (!target || r.bytes > best) {
          target = id;
          best = r.bytes;
        }
      }
    }
    if (!target || !spect_prune(*target)) break;
  }
}

bool Relay::spect_prune(uint32_t room_id) {
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end()) return false;
  SessStore* st = nullptr;
  for (auto& s : sr->second.sessions)
    if (!s.items.empty()) {
      st = &s;
      break;
    }
  if (!st) return false;
  const size_t freed = st->prune_front();
  if (freed == 0) return false;
  ++spect_->counters.chunks_pruned;
  sr->second.bytes -= freed;
  spect_->store_bytes -= freed;
  return true;
}

void Relay::spect_gc(uint32_t room_id) {
  std::vector<uint32_t> streamed;
  for (const auto& [id, s] : spect_->sessions)
    if (s.room == room_id && s.state.k == SState::K::Stream) streamed.push_back(s.state.serial);
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end()) return;
  size_t freed = 0;
  auto& ss = sr->second.sessions;
  for (auto it = ss.begin(); it != ss.end();) {
    const bool keep = !it->closed || std::find(streamed.begin(), streamed.end(), it->serial) != streamed.end();
    if (!keep) {
      freed += it->bytes;
      it = ss.erase(it);
    } else {
      ++it;
    }
  }
  sr->second.bytes -= freed;
  spect_->store_bytes -= freed;
}

// ------------------------------------------------------------------ HELLO

bool Relay::spect_hello(uint64_t now, const Addr& src, const Header& h, uint8_t* data, size_t n) {
  // SEC-3 (B2W/3): only proto, flags and the ticket id are clear; the rest is read after the tag verified
  uint16_t hflags = 0;
  TicketId tid{};
  if (!wmnet::hello_clear(data, n, &hflags, &tid) || hflags != HELLO_FLAG_SPECTATOR) return false;
  SpectCounters& c = spect_->counters;
  ++c.hello_rx;
  auto tit = spect_->tickets.find(tid);
  if (tit == spect_->tickets.end()) {
    if (tickets_.count(tid)) {
      ++c.hello_flag_mismatch;
    } else {
      ++c.hello_unknown_ticket;
    }
    return true;
  }
  if (!spect_->hello_ip.allow(now, src.ip)) {
    ++c.hello_rate_limited;
    return true;
  }
  // K11 (SEC-5 / SEC1-15): peek the failed-tag budget (a copy: a HELLO that verifies costs nothing), for every
  // source; it is charged below only when the tag check FAILS
  {
    auto peek = tit->second.fail_bucket;
    if (!bucket_take(&peek, now, cfg.hello_fail_burst, cfg.hello_fail_per_s)) {
      ++c.hello_rate_limited;
      return true;
    }
  }
  const Ticket ticket = tit->second.ticket;
  const uint32_t room_id = tit->second.room;
  const uint8_t sp = tit->second.spect;
  const std::optional<uint64_t> live = tit->second.live;
  const std::optional<uint8_t> rejoin = tit->second.rejoin;
  const uint64_t sid = h.session_id;
  const SessionKeys keys = ticket.session_keys(sid);
  uint8_t plain[HELLO_LEN];
  std::memcpy(plain, data, n);  // n == HELLO_LEN (Header::decode)
  if (!wmnet::open_datagram(keys.c2s, plain, n)) {
    ++c.hello_bad_tag;
    bucket_take(&tit->second.fail_bucket, now, cfg.hello_fail_burst, cfg.hello_fail_per_s);
    return true;
  }
  SpectHello hello;
  if (!decode_spect_hello(plain + HEADER_LEN, n - HEADER_LEN - TAG_LEN, &hello)) {
    ++counters.malformed;  // authentic but malformed (Rust: the same counter)
    return true;
  }
  // authenticated: now the verified-HELLO bucket
  if (!bucket_take(&tit->second.bucket, now, cfg.hello_burst, cfg.hello_per_s)) {
    ++c.hello_rate_limited;
    return true;
  }
  const uint32_t t_drop_ms = static_cast<uint32_t>(cfg.t_drop_us / 1000);
  // retransmission for the live session: WELCOME again
  if (live && *live == sid) {
    auto sit = spect_->sessions.find(sid);
    if (sit == spect_->sessions.end()) return true;
    SpectSession& s = sit->second;
    if (s.link->precheck(h.seq)) {
      RecvInfo info;
      if (s.link->receive(now, h, data, n, &info) == RecvError::None && (src == s.addr || info.newest)) {
        spect_note_source(sid, src, info.newest, n);
        ++c.hello_retransmit;
        auto s2 = spect_->sessions.find(sid);
        if (s2 != spect_->sessions.end()) {
          Welcome w = spect_welcome(sp, t_drop_ms);
          w.server_flags |= seed_welcome_flags(tid);   // 3.6 DURUM-LANSRV
          s2->second.items.push_back(control(Record(w)));
        }
      }
    }
    return true;
  }
  if (std::find(tit->second.retired.begin(), tit->second.retired.end(), sid) != tit->second.retired.end() ||
      hello.client_time_ms <= tit->second.last_hello_ms) {
    ++c.hello_stale;
    return true;
  }
  // K11 (SEC1-12): a time far ahead of the relay's clock (dedicated servers only: hello_future_ms is 0 on LAN)
  if (cfg.hello_future_ms > 0 && hello.client_time_ms > wall_ms() + cfg.hello_future_ms) {
    ++c.hello_stale;
    send_reject(now, src, ticket, sid, reject_reason::STALE_HELLO);
    return true;
  }
  if (sessions_.count(sid) || spect_->sessions.count(sid)) {
    ++c.hello_stale;
    return true;
  }
  if (hello.proto != PROTO_VERSION) {
    ++c.reject_version;
    send_reject(now, src, ticket, sid, reject_reason::VERSION);
    return true;
  }
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end()) {
    ++c.reject_room_closed;
    send_reject(now, src, ticket, sid, reject_reason::ROOM_CLOSED);
    return true;
  }
  if (!rit->second.build) {
    // no member bound yet: no answer, nothing kept (the spectator resends)
    ++c.hello_no_build;
    return true;
  }
  const auto& rom = rit->second.build->second;
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end() || sr->second.watch8 != hello.watch8 || rom != hello.rom_sha1) {
    ++c.reject_build;
    send_reject(now, src, ticket, sid, reject_reason::BUILD_MISMATCH);
    return true;
  }
  // caps 8 / 32 count bound spectators; the session it replaces is not counted
  const size_t replacing = live && spect_->sessions.count(*live) ? 1 : 0;
  if (sat_sub(spect_->bound_in_room(room_id), replacing) >= SPECT_PER_ROOM ||
      sat_sub(spect_->bound_in_room(std::nullopt), replacing) >= SPECT_PER_SERVER) {
    ++c.reject_full;
    send_reject(now, src, ticket, sid, REJECT_FULL);
    return true;
  }
  if (live) spect_drop(now, *live, SDrop::Replaced);
  auto link = std::make_unique<Link>(cfg.link, sid, keys.s2c, keys.c2s);
  if (link->receive(now, h, data, n, nullptr) != RecvError::None) return true;
  std::array<uint8_t, 8> ch{};
  spect_fill_rand(ch.data(), ch.size());
  SpectSession s;
  s.id = sid;
  s.addr = src;
  s.link = std::move(link);
  s.path.validated = false;
  s.path.challenge = ch;
  s.path.sent_us = now;
  s.path.tries = 1;
  s.path.bytes_in = n;
  s.room = room_id;
  s.spect = sp;
  s.ticket_id = hello.ticket_id;
  {
    Welcome w = spect_welcome(sp, t_drop_ms);
    w.server_flags |= seed_welcome_flags(hello.ticket_id);   // 3.6 DURUM-LANSRV
    s.items.push_back(control(Record(w)));
  }
  PathChallenge pc;
  pc.data = ch;
  s.items.push_back(control(Record(pc)));
  s.rejoin = rejoin;
  spect_->sessions.emplace(sid, std::move(s));
  auto t2 = spect_->tickets.find(hello.ticket_id);
  if (t2 != spect_->tickets.end()) {
    t2->second.live = sid;
    t2->second.last_hello_ms = hello.client_time_ms;
  }
  ++c.hello_ok;
  seed_session(now, sid, hello.ticket_id);   // 3.6 DURUM-LANSRV
  if (cfg.log) {
    char b[96];
    std::snprintf(b, sizeof b, "spectator %016llx room %u index %u bound", static_cast<unsigned long long>(sid),
                  unsigned(room_id), unsigned(sp));
    log_line(b);
  }
  RelayEvent e;
  e.kind = RelayEvent::Kind::SpectState;
  e.room = room_id;
  e.slot = sp;
  e.state = "bound";
  events_.push_back(e);
  return true;
}

bool Relay::spect_flagless(const TicketId& ticket_id) {
  if (spect_ && spect_->tickets.count(ticket_id)) {
    ++spect_->counters.hello_flag_mismatch;
    return true;
  }
  return false;
}

void Relay::spect_note_source(uint64_t sid, const Addr& src, bool newest, size_t len) {
  auto it = spect_->sessions.find(sid);
  if (it == spect_->sessions.end()) return;
  SpectSession& s = it->second;
  if (src != s.addr) {
    if (newest && !s.path.validated && s.path.prev_addr && *s.path.prev_addr == src) {
      s.addr = src;
      s.path.validated = true;
      s.path.challenge.reset();
      s.path.prev_addr.reset();
    } else if (newest) {
      const Addr old = s.addr;
      if (s.path.validated) s.path.prev_addr = old;
      s.addr = src;
      s.path.validated = false;
      s.path.bytes_in = 0;
      s.path.bytes_out = 0;
      s.path.challenge.reset();
      s.path.tries = 0;
      s.path.sent_us = 0;
    }
  }
  if (!s.path.validated && src == s.addr) s.path.bytes_in += len;
}

// ------------------------------------------------------------------ datagrams

void Relay::spect_datagram(uint64_t now, const Addr& src, const Header& h, uint8_t* data, size_t n) {
  ++spect_->counters.rx_dgrams;
  const uint64_t sid = h.session_id;
  RecvInfo info;
  {
    auto it = spect_->sessions.find(sid);
    if (it == spect_->sessions.end()) return;
    if (!it->second.link->precheck(h.seq)) return;
    if (it->second.link->receive(now, h, data, n, &info) != RecvError::None) return;
  }
  spect_note_source(sid, src, info.newest, n);
  std::vector<Up> frames;
  if (!parse_uplink(data + HEADER_LEN, n - HEADER_LEN - TAG_LEN, &frames)) {
    spect_drop(now, sid, SDrop::Protocol);
    return;
  }
  for (Up& f : frames) {
    auto it = spect_->sessions.find(sid);
    if (it == spect_->sessions.end()) return;
    SpectSession& s = it->second;
    if (f.rseq) {
      const uint32_t rs = *f.rseq;
      const uint32_t before = s.link->r_in_next();
      // 3.6 DURUM-LANSRV: SPEC_SEED only from a session whose ticket has a seed role, and only its role's records
      if (f.k == Up::K::Seed && !seed_allowed(sid, f.seed)) {
        spect_drop(now, sid, SDrop::Protocol);
        return;
      }
      if (f.k == Up::K::Req || f.k == Up::K::RejoinReady || f.k == Up::K::TakeReady || f.k == Up::K::Seed) {
        // REJOIN-1: REJOIN_READY only from a returning station's session (anyone else: the protocol error it always
        // was)
        if (f.k == Up::K::RejoinReady && !s.rejoin) {
          spect_drop(now, sid, SDrop::Protocol);
          return;
        }
        // 3.5 BOT-2 (BOT-1): TAKE_READY only from a newcomer's session
        if (f.k == Up::K::TakeReady && s.rejoin != std::optional<uint8_t>(TAKE_AID)) {
          spect_drop(now, sid, SDrop::Protocol);
          return;
        }
        if (rs >= before && rs - before < s.link->cfg.r_window && !s.req_side.count(rs)) s.req_side[rs] = f;
      }
      std::vector<Record> dummy;
      s.link->recv_r(now, rs, Record(Nop{}), &dummy);
      const uint32_t after = s.link->r_in_next();
      std::vector<Up> reqs;
      for (uint32_t q = before; q < after; ++q) {
        auto r = s.req_side.find(q);
        if (r != s.req_side.end()) {
          reqs.push_back(std::move(r->second));
          s.req_side.erase(r);
        }
      }
      const uint32_t nxt = s.link->r_in_next();
      for (auto r = s.req_side.begin(); r != s.req_side.end();) r = r->first < nxt ? s.req_side.erase(r) : std::next(r);
      for (const Up& q : reqs) {
        if (q.k == Up::K::Req) {
          spect_req(now, sid, q.req);
        } else if (q.k == Up::K::RejoinReady) {
          spect_rejoin_ready(sid, q.ds_epoch, q.n);
        } else if (q.k == Up::K::TakeReady) {
          spect_take_ready(now, sid, q.ds_epoch, q.n, q.com_mask, q.free_mask);
        } else if (q.k == Up::K::Seed) {
          // 3.6 SEED-KUYRUK (H-304): a second stray READY is a protocol error
          if (!seed_rx(now, sid, q.seed)) {
            spect_drop(now, sid, SDrop::Protocol);
            return;
          }
        }
      }
      continue;
    }
    switch (f.k) {
      case Up::K::Bye:
        spect_drop(now, sid, SDrop::Left);
        return;
      case Up::K::RejoinKeys: {
        // REJOIN-1: a returning station's keys (U lane); anyone else: the protocol error it always was
        if (!s.rejoin) {
          spect_drop(now, sid, SDrop::Protocol);
          return;
        }
        const uint32_t room = s.room;
        spect_rejoin_keys(sid, room, f.ds_epoch, f.n, f.keys);
        break;
      }
      case Up::K::Echo:
        if (!f.echo.reply) {
          OutItem it2;
          Echo e;
          e.nonce = f.echo.nonce;
          e.reply = true;
          it2.bytes = encode_framed(std::nullopt, Record(e));
          it2.prio = prio::U;
          s.items.push_back(std::move(it2));
        }
        break;
      case Up::K::PathResponse:
        if (s.path.challenge && *s.path.challenge == f.path && !s.path.validated) {
          s.path.validated = true;
          s.path.challenge.reset();
          s.path.prev_addr.reset();
          ++spect_->counters.path_validated;
        }
        break;
      default:
        break;
    }
  }
}

void Relay::spect_rejoin_ready(uint64_t sid, uint32_t ds_epoch, uint32_t n) {
  ++spect_->counters.rejoin_ready;
  auto it = spect_->sessions.find(sid);
  if (it == spect_->sessions.end() || !it->second.rejoin) return;
  const uint32_t room_id = it->second.room;
  const uint8_t aid = *it->second.rejoin;
  std::optional<uint64_t> from;
  uint8_t refused = rejoin_refused::NO_SESSION;
  uint32_t epoch = ds_epoch;
  auto rit = rooms_.find(room_id);
  if (rit != rooms_.end() && rit->second.ds && rit->second.ds->epoch == ds_epoch) {
    RoomDs& ds = *rit->second.ds;
    epoch = ds.epoch;
    uint64_t first = 0;
    const SeqError e = ds.seq->rejoin_start(aid, sid, n, &first);
    if (e == SeqError::Ok) {
      from = first;
    } else if (e == SeqError::AlreadyMember) {
      refused = rejoin_refused::TAKEN;
    } else if (e == SeqError::Halted) {
      refused = rejoin_refused::NO_SESSION;
    } else {
      refused = rejoin_refused::NOT_STATUE;
    }
  }
  SpecEvent e;
  e.ds_epoch = epoch;
  e.aid = aid;
  char line[160];
  if (from) {
    ++spect_->counters.rejoin_live;
    it->second.rejoin_from = *from;
    {   // 3.7 N-DONUS (H-424, relay_spect.rs spect_rejoin_ready): the lobby shows the seat connected again (its member state stays "gone")
      RelayEvent le;
      le.kind = RelayEvent::Kind::SpectState;
      le.room = room_id;
      le.slot = it->second.spect;
      le.state = "live";
      events_.push_back(le);
    }
    std::snprintf(line, sizeof line, "room %u REJOIN: seat aid %u driven by returning session %016llx from set %llu (asked %u)",
                  unsigned(room_id), unsigned(aid), static_cast<unsigned long long>(sid),
                  static_cast<unsigned long long>(*from), unsigned(n));
    e.kind = ev::REJOIN_LIVE;
    e.reason = 0;
    e.n = static_cast<uint32_t>(std::min<uint64_t>(*from, UINT32_MAX));
  } else {
    ++spect_->counters.rejoin_refused;
    std::snprintf(line, sizeof line, "room %u REJOIN: seat aid %u refused for session %016llx (reason %u)", unsigned(room_id),
                  unsigned(aid), static_cast<unsigned long long>(sid), unsigned(refused));
    e.kind = ev::REJOIN_REFUSED;
    e.reason = refused;
    e.n = n;
  }
  std::fprintf(stderr, "[relay] %s\n", line);   // relay_spect.rs eprintln (one line per return)
  const std::vector<uint8_t> body = event_body(e);
  it->second.backlog_bytes += body.size();
  it->second.backlog.emplace_back(srt::SPEC_EVENT, body);
}

// 3.5 BOT-2 (relay_spect.rs spect_take_ready, BOT-1): TAKE_READY of newcomer `sid` (in R order): the lowest computer
// player's seat of its mask that is not a member joins the session as a statue driven by its keys from set S on, its
// records marked until the parent's flag2 names the seat (Sequencer::take_seat). The members are not told (no
// association, no spectator JOIN / K1 event); the answer goes to this session only: REJOIN_LIVE {aid, n = S} or
// REJOIN_REFUSED {reason} (NO_SEAT, HOST_GONE, TAKEN, NO_SESSION, NOT_STATUE).
// 3.5 GEC-1: an empty seat of free_mask first (owner, 24 Nov), else a computer seat; the first try changes nothing when it
// is refused (NotInBitmap).
void Relay::spect_take_ready(uint64_t now, uint64_t sid, uint32_t ds_epoch, uint32_t n, uint8_t com_mask, uint8_t free_mask) {
  ++spect_->counters.take_ready;
  auto it = spect_->sessions.find(sid);
  if (it == spect_->sessions.end()) return;
  const uint32_t room_id = it->second.room;
  bool ok = false;
  uint8_t aid = 0, refused = rejoin_refused::NO_SESSION;
  uint64_t from = 0;
  uint32_t epoch = ds_epoch;
  size_t unblocked = 0;
  auto rit = rooms_.find(room_id);
  if (rit != rooms_.end() && rit->second.ds && rit->second.ds->epoch == ds_epoch) {
    RoomDs& ds = *rit->second.ds;
    epoch = ds.epoch;
    if (ds.seq->host_statue_flag2()) {
      refused = rejoin_refused::HOST_GONE;
    } else {
      std::vector<ComposedSet> sets;
      SeqError e = free_mask ? ds.seq->take_seat(free_mask, sid, n, &aid, &from, &sets) : SeqError::NotInBitmap;
      if (e == SeqError::NotInBitmap) e = ds.seq->take_seat(com_mask, sid, n, &aid, &from, &sets);
      if (e == SeqError::Ok) {
        for (const auto& set : sets) push_ring(ds, set, now);
        unblocked = sets.size();
        ok = true;
      } else if (e == SeqError::Halted) {
        refused = rejoin_refused::NO_SESSION;
      } else if (e == SeqError::AlreadyMember) {
        refused = rejoin_refused::TAKEN;
      } else if (e == SeqError::NotInBitmap) {
        refused = rejoin_refused::NO_SEAT;
      } else {
        refused = rejoin_refused::NOT_STATUE;
      }
    }
  }
  if (unblocked > 0) {
    counters.ds_sets_composed += unblocked;
    for (uint64_t x : rooms_.at(room_id).sessions()) {
      auto si = sessions_.find(x);
      if (si != sessions_.end() && si->second.ds) si->second.ds->scan_needed = true;
    }
  }
  it = spect_->sessions.find(sid);
  if (it == spect_->sessions.end()) return;
  SpecEvent e;
  e.ds_epoch = epoch;
  char line[220];
  char fnote[16] = "";   // relay_spect.rs free_note: nothing without empty seats (BOT-1's line)
  if (free_mask) std::snprintf(fnote, sizeof fnote, ", free %02X", unsigned(free_mask));
  if (ok) {
    ++spect_->counters.take_live;
    it->second.rejoin_from = from;
    std::snprintf(line, sizeof line,
                  "room %u TAKEOVER: %s seat aid %u driven by newcomer session %016llx from set %llu (asked %u, mask %02X%s)",
                  unsigned(room_id), (free_mask & (1u << (aid & 7))) ? "empty" : "computer", unsigned(aid),
                  static_cast<unsigned long long>(sid), static_cast<unsigned long long>(from), unsigned(n), unsigned(com_mask), fnote);
    e.kind = ev::REJOIN_LIVE;
    e.aid = aid;
    e.reason = 0;
    e.n = static_cast<uint32_t>(std::min<uint64_t>(from, UINT32_MAX));
  } else {
    ++spect_->counters.take_refused;
    std::snprintf(line, sizeof line, "room %u TAKEOVER: refused for session %016llx (reason %u, mask %02X%s)", unsigned(room_id),
                  static_cast<unsigned long long>(sid), unsigned(refused), unsigned(com_mask), fnote);
    e.kind = ev::REJOIN_REFUSED;
    e.aid = ev::NO_AID;
    e.reason = refused;
    e.n = n;
  }
  std::fprintf(stderr, "[relay] %s\n", line);   // relay_spect.rs eprintln (one line per TAKE_READY)
  const std::vector<uint8_t> body = event_body(e);
  it->second.backlog_bytes += body.size();
  it->second.backlog.emplace_back(srt::SPEC_EVENT, body);
}

// 3.5 BOT-2 (relay_spect.rs take_done_events, BOT-1): the newcomers' seats the parent's flag2 names since the last call:
// one SpectState "taken<aid>" each, for the lobby's seat list.
void Relay::take_done_events(uint32_t room_id) {
  if (!cfg.takeover || !spect_) return;
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end() || !rit->second.ds) return;
  for (const auto& [aid, owner] : rit->second.ds->seq->take_done()) {
    ++spect_->counters.take_done;
    std::fprintf(stderr, "[relay] room %u TAKEOVER: seat aid %u is a human seat now (newcomer session %016llx)\n",
                 unsigned(room_id), unsigned(aid), static_cast<unsigned long long>(owner));
    auto si = spect_->sessions.find(owner);
    if (si == spect_->sessions.end()) continue;
    RelayEvent ev2;
    ev2.kind = RelayEvent::Kind::SpectState;
    ev2.room = room_id;
    ev2.slot = si->second.spect;
    ev2.state = "taken" + std::to_string(unsigned(aid & 7));
    events_.push_back(ev2);
  }
}

void Relay::spect_rejoin_keys(uint64_t sid, uint32_t room_id, uint32_t ds_epoch, uint32_t first_n,
                              const std::vector<uint16_t>& keys) {
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end() || !rit->second.ds) return;
  // 3.7 M-DONUS (RJ-TOUCH; relay_spect.rs): the run's touch (REJOIN_TOUCH_TAG)
  if ((ds_epoch & REJOIN_TOUCH_TAG) && !(rit->second.ds->epoch & REJOIN_TOUCH_TAG)) {
    if ((ds_epoch & ~REJOIN_TOUCH_TAG) == rit->second.ds->epoch)
      for (size_t i = 0; i < keys.size(); ++i) rit->second.ds->seq->rejoin_touch(sid, uint64_t(first_n) + i, keys[i]);
    return;
  }
  if (rit->second.ds->epoch != ds_epoch) return;
  uint64_t took = 0;
  for (size_t i = 0; i < keys.size(); ++i)
    if (rit->second.ds->seq->rejoin_keys(sid, uint64_t(first_n) + i, keys[i])) ++took;
  spect_->counters.rejoin_keys_rx += keys.size();
  spect_->counters.rejoin_keys_taken += took;
}

void Relay::spect_req(uint64_t now, uint64_t sid, const SpecReq& q) {
  ++spect_->counters.requests;
  auto it = spect_->sessions.find(sid);
  if (it == spect_->sessions.end()) return;
  SpectSession& s = it->second;
  if (s.state.k == SState::K::Closing) return;
  // records of an earlier request that never entered the link
  s.backlog.clear();
  s.backlog_bytes = 0;
  const uint32_t room_id = s.room;
  auto sr = spect_->rooms.find(room_id);
  if (sr == spect_->rooms.end()) return;
  const SpectRoom& r = sr->second;
  const uint32_t next_serial = r.next_serial;
  if (q.flags & req_flags::NEXT_SESSION) {
    s.state = SState{};
    s.state.k = SState::K::Wait;
    s.state.min = next_serial;
    spect_gc(room_id);
    return;
  }
  // resume: the chunk that holds resume_n of a stored session
  if (q.resume_epoch != 0) {
    std::optional<std::tuple<uint32_t, size_t, uint32_t>> hit;
    for (auto st = r.sessions.rbegin(); st != r.sessions.rend(); ++st) {
      if (st->open.ds_epoch != q.resume_epoch) continue;
      const uint32_t c = q.resume_n / CHUNK_SETS;
      if (auto i = st->chunk_index(c)) hit = std::make_tuple(st->serial, *i, c * CHUNK_SETS);
      break;
    }
    if (hit) {
      ++spect_->counters.resumes;
      spect_start(now, sid, std::get<0>(*hit), std::get<1>(*hit), std::get<2>(*hit));
      spect_gc(room_id);
      return;
    }
  }
  std::optional<SState> state;
  if (r.open) {
    const uint32_t serial = *r.open;
    const SessStore* st = r.store(serial);
    const size_t base = st ? st->base : 1;
    if (base == 0) {
      spect_start(now, sid, serial, 0, 0);
    } else {
      const uint32_t epoch = st ? st->open.ds_epoch : 0;
      const uint32_t nn = st ? st->live_n() : 0;
      spect_no_history(sid, epoch, nn);
      SState w;
      w.k = SState::K::Wait;
      w.min = serial + 1;
      state = w;
    }
  } else {
    SState w;
    w.k = SState::K::Wait;
    w.min = next_serial;
    state = w;
  }
  if (state) {
    auto s2 = spect_->sessions.find(sid);
    if (s2 != spect_->sessions.end()) s2->second.state = *state;
  }
  spect_gc(room_id);
}

void Relay::spect_no_history(uint64_t sid, uint32_t epoch, uint32_t n) {
  ++spect_->counters.no_history;
  SpecEvent e;
  e.ds_epoch = epoch;
  e.n = n;
  e.kind = ev::NO_HISTORY;
  e.aid = ev::NO_AID;
  const std::vector<uint8_t> body = event_body(e);
  auto it = spect_->sessions.find(sid);
  if (it != spect_->sessions.end()) {
    it->second.backlog_bytes += body.size();
    it->second.backlog.emplace_back(srt::SPEC_EVENT, body);
  }
}

void Relay::spect_start(uint64_t, uint64_t sid, uint32_t serial, size_t idx, uint32_t first_n) {
  auto it = spect_->sessions.find(sid);
  if (it == spect_->sessions.end()) return;
  SpectSession& s = it->second;
  auto sr = spect_->rooms.find(s.room);
  if (sr == spect_->rooms.end()) return;
  const SessStore* st = sr->second.store(serial);
  if (!st) return;
  SpecOpen open = st->open;
  open.first_n = first_n;
  open.spec_flags = first_n > 0 ? open_flags::RESUME : 0;
  open.live_n = std::max(st->live_n(), first_n > 0 ? first_n - 1 : 0u);
  std::vector<std::pair<uint8_t, std::vector<uint8_t>>> recs;
  recs.emplace_back(srt::SPEC_OPEN, open_body(open));
  if (idx > 0) {
    for (auto a = st->assocs.rbegin(); a != st->assocs.rend(); ++a) {
      if (a->first < idx) {
        recs.emplace_back(srt::SPEC_ASSOC, assoc_body(a->second));
        break;
      }
    }
    for (const auto& [i, at_n, block] : st->setups)
      if (i < idx) recs.emplace_back(srt::SPEC_SETUP, setup_body(st->open.ds_epoch, at_n, block));
  }
  for (auto& [t, b] : recs) {
    s.backlog_bytes += b.size();
    s.backlog.emplace_back(t, std::move(b));
  }
  s.state = SState{};
  s.state.k = SState::K::Stream;
  s.state.serial = serial;
  s.state.next = idx;
  s.state.live = false;
  ++spect_->counters.opens_sent;
}

void Relay::spect_drop(uint64_t now, uint64_t sid, SDrop why) {
  auto it = spect_->sessions.find(sid);
  if (it == spect_->sessions.end()) return;
  SpectSession s = std::move(it->second);
  spect_->sessions.erase(it);
  seed_session_gone(sid);   // 3.6 DURUM-LANSRV
  SpectCounters& c = spect_->counters;
  std::optional<uint8_t> bye;
  const char* name = "Left";
  switch (why) {
    case SDrop::Left:
      ++c.drop_left;
      break;
    case SDrop::Timeout:
      ++c.drop_timeout;
      bye = bye_reason::TIMEOUT;
      name = "Timeout";
      break;
    case SDrop::Protocol:
      ++c.drop_protocol;
      bye = bye_reason::PROTOCOL;
      name = "Protocol";
      break;
    case SDrop::QueueCap:
      ++c.drop_queue_cap;
      bye = bye_reason::QUEUE_CAP;
      name = "QueueCap";
      break;
    case SDrop::Replaced:
      ++c.drop_replaced;
      bye = bye_reason::REPLACED;
      name = "Replaced";
      break;
    case SDrop::RoomClosed:
      ++c.drop_room_closed;
      bye = bye_reason::ROOM_CLOSED;
      name = "RoomClosed";
      break;
    case SDrop::Removed:
      ++c.drop_removed;
      bye = bye_reason::QUIT;
      name = "Removed";
      break;
  }
  if (bye) {
    // one datagram with only the BYE, outside the frame budget (a spectator dropped for its backlog has spent it)
    Bye b;
    b.reason = *bye;
    std::vector<uint8_t> d = s.link->build_raw(now, encode_framed(std::nullopt, Record(b)));
    s.link->note_sent(now, d.size());
    ++c.tx_dgrams;
    c.tx_bytes += d.size();
    out_.push_back({s.addr.ip, s.addr.port, std::move(d), 0});
  }
  auto t = spect_->tickets.find(s.ticket_id);
  if (t != spect_->tickets.end()) {
    if (t->second.live && *t->second.live == sid) t->second.live.reset();
    t->second.retired.push_back(sid);
    if (t->second.retired.size() > 32) t->second.retired.pop_front();
  }
  // REJOIN-1: a returning station's drive stops with its session (its seat is a statue again from the next record)
  if (s.rejoin) {
    auto rit = rooms_.find(s.room);
    if (rit != rooms_.end() && rit->second.ds) {
      if (auto tot = rit->second.ds->seq->rejoin_stop(sid)) {
        ++c.rejoin_stops;
        std::fprintf(stderr, "[relay] room %u REJOIN stop (%s): %s\n", unsigned(s.room), name, rejoin_json(*tot).c_str());
      }
    }
  }
  if (cfg.log) {
    char b[96];
    std::snprintf(b, sizeof b, "spectator %016llx room %u dropped (%s)", static_cast<unsigned long long>(sid),
                  unsigned(s.room), name);
    log_line(b);
  }
  RelayEvent e;
  e.kind = RelayEvent::Kind::SpectState;
  e.room = s.room;
  e.slot = s.spect;
  e.state = "gone";
  events_.push_back(e);
  spect_gc(s.room);
}

// ------------------------------------------------------------------ timers

void Relay::spect_poll(uint64_t now) {
  if (!cfg.spectate || !spect_) return;
  std::vector<uint32_t> rooms;
  for (const auto& [id, r] : spect_->rooms) rooms.push_back(id);
  for (uint32_t rid : rooms) {
    spect_drain(rid);
    auto sr = spect_->rooms.find(rid);
    if (sr == spect_->rooms.end()) continue;
    SessStore* st = sr->second.open_store_mut();
    if (!st) continue;
    if (st->batch && now >= st->batch->started_us + BATCH_US) {
      const size_t b = st->close_batch(spect_->counters);
      sr->second.bytes += b;
      spect_->store_bytes += b;
      spect_bound(rid);
    }
  }
  seed_poll(now);   // 3.6 DURUM-LANSRV
  std::vector<uint64_t> ids;
  for (const auto& [id, s] : spect_->sessions) ids.push_back(id);
  for (uint64_t sid : ids) {
    const uint64_t t_drop = cfg.t_drop_us, retry = cfg.path_retry_us;
    const uint32_t tries_max = cfg.path_max_tries;
    std::array<uint8_t, 8> ch{};
    {
      auto it = spect_->sessions.find(sid);
      if (it == spect_->sessions.end()) continue;
      const SpectSession& s = it->second;
      if (!s.path.validated && now >= s.path.sent_us + retry && s.path.tries < tries_max) spect_fill_rand(ch.data(), ch.size());
    }
    auto it = spect_->sessions.find(sid);
    if (it == spect_->sessions.end()) continue;
    SpectSession& s = it->second;
    if (auto d = s.link->next_deadline(now); d && *d <= now) s.link->on_timers(now);
    if (sat_sub(now, s.link->last_rx_us) > t_drop && s.state.k != SState::K::Closing) {
      spect_drop(now, sid, SDrop::Timeout);
      continue;
    }
    // 3.6 A-YERINE-GEC (H-120, relay_spect.rs spect_poll): a driving session's round trip for the lobby, at the members'
    // stats period
    if (s.rejoin) {
      if (s.rtt_due == 0) {
        s.rtt_due = now + cfg.stats_push_us;
      } else if (now >= s.rtt_due) {
        s.rtt_due = now + cfg.stats_push_us;
        RelayEvent e;
        e.kind = RelayEvent::Kind::SpectRtt;
        e.room = s.room;
        e.slot = s.spect;
        // 3.7 X-ARAC H-251: 0 reads as "no sample" in the lobby, so a round trip of 1..999 us is sent as 1 ms
        const uint64_t us = s.link->rtt.srtt_us();
        e.rtt_ms = static_cast<uint32_t>(std::min<uint64_t>(std::max<uint64_t>(us / 1000, std::min<uint64_t>(us, 1)), UINT32_MAX));
        events_.push_back(e);
      }
    }
    if (!s.path.validated && now >= s.path.sent_us + retry) {
      if (s.path.tries < tries_max) {
        s.path.challenge = ch;
        s.path.sent_us = now;
        ++s.path.tries;
        PathChallenge pc;
        pc.data = ch;
        s.items.push_back(control(Record(pc)));
      } else if (s.path.prev_addr) {
        s.addr = *s.path.prev_addr;
        s.path.prev_addr.reset();
        s.path.validated = true;
        s.path.challenge.reset();
      } else {
        s.path.sent_us = now;
        s.path.tries = 0;
      }
    }
  }
}

// ------------------------------------------------------------------ fan-out

void Relay::spect_flush(uint64_t now) {
  if (!cfg.spectate || !spect_) return;
  std::vector<uint32_t> rooms;
  for (const auto& [id, r] : spect_->rooms) rooms.push_back(id);
  for (uint32_t rid : rooms) spect_drain(rid);
  std::vector<uint64_t> ids;
  for (const auto& [id, s] : spect_->sessions) ids.push_back(id);
  for (uint64_t sid : ids) spect_flush_one(now, sid);
  for (uint32_t rid : rooms) spect_gc(rid);
}

void Relay::spect_flush_one(uint64_t now, uint64_t sid) {
  {
    auto it = spect_->sessions.find(sid);
    if (it == spect_->sessions.end()) return;
    SpectSession& s = it->second;
    // Closing: BYE once ROOM_END is acked (or at the deadline)
    if (s.state.k == SState::K::Closing) {
      const bool done = s.backlog.empty() && s.link->r_outstanding() == 0;
      if (done || now >= s.state.until) {
        spect_drop(now, sid, SDrop::RoomClosed);
        return;
      }
    }
    // the bound: a spectator that does not ack (3.6 SEED-KUYRUK, H-304: its queued seed STATUS records count, and a full
    // seed queue is the same overflow)
    const auto [seed_q, seed_over] = seed_queued(sid);
    if (s.backlog_bytes + s.link->r_unacked_bytes() + seed_q > SPECT_QUEUE_CAP || seed_over) {
      spect_drop(now, sid, SDrop::QueueCap);
      return;
    }
  }
  spect_fill(now, sid);
  seed_pump(now, sid);   // 3.6 DURUM-LANSRV
  auto it = spect_->sessions.find(sid);
  if (it == spect_->sessions.end()) return;
  SpectSession& s = it->second;
  while (!s.backlog.empty()) {
    auto& [t, b] = s.backlog.front();
    if (!s.link->queue_r_raw(t, b, 0, now)) break;
    s.backlog_bytes -= b.size();
    s.backlog.pop_front();
  }
  std::vector<OutItem> items = std::move(s.items);
  s.items.clear();
  if (items.empty() && !s.link->wants_flush(now)) return;
  std::optional<size_t> cap;
  if (!s.path.validated) cap = static_cast<size_t>(sat_sub(s.path.bytes_in * 3, s.path.bytes_out));
  std::vector<std::pair<uint64_t, OutItem>> keep;
  for (size_t i = 0; i < items.size(); ++i) {
    items[i].key = (uint64_t(1) << 40) | i;
    keep.emplace_back(items[i].key, items[i]);
  }
  BuildResult res = s.link->build(now, items, false, cap);
  for (auto& [k, item] : keep) {
    if (std::find(res.unsent_keys.begin(), res.unsent_keys.end(), k) != res.unsent_keys.end() && s.items.size() < 16) {
      item.key = 0;
      s.items.push_back(std::move(item));
    }
  }
  for (auto& d : res.datagrams) {
    if (!s.path.validated) s.path.bytes_out += d.bytes.size();
    ++spect_->counters.tx_dgrams;
    spect_->counters.tx_bytes += d.bytes.size();
    out_.push_back({s.addr.ip, s.addr.port, std::move(d.bytes), 0});
  }
}

void Relay::spect_fill(uint64_t now, uint64_t sid) {
  for (int guard = 0; guard < 4096; ++guard) {
    auto it = spect_->sessions.find(sid);
    if (it == spect_->sessions.end()) return;
    SpectSession& s = it->second;
    const uint32_t room_id = s.room;
    auto sr = spect_->rooms.find(room_id);
    switch (s.state.k) {
      case SState::K::Bound:
      case SState::K::Closing:
        return;
      case SState::K::Wait: {
        if (sr == spect_->rooms.end() || !sr->second.open) return;
        const uint32_t serial = *sr->second.open;
        const SessStore* st = sr->second.store(serial);
        const size_t base = st ? st->base : 1;
        if (serial < s.state.min) return;
        if (base == 0) {
          spect_start(now, sid, serial, 0, 0);
        } else {
          spect_no_history(sid, st ? st->open.ds_epoch : 0, st ? st->live_n() : 0);
          auto s2 = spect_->sessions.find(sid);
          if (s2 != spect_->sessions.end()) {
            s2->second.state = SState{};
            s2->second.state.k = SState::K::Wait;
            s2->second.state.min = serial + 1;
          }
        }
        break;
      }
      case SState::K::Stream: {
        const uint32_t serial = s.state.serial;
        const size_t next = s.state.next;
        const bool live = s.state.live;
        const size_t inflight = s.backlog_bytes + s.link->r_unacked_bytes();
        const SessStore* st = sr == spect_->rooms.end() ? nullptr : sr->second.store(serial);
        if (!st) {
          // the session is gone (room store pruned it): next one
          s.state = SState{};
          s.state.k = SState::K::Wait;
          s.state.min = serial + 1;
          continue;
        }
        if (next < st->base) {
          const uint32_t e = st->open.ds_epoch, nn = st->live_n();
          s.state = SState{};
          s.state.k = SState::K::Wait;
          s.state.min = serial + 1;
          spect_no_history(sid, e, nn);
          continue;
        }
        if (next >= st->end()) {
          const bool closed = st->closed;
          if (closed) {
            s.state = SState{};
            s.state.k = SState::K::Wait;
            s.state.min = serial + 1;
            continue;
          }
          s.state.live = true;
          return;
        }
        if (!live && inflight >= SPECT_INFLIGHT_MAX) return;
        // build_record: a SPEC_SETS coalesces consecutive batches of one chunk up to SETS_DATA_MAX in catch-up; live
        // = one batch
        const uint32_t live_n0 = st->live_n();
        const uint32_t epoch = st->open.ds_epoch;
        const Item& item = st->items[next - st->base];
        uint8_t rtype = 0;
        std::vector<uint8_t> body;
        size_t k = 1;
        bool sets = false;
        switch (item.k) {
          case Item::K::Batch: {
            std::vector<uint8_t> d = item.data;
            uint16_t cnt = item.count;
            uint8_t fl = item.flags;
            const uint32_t chunk = item.first_n / CHUNK_SETS;
            while (!live && (fl & sets_flags::CHUNK_END) == 0) {
              const size_t j = next - st->base + k;
              if (j >= st->items.size()) break;
              const Item& i2 = st->items[j];
              if (i2.k != Item::K::Batch) break;
              if (i2.first_n / CHUNK_SETS != chunk || i2.first_n != item.first_n + cnt ||
                  d.size() + i2.data.size() > SETS_DATA_MAX)
                break;
              d.insert(d.end(), i2.data.begin(), i2.data.end());
              cnt = static_cast<uint16_t>(cnt + i2.count);
              fl = static_cast<uint8_t>(fl | (i2.flags & sets_flags::CHUNK_END));
              ++k;
            }
            const uint32_t ln = std::max(live_n0, item.first_n + cnt - 1);
            rtype = srt::SPEC_SETS;
            body = sets_body(epoch, item.first_n, cnt, fl, st->open.codec, item.t_us, ln, d);
            sets = true;
            break;
          }
          case Item::K::Setup:
            rtype = srt::SPEC_SETUP;
            body = setup_body(epoch, item.at_n, item.data);
            break;
          case Item::K::Assoc:
            rtype = srt::SPEC_ASSOC;
            body = assoc_body(item.assoc);
            break;
          case Item::K::Event:
            rtype = srt::SPEC_EVENT;
            body = event_body(item.event);
            break;
        }
        if (!live) {
          if (!take_bytes(&spect_->relay_bucket, now, CATCHUP_BYTES_PER_S_RELAY, body.size())) return;
          if (!take_bytes(&s.bucket, now, CATCHUP_BYTES_PER_S, body.size())) {
            refund(&spect_->relay_bucket, body.size());
            return;
          }
          ++spect_->counters.catchup_records;
        } else {
          ++spect_->counters.live_records;
        }
        if (sets) ++spect_->counters.sets_records;
        spect_->counters.record_bytes += body.size();
        s.backlog_bytes += body.size();
        s.backlog.emplace_back(rtype, std::move(body));
        s.state.next = next + k;
        break;
      }
    }
  }
}

}  // namespace lansrv
