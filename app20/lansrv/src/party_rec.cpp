// app20/lansrv/src/party_rec.cpp -- 3.7 P-YEREL-PARTI: see party_rec.h.
#include "party_rec.h"
#include "seed_wire.h"   // 3.7 Y-NOKTA (box_head)

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>
#include <utility>

#if defined(__APPLE__)
#include <TargetConditionals.h>   // [3.7 Q-IOS2]
#endif

namespace lansrv::party_rec {

using namespace wmnet;
using spect::Item;

namespace {

constexpr uint64_t kPsid = 1;     // one parent session: the Download Play lobby BSS and the match BSS are the same host's
constexpr size_t kReqsMax = 16;   // association requests kept until answered (the Party asks one per frame)

}  // namespace

Recorder::Recorder(const Identity& id, Offer offer, std::function<size_t()> queued_bytes)
    : id_(id), offer_(std::move(offer)), queued_(std::move(queued_bytes)) {}

void Recorder::on_call(const ApiCall& c, uint64_t now_us) {
  ++stats_.calls;
  const char* n = c.name;
  if (!n) return;
  // the per-frame calls first (ds_take_set, poll_event, send_round, ds_push_input, frame)
  if (c.set && std::strcmp(n, "ds_take_set") == 0) return take_set(*c.set, now_us);
  if (c.ev && std::strcmp(n, "poll_event") == 0) {
    const Event& e = *c.ev;
    if (e.kind == EventKind::AssocReq) {
      if (const auto* a = std::get_if<AssocReq>(&e.rec)) assoc_req(*a);
    } else if (e.kind == EventKind::DsOpen) {
      if (const auto* d = std::get_if<DsOpen>(&e.rec)) ds_open_answer(*d);
    } else if (e.kind == EventKind::Disassoc) {
      if (const auto* d = std::get_if<Disassoc>(&e.rec)) left(d->aid, d->origin);
    }
    return;
  }
  if (!c.rec) return;
  const Record& r = *c.rec;
  if (std::strcmp(n, "send_round") == 0) {
    if (const auto* w = std::get_if<WmRound>(&r)) round(*w);
  } else if (std::strcmp(n, "parent_state") == 0) {
    if (const auto* p = std::get_if<ParentState>(&r)) parent_state(*p);
  } else if (std::strcmp(n, "assoc_respond") == 0) {
    if (const auto* a = std::get_if<AssocResp>(&r)) assoc_respond(*a);
  } else if (std::strcmp(n, "ds_open") == 0) {
    if (const auto* d = std::get_if<DsOpen>(&r)) ds_open_call(*d, now_us);
  } else if (std::strcmp(n, "ds_close") == 0) {
    if (const auto* d = std::get_if<DsClose>(&r); d && d->aid == 0 && st_ && d->ds_epoch == st_->open.ds_epoch)
      ds_close(ds_close_reason::PARENT_CLOSED);
  } else if (std::strcmp(n, "disassoc") == 0) {
    if (const auto* d = std::get_if<Disassoc>(&r)) left(d->aid, disassoc_origin::PARENT);
  }
}

void Recorder::parent_state(const ParentState& p) {
  switch (p.state) {
    case parent_state::STARTED:
      // a START of a new epoch without RESET: the relay's implicit reset (deauth_all: DataSharing closed first)
      if (started_ && p.bss_epoch > bss_) ds_close(ds_close_reason::RESET);
      bss_ = p.bss_epoch;
      started_ = true;
      room_.tab_mut(p.bss_epoch, kPsid).parent_mac = p.mac;
      break;
    case parent_state::RESET:
    case parent_state::ENDED:
      if (!started_ || p.bss_epoch != bss_) return;
      ds_close(ds_close_reason::RESET);
      started_ = false;
      break;
    default:
      break;
  }
}

void Recorder::assoc_req(const AssocReq& a) {
  if (reqs_.size() >= kReqsMax && !reqs_.count(a.req_id)) reqs_.erase(reqs_.begin());
  reqs_[a.req_id] = a;
}

void Recorder::assoc_respond(const AssocResp& a) {
  auto it = reqs_.find(a.req_id);
  if (it == reqs_.end()) return;
  const AssocReq q = it->second;
  reqs_.erase(it);
  if (a.result != assoc_result::OK || a.aid < 1 || a.aid > MAX_AID || q.bss_epoch != a.bss_epoch) return;
  spect::BssTab& t = room_.tab_mut(a.bss_epoch, kPsid);
  t.mask = static_cast<uint8_t>(t.mask | (1u << a.aid));
  t.macs[a.aid] = q.mac;
  t.ssid[a.aid] = q.ssid;
  // a later association in the open session's BSS: the table again (relay spect_assoc)
  if (!st_ || st_->open.bss_epoch != a.bss_epoch) return;
  std::vector<spect::AssocTable> tables = room_.assoc_tables(a.bss_epoch);
  if (!st_->assocs.empty() && st_->assocs.back().second.tables == tables) return;
  cut();
  Item it2;
  it2.k = Item::K::Assoc;
  it2.assoc.ds_epoch = st_->open.ds_epoch;
  it2.assoc.at_n = st_->live_n();
  it2.assoc.tables = std::move(tables);
  push(std::move(it2));
}

void Recorder::round(const WmRound& r) {
  for (const Packet& p : r.pkts) {
    auto block = spect::find_setup_block(p.data);
    if (!block) continue;
    if (!st_) {
      room_.pending_setup = std::move(*block);
      continue;
    }
    if (!st_->setups.empty() && std::get<2>(st_->setups.back()) == *block) continue;
    if (st_->setups.size() >= spect::SETUPS_MAX) continue;
    const uint32_t at = st_->live_n();
    cut();
    Item it;
    it.k = Item::K::Setup;
    it.at_n = at;
    it.data = std::move(*block);
    push(std::move(it));
  }
}

void Recorder::ds_open_call(const DsOpen& d, uint64_t now) {
  if (d.aid != 0 || !started_ || d.bss_epoch != bss_) return;
  if (st_) ds_close(ds_close_reason::SUPERSEDED);
  spect::SessStore st;
  st.serial = 1;
  st.open.ds_epoch = d.ds_epoch;
  st.open.bss_epoch = bss_;
  st.open.port = d.port;
  st.open.l = PARTY_L_DEFAULT;
  st.open.aid_bitmap = static_cast<uint16_t>(d.aid_bitmap | 1);
  st.open.data_len = d.data_len;
  st.open.ds_flags = d.flags & ds_open_flags::KNOWN;
  st.open.host_engine = id_.host_engine;
  st.open.spec_flags = 0;
  st.open.codec = splr::Splr1::CODEC_ID;
  st.open_us = now;
  st_ = std::move(st);
  ++stats_.sessions;
  // the members at the open: the host and the children of this BSS associated now (the others join from their first set)
  members_ = 1;
  if (auto t = room_.bss.find(bss_); t != room_.bss.end()) members_ = static_cast<uint8_t>(1u | (t->second.mask & d.aid_bitmap));
  Item ai;
  ai.k = Item::K::Assoc;
  ai.assoc.ds_epoch = d.ds_epoch;
  ai.assoc.tables = room_.assoc_tables(bss_);
  push(std::move(ai));
  if (room_.pending_setup) {
    Item si;
    si.k = Item::K::Setup;
    si.at_n = 0;
    si.data = std::move(*room_.pending_setup);
    room_.pending_setup.reset();
    push(std::move(si));
  }
}

void Recorder::ds_open_answer(const DsOpen& d) {
  // the client's answer to the host's own open: the Party's L (session/party.cpp ds_open)
  if (st_ && d.aid == 0 && d.ds_epoch == st_->open.ds_epoch && d.l >= 1)
    st_->open.l = static_cast<uint8_t>(std::min<unsigned>(d.l, 16));
}

void Recorder::take_set(const DsSet& s, uint64_t now) {
  if (!st_ || s.ds_epoch != st_->open.ds_epoch) return;
  ++stats_.sets;
  // a member that was not associated at the open joins with its first set (relay spect_join: J = K + L, the event carries K)
  const uint8_t fresh = static_cast<uint8_t>(s.recv_bitmap & 0xFE & ~members_);
  if (fresh && !st_->broken) {
    for (uint8_t aid = 1; aid < 8; ++aid) {
      if (!(fresh & (1u << aid))) continue;
      members_ = static_cast<uint8_t>(members_ | (1u << aid));
      event(spect::ev::JOIN, aid, 0, s.n >= st_->open.l ? s.n - st_->open.l : 0);
    }
  }
  const size_t before = st_->bytes;
  st_->add_set(s.n, s.recv_bitmap, s.data, now, ctr_);
  if (st_->bytes != before) bound();
}

void Recorder::left(uint8_t aid, uint8_t origin) {
  if (!st_ || aid < 1 || aid > MAX_AID || !(members_ & (1u << aid))) return;
  members_ = static_cast<uint8_t>(members_ & ~(1u << aid));
  event(spect::ev::LEFT, aid, std::min<uint8_t>(origin, disassoc_origin::RELAY_RESET), 0);
}

void Recorder::ds_close(uint8_t reason) {
  if (!st_) return;
  event(spect::ev::CLOSE, spect::ev::NO_AID, reason, 0);
  if (!capture(b5::END_CLOSE)) points_close(std::nullopt);   // 3.7 Y-NOKTA: no capture, no `.b5p`
  st_.reset();
  members_ = 0;
}

void Recorder::end() {
  if (st_) {
    cut();
    if (!capture(b5::END_ROOM_CLOSED)) points_close(std::nullopt);
    st_.reset();
  }
  points_close(std::nullopt);   // 3.7 Y-NOKTA: a stream no capture took is dropped
  members_ = 0;
  reqs_.clear();
  macs_.clear();
}

// ------------------------------------------------------------------ 3.7 Y-NOKTA: the round points (relay_b5.cpp's policy)

void Recorder::set_points(std::function<bool(b5::PointMsg&&)> offer, uint32_t room) {
  offer_point_ = std::move(offer);
  points_room_ = room;
}

rpnt::Track::Emit Recorder::points_emit() {
  return [this](const rpnt::PointBox& p) {
    b5::PointMsg m;
    m.room = points_room_;
    m.point = p;
    return offer_point_ ? offer_point_(std::move(m)) : false;
  };
}

void Recorder::on_point(bool replay, uint32_t ds_epoch, uint32_t n, const rpnt::Bytes& data) {
  if (!offer_point_ || !data) return;
  // only the open DataSharing session's (relay_seed.cpp: an upload of another epoch is NO_SESSION)
  if (!st_ || st_->broken || st_->open.ds_epoch != ds_epoch) {
    ++stats_.points_dropped;
    return;
  }
  if (track_ && track_->epoch() != ds_epoch) points_close(std::nullopt);   // a new session: the older stream never reaches a capture
  if (!track_) track_.emplace(ds_epoch);
  if (replay) {
    // relay_seed.cpp seed_open: a replay point names the stream's newest point and the round start that waits for it
    const auto last = track_->last();
    const auto h = seed::box_head(*data);
    const bool fits = last && h && h->kind == rpnt::KIND_DELTA && h->base_epoch == ds_epoch && h->base_n == last->first &&
                      track_->pending_key() == std::optional<std::pair<uint32_t, uint32_t>>(std::make_pair(ds_epoch, n)) &&
                      rpnt::check_box(ds_epoch, n, *data).has_value();
    if (!fits) {
      ++stats_.points_dropped;
      return;
    }
    track_->replay_point(ds_epoch, n, data, points_emit(), &stats_.points_sent, &stats_.points_dropped);
  } else {
    const auto info = rpnt::check_box(ds_epoch, n, *data);
    if (!info || info->kind != rpnt::KIND_FULL) {
      ++stats_.points_dropped;
      return;
    }
    track_->round_start(n, data, points_emit(), &stats_.points_sent, &stats_.points_dropped);
  }
}

// relay_b5.cpp b5_points_close: the waiting round start goes first when the capture names the stream; otherwise the writer's
// stream is dropped (an abort)
std::optional<uint32_t> Recorder::points_close(std::optional<uint32_t> ds_epoch) {
  if (!track_) return std::nullopt;
  const bool named = track_->close(ds_epoch, points_emit(), &stats_.points_sent, &stats_.points_dropped);
  const size_t count = track_->count();
  track_.reset();
  if (named) return points_room_;
  if (count > 0 && offer_point_) {
    b5::PointMsg m;
    m.abort = true;
    m.room = points_room_;
    offer_point_(std::move(m));
  }
  return std::nullopt;
}

void Recorder::event(uint8_t kind, uint8_t aid, uint8_t reason, uint32_t arg) {
  if (!st_) return;
  cut();
  if (st_->events >= spect::EVENTS_MAX) return;
  ++st_->events;
  Item it;
  it.k = Item::K::Event;
  it.event.ds_epoch = st_->open.ds_epoch;
  it.event.n = st_->live_n();
  it.event.kind = kind;
  it.event.aid = aid;
  it.event.reason = reason;
  it.event.arg = arg;
  push(std::move(it));
}

void Recorder::cut() {
  if (st_) {
    st_->close_batch(ctr_);
    bound();
  }
}

void Recorder::push(Item it) {
  if (!st_ || st_->broken) return;
  const Item::K k = it.k;
  if (k == Item::K::Setup) {
    const uint32_t at = it.at_n;
    std::vector<uint8_t> copy = it.data;
    const size_t i = st_->push_item(std::move(it), ctr_);
    st_->setups.emplace_back(i, at, std::move(copy));
  } else if (k == Item::K::Assoc) {
    spect::SpecAssoc copy = it.assoc;
    const size_t i = st_->push_item(std::move(it), ctr_);
    st_->assocs.emplace_back(i, std::move(copy));
    if (st_->assocs.size() > spect::ASSOCS_MAX) st_->assocs.erase(st_->assocs.begin() + 1);
  } else {
    st_->push_item(std::move(it), ctr_);
  }
  bound();
}

void Recorder::bound() {
  // the memory bound: a session past it is not recorded (its items go at once; the match goes on)
  if (st_ && !st_->broken && st_->bytes > SESSION_BYTES_MAX) {
    st_->broken = true;
    st_->batch.reset();
    st_->enc.take_batch();
    st_->items.clear();
    st_->setups.clear();
    st_->assocs.clear();
    st_->bytes = 0;
    ++stats_.over_bound;
  }
}

bool Recorder::capture(uint8_t end) {
  // relay_b5.cpp b5_capture: a session that broke (or lost its head) is never handed over (a replay starts at set 0)
  if (!st_ || st_->items.empty() || !st_->newest) {
    if (st_ && st_->broken) ++stats_.incomplete;
    return false;
  }
  if (st_->broken || st_->base != 0) {
    ++stats_.incomplete;
    return false;
  }
  const size_t bytes = st_->bytes;
  const size_t queued = queued_ ? queued_() : 0;
  if (queued + bytes > b5::INFLIGHT_BYTES_MAX) {
    ++stats_.dropped;
    return false;
  }
  b5::Capture cap;
  cap.items.assign(std::make_move_iterator(st_->items.begin()), std::make_move_iterator(st_->items.end()));
  st_->items.clear();
  st_->bytes = 0;
  for (Item& it : cap.items) {
    if (it.k == Item::K::Setup) {
      b5::sanitize_setup(&it.data);
    } else if (it.k == Item::K::Assoc) {
      b5::sanitize_assoc_stable(&it.assoc, &macs_);
    }
  }
  cap.open = st_->open;
  cap.last_n = st_->newest;
  cap.end = end;
  cap.watch8 = id_.watch8;
  cap.sim8 = id_.sim8;
  cap.bytes = bytes;
  cap.points_room = points_close(cap.open.ds_epoch);   // 3.7 Y-NOKTA: the session's point stream ends with it
  ++stats_.captures;
  const std::optional<uint32_t> pr = cap.points_room;
  if (offer_ && !offer_(std::move(cap))) {
    ++stats_.dropped;
    if (pr && offer_point_) {   // a lost capture drops its stream
      b5::PointMsg m;
      m.abort = true;
      m.room = *pr;
      offer_point_(std::move(m));
    }
  }
  return true;
}

// ------------------------------------------------------------------ the process-wide part

namespace {

bool hex8(const std::string& h, std::array<uint8_t, 8>* out) {
  if (h.size() < 16) return false;
  for (size_t i = 0; i < 8; ++i) {
    unsigned v = 0;
    for (size_t k = 0; k < 2; ++k) {
      const char c = h[2 * i + k];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= unsigned(c - '0');
      else if (c >= 'a' && c <= 'f') v |= unsigned(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= unsigned(c - 'A' + 10);
      else return false;
    }
    (*out)[i] = static_cast<uint8_t>(v);
  }
  return true;
}

uint64_t mono_us() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

struct Glue {
  std::mutex mu;                       // arm (the app's thread) against begin (the session's start)
  bool armed = false;
  Identity id;
  std::string dir;
  std::unique_ptr<b5::Writer> writer;  // the folder's writer, kept for the process (its store opened once)
  std::string writer_dir;
  Recorder* rec = nullptr;             // the recording session's (emulation thread; set at begin, cleared at end)
  std::unique_ptr<Recorder> rec_hold;
  uint32_t point_room = 0;             // 3.7 Y-NOKTA: the writer's stream key of each recorded session (never reused)
};
Glue& glue() {
  static Glue* g = new Glue();   // never destroyed: the writer thread may still be writing at process exit (a .part goes next start)
  return *g;
}

}  // namespace

uint64_t store_max_mb() {
#if defined(__SWITCH__) || defined(__ANDROID__) || defined(__ORBIS__) || defined(__PROSPERO__) || (defined(__APPLE__) && TARGET_OS_IOS)
  return b5::DEVICE_MAX_MB;   // a phone or console: the folder shares the device's storage (the device LAN host's limit)
#else
  return 512;                 // the desktop LAN child's (relay_child.cpp)
#endif
}

size_t store_max_files() { return b5::DEVICE_MAX_FILES; }

bool arm(const std::string& dir, const std::string& watch8_hex, const std::string& sim8_hex, const std::string& engine,
         std::string* err) {
  Glue& g = glue();
  std::lock_guard<std::mutex> lk(g.mu);
  g.armed = false;
  if (dir.empty()) return false;
  Identity id;
  if (!hex8(watch8_hex, &id.watch8)) {
    if (err) *err = "no watch identity (this build cannot record a server replay)";
    return false;
  }
  std::array<uint8_t, 8> s{};
  if (hex8(sim8_hex, &s)) id.sim8 = s;
  id.host_engine = engine == "interp" ? 1 : engine == "jit-x64" ? 2 : 0;
  if (!g.writer || g.writer_dir != dir) {
    // 3.7 Y-CILA (P-YEREL-PARTI REV-3): a recording session holds the writer by pointer until its end; the writer is never
    // replaced under it (the folder is always <data>/party_replays today, and the app arms before the session starts)
    if (g.rec) {
      if (err) *err = "a Party recording is still running";
      return false;
    }
    b5::StoreConfig sc;
    sc.dir = dir;
    sc.max_bytes = store_max_mb() << 20;
    sc.max_files = store_max_files();
    std::string se;
    // 3.7 Y-CILA (PP-2): only the folder here (the app's thread); its stored files are read on the writer's thread
    auto store = b5::Store::open_folder(sc, &se);
    if (!store) {
      if (err) *err = "the folder could not be opened: " + se;
      return false;
    }
    g.writer.reset();
    g.writer = std::make_unique<b5::Writer>(
        std::move(store), std::function<void()>(),
        [](const std::string& l) { std::fprintf(stderr, "[party_rec] %s\n", l.c_str()); },
        [](b5::Store& st) { st.load(b5::unix_now()); });
    g.writer_dir = dir;
  }
  g.id = id;
  g.dir = dir;
  g.armed = true;
  return true;
}

bool session_begin() {
  Glue& g = glue();
  std::lock_guard<std::mutex> lk(g.mu);
  if (!g.armed || !g.writer) return false;
  g.armed = false;   // one session per arm
  b5::Writer* w = g.writer.get();
  g.rec_hold = std::make_unique<Recorder>(g.id, [w](b5::Capture&& c) { return w->offer(std::move(c)); },
                                         [w]() { return w->queued_bytes(); });
  g.rec = g.rec_hold.get();
  // 3.7 Y-NOKTA: its round points through the same writer (`<id>.b5p` beside the `.b5r`)
  g.rec->set_points([w](b5::PointMsg&& m) { return w->offer_point(std::move(m)); }, ++g.point_room);
  std::fprintf(stderr, "[party_rec] recording this Party session's server replay\n");
  return true;
}

void session_call(const ApiCall& c) {
  if (Recorder* r = glue().rec) r->on_call(c, mono_us());
}

void session_point(bool replay, uint32_t ds_epoch, uint32_t n, const std::vector<uint8_t>& data) {
  if (Recorder* r = glue().rec) r->on_point(replay, ds_epoch, n, std::make_shared<const std::vector<uint8_t>>(data));
}

void session_end() {
  Glue& g = glue();
  Recorder* r = g.rec;
  if (!r) return;
  r->end();
  const Stats s = r->stats();
  std::fprintf(stderr, "[party_rec] session end: %llu sets, %llu sessions, %llu handed to the writer, %llu incomplete, %llu dropped, "
                       "%llu round points kept, %llu not\n",
               (unsigned long long)s.sets, (unsigned long long)s.sessions, (unsigned long long)s.captures,
               (unsigned long long)s.incomplete, (unsigned long long)s.dropped, (unsigned long long)s.points_sent,
               (unsigned long long)s.points_dropped);
  std::lock_guard<std::mutex> lk(g.mu);
  g.rec = nullptr;
  g.rec_hold.reset();
}

}  // namespace lansrv::party_rec
