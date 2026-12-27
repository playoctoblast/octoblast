// app20/lansrv/src/lobby_spect.cpp -- 3.5 LANSRV-PAR: the LAN subset of net/blt2-net/src/lobby_spect.rs (REJOIN-1 return
// keys and returning stations in a LAN room, REJOIN-LAN), function for function. A LAN server never has plain
// spectators: SpectateRoom answers SPECT_OFF, the room list carries only the "rejoin" feature (for a room whose owner,
// or running match's parent, sent a watch identity) and no spectator field. Switches off (LobbyConfig::spectate /
// rejoin) = PollSpectate / LeaveSpectate / RejoinRoom answer the refusals of a server without them, nothing else
// changes.
#include <algorithm>
#include <cstdio>

#include "app/internal.h"   // 3.6 D-KUCUK: bets_value (lobby_proto.cpp)
#include "app/json.h"
#include "lobby.h"
#include "rng.h"

namespace lansrv {

using blt2::app::json::Value;

namespace {

constexpr uint64_t SPECT_POLL_TIMEOUT_US = 30000000;   // lobby_spect.rs SPECT_POLL_TIMEOUT
constexpr size_t SPECT_PER_ROOM = 8, SPECT_PER_SERVER = 32;
const char* const ENGINES[3] = {"jit-a64", "interp", "jit-x64"};   // proto/lobby.rs ENGINES (= host_engine bytes)
constexpr uint8_t kTakeAid = 0xFE;   // 3.5 BOT-2: spect_wire.rs TAKE_AID (relay_spect.h spect::TAKE_AID): a newcomer's ticket

bool watch_valid(const std::string& w) {
  if (w.size() != 64) return false;
  for (char c : w)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

std::optional<std::array<uint8_t, 8>> watch8(const std::string& w) {
  if (!watch_valid(w)) return std::nullopt;
  std::array<uint8_t, 8> out{};
  auto hv = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  for (size_t i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(hv(w[2 * i]) * 16 + hv(w[2 * i + 1]));
  return out;
}

bool ct_eq_s(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  unsigned char acc = 0;
  for (size_t i = 0; i < a.size(); ++i) acc |= static_cast<unsigned char>(a[i] ^ b[i]);
  return acc == 0;
}

LobbyResponse err_code(const std::string& m, const char* code) {
  LobbyResponse r = lobby_error(m);
  r.error_code = std::string(code);
  return r;
}

}  // namespace

// lobby_spect.rs refusals (ASCII Turkish like the lobby's other lines; the app shows its own text by the code)
const char* const ERR_SPECT_OFF = "Bu oda izlenemiyor.";
const char* const ERR_SPECT_BUILD = "Bu oda baska bir surumde.";
const char* const ERR_SPECT_FULL = "Izleyici yeri dolu (8/8).";
const char* const ERR_SPECT_SERVER_FULL = "Sunucuda izleyici yeri dolu (32/32).";
const char* const ERR_SPECT_NOT_FOUND = "Izleyici kaydi bulunamadi.";
const char* const ERR_REJOIN_OFF = "Bu odada maca geri donulemez.";
const char* const ERR_REJOIN_ENDED = "Mac bitti; geri donulemez.";
const char* const ERR_REJOIN_DENIED = "Geri donus anahtari gecersiz.";
const char* const ERR_REJOIN_LIVE_SEAT = "Bu oyuncu zaten macta.";
const char* const ERR_SPECT_BAD = "Gecersiz izleme istegi.";
// 3.5 BOT-2 (lobby_spect.rs, BOT-1): SpectateRoom mode "take" refusals
const char* const ERR_TAKE_OFF = "Bu macta bilgisayar oyuncusunun yerine gecilemez.";
const char* const ERR_TAKE_NONE = "Bos bilgisayar oyuncusu yeri kalmadi.";
// 3.6 DURUM-LANSRV (lobby_seed.rs ERR_SEED_*)
const char* const ERR_SEED_OFF = "Bu sunucuda durum aktarimi yok.";
const char* const ERR_SEED_NOT_PARENT = "Durum aktarimini yalniz macin kurucusu yapar.";
const char* const ERR_SEED_NO_HOST = "Bu macta durum aktarilmiyor.";
const char* const ERR_SEED_NOT_ASKED = "Cevap bekleyen oyuncu yok.";
// 3.7 P-LANCAST (lobby_cast.rs ERR_CAST_*; a LAN server answers only these two)
const char* const ERR_CAST_OFF = "Bu sunucu yerel oda yayini almiyor.";
const char* const ERR_CAST_NOT_HOST = "Yayini yalniz oda sahibi acar.";
// seed_wire.rs seed_role (seed_wire.h seed::seed_role; the lobby keeps the byte only)
constexpr uint8_t kSeedHost = 1, kSeedAsked = 2, kSeedOwn = 3;

// lobby_spect.rs spect_code: the Error.code of one of the messages above
const char* spect_code(const std::string& m) {
  if (m == ERR_SPECT_OFF) return "SPECT_OFF";
  if (m == ERR_SPECT_BUILD) return "SPECT_BUILD";
  if (m == ERR_SPECT_FULL) return "SPECT_FULL";
  if (m == ERR_SPECT_SERVER_FULL) return "SPECT_SERVER_FULL";
  if (m == ERR_SPECT_NOT_FOUND) return "SPECT_NOT_FOUND";
  if (m == ERR_REJOIN_OFF) return "REJOIN_OFF";
  if (m == ERR_REJOIN_ENDED) return "REJOIN_ENDED";
  if (m == ERR_REJOIN_DENIED) return "REJOIN_DENIED";
  if (m == ERR_REJOIN_LIVE_SEAT) return "REJOIN_LIVE_SEAT";
  if (m == ERR_TAKE_OFF) return "TAKE_OFF";   // 3.5 BOT-2
  if (m == ERR_TAKE_NONE) return "TAKE_NONE";
  if (m == ERR_SEED_OFF) return "SEED_OFF";   // 3.6 DURUM-LANSRV
  if (m == ERR_SEED_NOT_PARENT) return "SEED_NOT_PARENT";
  if (m == ERR_SEED_NO_HOST) return "SEED_NO_HOST";
  if (m == ERR_SEED_NOT_ASKED) return "SEED_NOT_ASKED";
  if (m == ERR_CAST_OFF) return "CAST_OFF";   // 3.7 P-LANCAST
  if (m == ERR_CAST_NOT_HOST) return "CAST_NOT_HOST";
  return nullptr;
}

std::optional<std::string> Lobby::Room::spect_watch() const {
  if (in_game) return match_watch;
  for (const auto& p : players)
    if (p.is_host) {
      auto w = watch.find(static_cast<uint8_t>(p.slot));
      if (w == watch.end()) return std::nullopt;
      return w->second;
    }
  return std::nullopt;
}

void Lobby::Room::spect_match_end() {
  match_watch.reset();
  // REJOIN-1: the return keys and the returning stations go with the match
  rejoin_keys.clear();
  specs.erase(std::remove_if(specs.begin(), specs.end(), [](const Spectator& s) { return s.rejoin.has_value(); }), specs.end());
  // 3.5 BOT-2 (BOT-1): the newcomers go with the match too (ruling 161: no "next match" fallback); the computer seats as well
  specs.erase(std::remove_if(specs.begin(), specs.end(), [](const Spectator& s) { return s.take; }), specs.end());
  // 3.6 DURUM-LANSRV: the match parent's uploader registration goes with the match
  specs.erase(std::remove_if(specs.begin(), specs.end(), [](const Spectator& s) { return s.seed == kSeedHost; }), specs.end());
  com.reset();
  free.reset();   // 3.5 GEC-1
  driving.clear();   // 3.7 N-DONUS
  drove.clear();     // 3.7 N-CILA
  for (auto& s : specs) {
    s.ticket.reset();
    s.unwatchable = false;
    s.bound = false;
  }
}

std::optional<std::pair<std::string, std::optional<Ip4>>> Lobby::Room::rejoiner_of(uint8_t slot) const {
  for (const auto& s : specs)
    if (s.rejoin && s.rejoin->first == slot) return std::make_pair(s.name, s.peer);
  return std::nullopt;
}

std::optional<std::pair<uint8_t, std::optional<uint32_t>>> Lobby::Room::kick_rejoiner(uint8_t slot, bool banned) {
  for (size_t i = 0; i < specs.size(); ++i) {
    if (!(specs[i].rejoin && specs[i].rejoin->first == slot)) continue;
    const Spectator s = specs[i];
    specs.erase(specs.begin() + static_cast<long>(i));
    kicked.emplace_back(s.token, banned);
    while (kicked.size() > 8) kicked.erase(kicked.begin());   // KICK_KEEP
    return std::make_pair(s.idx, s.ticket ? std::optional<uint32_t>(s.ticket->second) : std::nullopt);
  }
  return std::nullopt;
}

bool Lobby::Room::rejoin_seat_dropped(uint8_t slot) const {
  if (hostmig && match_parent && *match_parent == slot) return match_host_statue;
  auto it = net.find(slot);
  return it != net.end() && it->second.first == "gone";
}

// 3.5 BOT-2 (lobby_spect.rs take_ok, BOT-1): the running match takes newcomers for computer seats: every real player's
// app sent `take`, the match is watchable (the parent's watch identity) and has a relay room, no host statue.
bool Lobby::Room::take_ok() const {
  if (!in_game || !relay_room || !match_watch || (hostmig && match_host_statue)) return false;
  for (const auto& p : players)
    if (!is_virtual(static_cast<uint8_t>(p.slot)) && !take_caps.count(static_cast<uint8_t>(p.slot))) return false;
  return true;
}

// 3.5 BOT-2 (com_free): the computer seats nobody took yet (the parent's report minus the newcomers' seats, minus one per
// waiting newcomer); nullopt = not reported.
// 3.5 GEC-1: the empty seats (PollRoom.free) count too.
std::optional<uint8_t> Lobby::Room::com_free() const {
  auto f = seats_free();
  if (!f) return std::nullopt;
  return static_cast<uint8_t>(f->first + f->second);
}

// 3.5 GEC-1 (lobby_spect.rs seats_free): (empty seats, computer seats) nobody took yet; a waiting newcomer holds an empty
// seat first, then a computer seat; nullopt = the parent reported neither. Without `free` = BOT-1's count (0, com_free).
std::optional<std::pair<uint8_t, uint8_t>> Lobby::Room::seats_free() const {
  if (!com && !free) return std::nullopt;
  uint8_t taken = 0;
  uint32_t waiting = 0;
  for (const auto& s : specs) {
    if (!s.take) continue;
    if (s.take_aid) {
      taken |= static_cast<uint8_t>(1u << (*s.take_aid & 7));
    } else {
      ++waiting;
    }
  }
  auto count = [&](std::optional<uint8_t> m) {
    uint32_t n = 0;
    for (int a = 0; a < 8; ++a) n += ((m.value_or(0) & ~taken) >> a) & 1u;
    return n;
  };
  const uint32_t e = count(free), c = count(com);
  const uint32_t ew = e > waiting ? e - waiting : 0;
  const uint32_t left = waiting > e ? waiting - e : 0;
  const uint32_t cw = c > left ? c - left : 0;
  return std::make_pair(static_cast<uint8_t>(ew), static_cast<uint8_t>(cw));
}

// 3.5 BOT-2 (takers): the newcomers of the running match (RoomDetailExt.takers)
std::vector<blt2::app::Taker> Lobby::Room::takers() const {
  std::vector<blt2::app::Taker> v;
  const auto voice = spect_voice();
  for (const auto& s : specs) {
    if (!s.take) continue;
    blt2::app::Taker t;
    t.name = s.name;
    if (s.take_aid) t.aid = int(*s.take_aid);
    t.done = s.take_aid.has_value();
    if (s.rtt_ms) t.rtt_ms = int(*s.rtt_ms);   // 3.6 A-YERINE-GEC (H-120)
    for (const auto& sv : voice)   // 3.7 X-GIRIS (H-106)
      if (sv.first == s.idx) t.voice = int(sv.second);
    v.push_back(std::move(t));
  }
  return v;
}

std::optional<uint8_t> Lobby::Room::rejoin_aid(uint8_t slot) const {
  bool host = false;
  for (const auto& p : players) host = host || (p.slot == slot && p.is_host);
  if ((match_parent && *match_parent == slot) || (!hostmig && host)) return uint8_t(0);
  auto a = aids.find(slot);
  if (a == aids.end() || a->second == 0) return std::nullopt;
  return a->second;
}

// RJ-SES (lobby_spect.rs spect_voice): the voice seats of the stations that play the running match without a lobby seat: a
// returning station whose seat left `players` on its own slot; a newcomer the relay named ("taken") on the lowest slot no player,
// no seat with a return key and no earlier newcomer uses. Plain spectators get none.
std::vector<std::pair<uint8_t, uint8_t>> Lobby::Room::spect_voice() const {
  std::vector<std::pair<uint8_t, uint8_t>> out;
  if (!in_game) return out;
  auto seated = [&](uint8_t v) {
    for (const auto& p : players)
      if (p.slot == int(v)) return true;
    return false;
  };
  auto used = [&](uint8_t v) {
    for (const auto& o : out)
      if (o.second == v) return true;
    return false;
  };
  for (const auto& sp : specs)
    if (sp.rejoin && sp.rejoin->first < 8 && !seated(sp.rejoin->first) && !used(sp.rejoin->first)) out.emplace_back(sp.idx, sp.rejoin->first);
  for (const auto& sp : specs) {
    if (!sp.take || !sp.take_aid) continue;
    for (uint8_t v = 0; v < 8; ++v) {
      if (!seated(v) && !rejoin_keys.count(v) && !used(v)) {
        out.emplace_back(sp.idx, v);
        break;
      }
    }
  }
  return out;
}

std::vector<std::pair<uint8_t, std::string>> Lobby::Room::spect_voice_members() const {
  std::vector<std::pair<uint8_t, std::string>> out;
  for (const auto& sv : spect_voice())
    for (const auto& sp : specs)
      if (sp.idx == sv.first) out.emplace_back(sv.second, voice_key_of(voice_secret, sv.second, sp.token));
  return out;
}

// lobby_spect.rs spect_answer (+ extend_spect's Spectating.rejoin): the Spectating line of registration i, serde's shape
LobbyResponse Lobby::spect_answer(uint64_t now, const Room& room, size_t i, bool points) const {
  const Room::Spectator& s = room.specs[i];
  Value view = Value::object();
  view.set("room_name", room.room_name);
  view.set("in_game", room.in_game);
  Value players = Value::array();
  for (const auto& p : room.players) {
    Value o = Value::object();
    o.set("name", p.name);
    if (room.in_game) {
      auto a = room.aids.find(static_cast<uint8_t>(p.slot));
      if (a != room.aids.end()) o.set("aid", int(a->second));
    }
    players.push(std::move(o));
  }
  view.set("players", std::move(players));
  view.set("spectators", int(room.spect_count()));   // 3.6 DURUM-LANSRV: the uploader registration is no spectator
  view.set("spectators_max", int(SPECT_PER_ROOM));
  const char* state = "waiting";
  if (room.in_game && s.unwatchable) {
    state = "unwatchable";
  } else if (room.in_game && s.ticket && room.relay_room && s.ticket->second == *room.relay_room) {
    state = "ticket";
  }
  view.set("state", state);
  if (room.in_game && room.started) view.set("match_age_s", int64_t((now - std::min(now, *room.started)) / 1000000));
  if (points) view.set("points", true);   // 3.7 Y-NOKTA (lobby_seed.rs seed_host, SpectView.points): only in a SeedHost answer
  if (room.turbo) view.set("turbo", int(*room.turbo));   // 3.7 M-PARTI2 (lobby_spect.rs spect_view): the room's turbo bomb, absent = off
  if (room.cush) view.set("cush", int(*room.cush));   // 3.7 X-GIRIS (H-222, lobby_spect.rs spect_view): absent = "Oyuncu"
  Value body = Value::object();
  body.set("room_id", room.room_id);
  body.set("spect", int(s.idx));
  body.set("spect_token", s.token);
  body.set("view", std::move(view));
  if (s.ticket && room.in_game && room.relay_room && s.ticket->second == *room.relay_room) {
    Value l = Value::object();
    l.set("ticket", s.ticket->first.encode());
    l.set("relay_room", uint32_t(s.ticket->second));
    body.set("launch", std::move(l));
  } else {
    body.set("launch", Value(nullptr));
  }
  // REJOIN-1 (extend_spect): a returning station's seat and its current key
  if (cfg.rejoin && s.rejoin) {
    Value rj = Value::object();
    rj.set("slot", int(s.rejoin->first));
    rj.set("aid", int(s.rejoin->second));
    auto k = room.rejoin_keys.find(s.rejoin->first);
    rj.set("key", k == room.rejoin_keys.end() ? std::string() : k->second);
    body.set("rejoin", std::move(rj));
  }
  // RJ-SES (extend_spect's Spectating.voice): a returning station / live newcomer without a lobby seat: its voice seat and key
  if (cfg.rejoin) {
    for (const auto& sv : room.spect_voice()) {
      if (sv.first != s.idx) continue;
      Value v = Value::object();
      v.set("slot", int(sv.second));
      v.set("voice_key", voice_key_of(room.voice_secret, sv.second, s.token));
      body.set("voice", std::move(v));
      break;
    }
  }
  // 3.6 D-KUCUK H-341 (extend_spect's Spectating.bets): a returning station has no lobby seat to read the room from: the match's picks
  // and the players' lobby slots (view.players order) ride on its registration's answers (`--bets on`), after voice (the Rust twin's field order: rejoin, voice, bets)
  if (cfg.rejoin && cfg.bets && s.rejoin && room.in_game) {
    Value bj = Value::object();
    Value slots = Value::array();
    std::vector<blt2::app::BetWire> list;
    for (const auto& p : room.players) slots.push(Value(int(p.slot)));
    // (the returning station's own seat is usually NOT among them: the lobby dropped its member while it was away; `rejoin.slot` names
    // it, its own picks are listed too)
    for (const auto& b : room.bets) {
      bool seated = s.rejoin && b.slot == int(s.rejoin->first);
      for (const auto& p : room.players) seated = seated || p.slot == b.slot;
      if (seated) list.push_back(b);
    }
    bj.set("slots", std::move(slots));
    bj.set("list", blt2::app::bets_value(list));
    body.set("bets", std::move(bj));
  }
  Value top = Value::object();
  top.set("Spectating", std::move(body));
  LobbyResponse r;
  r.resp.kind = ServerResponse::Kind::Spectating;
  r.resp.raw = blt2::app::json::dump(top);
  return r;
}

// 3.6 D-KUCUK H-341 (lobby_spect.rs rejoin_bettor): the registration of a returning station of `slot` that `tok` is the token of
std::optional<size_t> Lobby::rejoin_bettor(const std::string& room_id, uint8_t slot, const std::optional<std::string>& tok) const {
  if (!tok || !cfg.rejoin) return std::nullopt;
  auto it = rooms_.find(room_id);
  if (it == rooms_.end()) return std::nullopt;
  const Room& room = it->second;
  for (size_t i = 0; i < room.specs.size(); ++i)
    if (room.specs[i].rejoin && room.specs[i].rejoin->first == slot && ct_eq_s(room.specs[i].token, *tok)) return i;
  return std::nullopt;
}

// lobby_spect.rs spect_on_start + rejoin_on_start (StartGame, right after the relay room exists)
void Lobby::spect_on_start(Room& room, uint8_t parent, const std::optional<std::string>& engine) {
  room.match_watch.reset();
  for (auto& s : room.specs) {
    s.ticket.reset();
    s.unwatchable = true;
  }
  room.rejoin_keys.clear();
  const bool on = spect_store();
  if (!on || !relay_ || !room.relay_room) return;
  auto w = room.watch.find(parent);
  int e = -1;
  if (engine)
    for (int k = 0; k < 3; ++k)
      if (*engine == ENGINES[k]) e = k;
  if (w == room.watch.end() || e < 0) return;
  auto w8 = watch8(w->second);
  if (!w8) return;
  relay_->set_spect(*room.relay_room, *w8, static_cast<uint8_t>(e));
  // 3.7 P-YEREL-LANSRV (REPLAY-SIMID): the parent's sim8 keys the recorded match ("sim8"); a parent that sent none: watch8
  if (auto s = room.sim.find(parent); s != room.sim.end())
    if (auto s8 = watch8(s->second)) relay_->set_spect_sim(*room.relay_room, *s8);
  // (a LAN room never has a plain spectator to give a ticket here: SpectateRoom is refused); 3.7 P-LANCAST: the owner's cast
  // registration of this watch gets its ticket (lobby_spect.rs spect_on_start: every registration of the parent's watch)
  for (auto& s : room.specs) {
    if (!s.cast || s.watch != w->second) continue;
    wmnet::Ticket t;
    if (!random_ticket(&t)) continue;   // R-2: without an OS source the cast misses this match
    relay_->add_spectator(*room.relay_room, s.idx, t);
    s.ticket = std::make_pair(t, *room.relay_room);
    s.unwatchable = false;
  }
  room.match_watch = w->second;
  // REJOIN-1: a return key for every real player of a watchable match
  if (!cfg.rejoin) return;
  for (const auto& p : room.players) {
    const uint8_t s = static_cast<uint8_t>(p.slot);
    if (room.is_virtual(s)) continue;
    std::string tok;
    if (random_token(&tok)) room.rejoin_keys[s] = tok;   // R-2: without an OS source the seat gets no key
  }
}

void Lobby::spect_prune(uint64_t now, Room& room) {
  room.specs.erase(std::remove_if(room.specs.begin(), room.specs.end(),
                                  [&](const Room::Spectator& s) {
                                    const bool alive = now - std::min(now, s.last_poll) < SPECT_POLL_TIMEOUT_US;
                                    if (!alive && s.ticket && relay_) relay_->remove_spectator(s.ticket->second, s.idx);
                                    return !alive;
                                  }),
                   room.specs.end());
}

// 3.5 BOT-2 (lobby_spect.rs take_room, BOT-1): SpectateRoom mode "take": a newcomer for a computer player's seat of the
// running match: a returning-station-like registration (AddRejoiner with spect::TAKE_AID; its ticket at once). Refusals in
// the Rust order: TAKE_OFF (the server's --takeover off), SPECT_BAD (malformed watch), the join rate, SPECT_NOT_FOUND,
// TAKE_OFF (the room: a player's app without `take`, a host statue, no running watchable match), SPECT_BUILD, TAKE_NONE
// (the parent reported no free computer seat), SPECT_FULL, SPECT_SERVER_FULL; R-2: no OS random = refused, nothing changes.
LobbyResponse Lobby::take_room(uint64_t now, const LobbyRequest& lr, Ip4 peer) {
  const ClientRequest& req = lr.req;
  if (!cfg.takeover || !cfg.rejoin || !spect_store()) return err_code(ERR_TAKE_OFF, "TAKE_OFF");
  const std::string watch = req.watch.value_or(std::string());
  if (!watch_valid(watch)) return lobby_error(ERR_SPECT_BAD);
  if (!rate_ok(now, false, peer)) {
    ++abuse.join_limited;
    return lobby_error(ERR_JOIN_RATE);
  }
  size_t total = 0;
  for (const auto& kv : rooms_) total += kv.second.specs.size();
  auto it = rooms_.find(req.room_id);
  if (it == rooms_.end()) return err_code(ERR_SPECT_NOT_FOUND, "SPECT_NOT_FOUND");
  Room& room = it->second;
  if (!room.take_ok()) return err_code(ERR_TAKE_OFF, "TAKE_OFF");
  const uint32_t rr = room.relay_room.value_or(0);
  if (!room.match_watch || *room.match_watch != watch) return err_code(ERR_SPECT_BUILD, "SPECT_BUILD");
  if (auto c = room.com_free(); c && *c == 0) return err_code(ERR_TAKE_NONE, "TAKE_NONE");
  if (room.specs.size() >= SPECT_PER_ROOM) return err_code(ERR_SPECT_FULL, "SPECT_FULL");
  if (total >= SPECT_PER_SERVER) return err_code(ERR_SPECT_SERVER_FULL, "SPECT_SERVER_FULL");
  uint8_t idx = 0;
  for (uint8_t c = 0; c < SPECT_PER_ROOM; ++c) {
    bool used = false;
    for (const auto& s : room.specs) used = used || s.idx == c;
    if (!used) {
      idx = c;
      break;
    }
  }
  std::string tok;
  wmnet::Ticket t;
  if (!random_ticket(&t) || !random_token(&tok)) return lobby_error(ERR_NO_RANDOM);   // R-2: every random value first
  std::string name = clean_name(req.player_name);
  // 3.6 A-YERINE-GEC (H-119): renamed "Bomber<seat>" once the relay names its seat; 3.7 X-ODA (H-249): no number while it waits
  const bool unnamed = name.empty();
  if (unnamed) name = "Bomber";
  Room::Spectator sp;
  sp.idx = idx;
  sp.name = name;
  sp.unnamed = unnamed;
  sp.token = tok;
  sp.watch = watch;
  sp.last_poll = now;
  sp.take = true;
  if (relay_) {
    relay_->add_rejoiner(rr, idx, t, kTakeAid);
    sp.ticket = std::make_pair(t, rr);
  }
  room.specs.push_back(std::move(sp));
  std::stable_sort(room.specs.begin(), room.specs.end(),
                   [](const Room::Spectator& a, const Room::Spectator& b) { return a.idx < b.idx; });
  size_t i = 0;
  for (; i < room.specs.size(); ++i)
    if (room.specs[i].idx == idx) break;
  return spect_answer(now, room, i);
}

// 3.5 BOT-2 (lobby_spect.rs take_poll, BOT-1): PollRoom.com of the match parent (the running match's computer seats as
// its game shows them); anyone else's report is ignored.
void Lobby::take_poll(const std::string& room_id, uint8_t slot, const LobbyRequest& lr) {
  if (!cfg.takeover || (!lr.com && !lr.free)) return;
  auto it = rooms_.find(room_id);
  if (it == rooms_.end()) return;
  Room& room = it->second;
  std::optional<uint8_t> parent = room.match_parent;
  if (!parent)
    for (const auto& p : room.players)
      if (p.is_host) {
        parent = static_cast<uint8_t>(p.slot);
        break;
      }
  if (room.in_game && parent && *parent == slot) {
    if (lr.com) room.com = *lr.com;
    if (lr.free) room.free = *lr.free;   // 3.5 GEC-1
  }
}

LobbyResponse Lobby::spect_request(uint64_t now, const LobbyRequest& lr, Ip4 peer) {
  const ClientRequest& req = lr.req;
  using K = ClientRequest::Kind;
  auto find = [&](const std::string& room_id, uint8_t sp, const std::string& tok) -> std::optional<size_t> {
    auto it = rooms_.find(room_id);
    if (it == rooms_.end()) return std::nullopt;
    for (size_t i = 0; i < it->second.specs.size(); ++i)
      if (it->second.specs[i].idx == sp) return ct_eq_s(tok, it->second.specs[i].token) ? std::optional<size_t>(i) : std::nullopt;
    return std::nullopt;
  };
  auto registered = [&](const std::string& room_id, uint8_t sp) {
    auto it = rooms_.find(room_id);
    if (it == rooms_.end()) return false;
    for (const auto& s : it->second.specs)
      if (s.idx == sp) return true;
    return false;
  };
  if (lr.seed_req != LobbyRequest::SeedReq::None) return seed_request(now, lr);   // 3.6 DURUM-LANSRV
  if (lr.cast_req == LobbyRequest::CastReq::Other) return err_code(ERR_CAST_OFF, "CAST_OFF");   // 3.7 P-LANCAST
  if (lr.cast_req == LobbyRequest::CastReq::Host) return cast_host(now, lr);
  switch (req.kind) {
    case K::SpectateRoom:
      // 3.5 BOT-2 (BOT-1): mode "take" = a newcomer for a computer seat (take_room)
      if (req.spect_mode == "take") {
        // 3.6 DURUM-LANSRV (lobby.rs): a newcomer that asks for the round-start state (only where the parent sends it)
        if (lr.seed && cfg.seed)
          if (auto e = seed_check_room(req.room_id)) return *e;
        LobbyResponse r = take_room(now, lr, peer);
        if (lr.seed) seed_mark(req.room_id, r, kSeedAsked);
        return r;
      }
      // spectate_room: only a dedicated server with --spectate on has spectators
      return err_code(ERR_SPECT_OFF, "SPECT_OFF");
    case K::PollSpectate: {
      if (!spect_store()) return err_code(ERR_SPECT_OFF, "SPECT_OFF");
      const uint8_t sp = static_cast<uint8_t>(req.spect);
      auto i = find(req.room_id, sp, req.spect_token);
      if (!i) {
        if (auto k = kicked_answer(req.room_id, req.spect_token)) return *k;   // 3.6 KATIL-1: a returning station the host kicked again
        if (registered(req.room_id, sp)) ++abuse.unauthorized;
        return err_code(ERR_SPECT_NOT_FOUND, "SPECT_NOT_FOUND");
      }
      Room& room = rooms_.at(req.room_id);
      room.specs[*i].last_poll = now;
      return spect_answer(now, room, *i);
    }
    case K::LeaveSpectate: {
      if (!spect_store()) return err_code(ERR_SPECT_OFF, "SPECT_OFF");
      const uint8_t sp = static_cast<uint8_t>(req.spect);
      LobbyResponse left;
      left.resp.kind = ServerResponse::Kind::LeftRoom;
      if (!registered(req.room_id, sp)) return left;
      auto i = find(req.room_id, sp, req.spect_token);
      if (!i) {
        ++abuse.unauthorized;
        return err_code(ERR_SPECT_NOT_FOUND, "SPECT_NOT_FOUND");
      }
      Room& room = rooms_.at(req.room_id);
      const Room::Spectator s = room.specs[*i];
      room.specs.erase(room.specs.begin() + static_cast<long>(*i));
      // 3.7 N-HOSTDONUS (N-DONUS REV-1; lobby_spect.rs leave_spectate): a returned player that leaves its seat again on purpose
      // (a 3.6 app names no reason) has left, as at its first leave; any other end of its view is a drop
      if (s.rejoin) {
        // 3.7 N-CILA (KI-4): its session may have ended a moment before this request
        const auto held = [&](const std::map<uint8_t, std::string>& m) {
          const auto dr = m.find(s.idx);
          return dr != m.end() && dr->second == s.token;
        };
        if ((held(room.driving) || held(room.drove)) && (!lr.end || *lr.end == "gave_up" || *lr.end == "user"))
          room.left.insert(s.rejoin->first);
      }
      if (s.ticket && relay_) relay_->remove_spectator(s.ticket->second, s.idx);
      // 3.7 N-DONUS (lobby_spect.rs leave_spectate's spect_leave event): the LAN server has no event log; one line on stderr
      // (the hosting app's log) names who left and why
      std::fprintf(stderr, "[lansrv] spect_leave room %s spect %u%s%s%s end %s\n", req.room_id.c_str(), unsigned(s.idx),
                   s.rejoin ? " slot " : "", s.rejoin ? std::to_string(unsigned(s.rejoin->first)).c_str() : "", s.take ? " take" : "",
                   lr.end ? lr.end->c_str() : "-");
      return left;
    }
    case K::RejoinRoom: {
      if (!spect_store()) return err_code(ERR_REJOIN_OFF, "REJOIN_OFF");
      const std::string watch = req.watch.value_or(std::string());
      const std::string& key = req.rejoin_key;
      if (!watch_valid(watch) || key.size() != 32) return err_code(ERR_REJOIN_DENIED, "REJOIN_DENIED");
      if (!rate_ok(now, false, peer)) {
        ++abuse.join_limited;
        return lobby_error(ERR_JOIN_RATE);
      }
      size_t total = 0;
      for (const auto& kv : rooms_) total += kv.second.specs.size();
      auto it = rooms_.find(req.room_id);
      if (it == rooms_.end()) return err_code(ERR_REJOIN_ENDED, "REJOIN_ENDED");
      Room& room = it->second;
      const uint8_t slot = static_cast<uint8_t>(req.slot);
      auto cur = room.rejoin_keys.find(slot);
      if (cur == room.rejoin_keys.end()) return err_code(ERR_REJOIN_ENDED, "REJOIN_ENDED");
      if (!ct_eq_s(key, cur->second)) {
        ++abuse.unauthorized;
        return err_code(ERR_REJOIN_DENIED, "REJOIN_DENIED");
      }
      if (!room.relay_room || !room.in_game || !room.match_watch) return err_code(ERR_REJOIN_ENDED, "REJOIN_ENDED");
      const uint32_t rr = *room.relay_room;
      if (*room.match_watch != watch) return err_code(ERR_SPECT_BUILD, "SPECT_BUILD");
      if (!room.rejoin_seat_dropped(slot)) return err_code(ERR_REJOIN_LIVE_SEAT, "REJOIN_LIVE_SEAT");
      const auto aid = room.rejoin_aid(slot);
      if (!aid) return err_code(ERR_REJOIN_ENDED, "REJOIN_ENDED");
      // an older returning station of this seat is replaced (its ticket goes; the relay ends its session and drive)
      std::optional<size_t> old;
      for (size_t i = 0; i < room.specs.size(); ++i)
        if (room.specs[i].rejoin && room.specs[i].rejoin->first == slot) {
          old = i;
          break;
        }
      const size_t replacing = old ? 1 : 0;
      if (room.specs.size() - replacing >= SPECT_PER_ROOM) return err_code(ERR_SPECT_FULL, "SPECT_FULL");
      if (total - replacing >= SPECT_PER_SERVER) return err_code(ERR_SPECT_SERVER_FULL, "SPECT_SERVER_FULL");
      // R-2: every random value first (a refusal changes nothing)
      std::string next_key, tok;
      wmnet::Ticket t;
      if (!random_token(&next_key) || !random_token(&tok) || !random_ticket(&t)) return lobby_error(ERR_NO_RANDOM);
      uint8_t idx = 0;
      if (old) {
        idx = room.specs[*old].idx;
        room.specs.erase(room.specs.begin() + static_cast<long>(*old));
      } else {
        for (uint8_t c = 0; c < SPECT_PER_ROOM; ++c) {
          bool used = false;
          for (const auto& s : room.specs) used = used || s.idx == c;
          if (!used) {
            idx = c;
            break;
          }
        }
      }
      // the key is spent: a new one for the next return
      room.rejoin_keys[slot] = next_key;
      std::string name = "Oyuncu" + std::to_string(unsigned(slot) + 1);
      if (auto kn = room.kicked_names.find(slot); kn != room.kicked_names.end()) name = kn->second;   // 3.6 KATIL-1: the kicked player keeps its name
      for (const auto& p : room.players)
        if (p.slot == slot) {
          name = p.name;
          break;
        }
      Room::Spectator sp;
      sp.idx = idx;
      sp.name = name;
      sp.token = tok;
      sp.watch = watch;
      sp.last_poll = now;
      sp.rejoin = std::make_pair(slot, *aid);
      sp.peer = peer;   // 3.6 KATIL-1
      if (relay_) {
        relay_->add_rejoiner(rr, idx, t, *aid);
        sp.ticket = std::make_pair(t, rr);
      }
      room.specs.push_back(std::move(sp));
      std::stable_sort(room.specs.begin(), room.specs.end(),
                       [](const Room::Spectator& a, const Room::Spectator& b) { return a.idx < b.idx; });
      size_t i = 0;
      for (; i < room.specs.size(); ++i)
        if (room.specs[i].idx == idx) break;
      LobbyResponse ans = spect_answer(now, room, i);
      // 3.6 DURUM-LANSRV: a player returning to its own seat gets the state without a question (ruling 287 item 2)
      if (lr.seed) seed_mark(req.room_id, ans, kSeedOwn);
      return ans;
    }
    default:
      return lobby_error("Gecersiz istek.");
  }
}

// ------------------------------------------------------------------ 3.6 DURUM-LANSRV (lobby_seed.rs, function for function)

size_t Lobby::Room::spect_count() const {
  size_t n = 0;
  for (const auto& s : specs) n += s.seed != kSeedHost && !s.cast;   // 3.7 P-LANCAST: nor the cast registration
  return n;
}

// lobby_seed.rs state_word (lobby_spect.rs spect_event's "seed_" branch): the relay's "seed_<x>" state as the lobby's word
// (JoinAsk.state); nullptr = not a seed state
const char* seed_state_word(const std::string& relay_state) {
  if (relay_state.compare(0, 5, "seed_") != 0) return nullptr;
  const std::string x = relay_state.substr(5);
  for (const char* w : {"granted", "sent", "ready", "done", "missed", "failed", "refused"})
    if (x == w) return w;
  return "cancel";
}

// lobby_seed.rs seed_parent: the match parent of `room_id` may act with (slot, token): nullopt and *rr, else the refusal
std::optional<LobbyResponse> Lobby::seed_parent(const std::string& room_id, uint8_t slot, const std::optional<std::string>& tok,
                                                uint32_t* rr) {
  if (!cfg.seed || !cfg.rejoin || !spect_store()) return err_code(ERR_SEED_OFF, "SEED_OFF");
  auto it = rooms_.find(room_id);
  if (it == rooms_.end()) return lobby_error("Oda bulunamadi.");
  const Room& room = it->second;
  if (!check_token(room, slot, tok)) {
    ++abuse.unauthorized;
    return lobby_error("Yetkisiz istek.");
  }
  std::optional<uint8_t> parent = room.match_parent;
  if (!parent)
    for (const auto& p : room.players)
      if (p.is_host) {
        parent = static_cast<uint8_t>(p.slot);
        break;
      }
  if (room.in_game && room.relay_room && parent && *parent == slot && !(room.hostmig && room.match_host_statue)) {
    *rr = *room.relay_room;
    return std::nullopt;
  }
  return err_code(ERR_SEED_NOT_PARENT, "SEED_NOT_PARENT");
}

// lobby_seed.rs seed_state: SeedState {room_id, joins: [{spect, name, state, ret?}]} (serde's shape and order)
LobbyResponse seed_state_response(const std::string& room_id, const std::vector<SeedJoin>& joins) {
  Value arr = Value::array();
  for (const auto& x : joins) {
    Value j = Value::object();
    j.set("spect", int(x.spect));
    j.set("name", x.name);
    j.set("state", x.state);
    if (x.ret) j.set("ret", true);
    arr.push(std::move(j));
  }
  Value body = Value::object();
  body.set("room_id", room_id);
  body.set("joins", std::move(arr));
  Value top = Value::object();
  top.set("SeedState", std::move(body));
  LobbyResponse r;
  r.resp.kind = ServerResponse::Kind::Spectating;   // a raw line (the app's ServerResponse has no SeedState)
  r.resp.raw = blt2::app::json::dump(top);
  return r;
}

LobbyResponse Lobby::seed_state_answer(const std::string& room_id) const {
  std::vector<SeedJoin> joins;
  if (auto it = rooms_.find(room_id); it != rooms_.end())
    for (const auto& s : it->second.specs)
      if (s.seed == kSeedAsked || s.seed == kSeedOwn) joins.push_back(SeedJoin{s.idx, s.name, s.seed_state, s.seed == kSeedOwn});
  return seed_state_response(room_id, joins);
}

// lobby_seed.rs seed_host / seed_poll / join_answer
LobbyResponse Lobby::seed_request(uint64_t now, const LobbyRequest& lr) {
  const ClientRequest& req = lr.req;
  const uint8_t slot = static_cast<uint8_t>(req.slot);
  uint32_t rr = 0;
  if (auto e = seed_parent(req.room_id, slot, req.player_token, &rr)) return *e;
  Room& room = rooms_.at(req.room_id);
  if (lr.seed_req == LobbyRequest::SeedReq::Poll) return seed_state_answer(req.room_id);
  if (lr.seed_req == LobbyRequest::SeedReq::Answer) {
    Room::Spectator* s = nullptr;
    for (auto& x : room.specs)
      if (x.idx == lr.seed_spect && x.seed == kSeedAsked && x.seed_state == "asked") s = &x;
    if (!s) return err_code(ERR_SEED_NOT_ASKED, "SEED_NOT_ASKED");
    s->seed_state = lr.seed_accept ? "granted" : "refused";
    if (relay_) relay_->seed_answer(rr, lr.seed_spect, lr.seed_accept);
    return seed_state_answer(req.room_id);
  }
  // SeedHost
  const std::string watch = req.watch.value_or(std::string());
  if (!watch_valid(watch) || !watch8(watch)) return err_code(ERR_SPECT_BUILD, "SPECT_BUILD");
  if (!room.match_watch || *room.match_watch != watch) return err_code(ERR_SPECT_BUILD, "SPECT_BUILD");
  // R-2: every random value first (lobby_seed.rs token() / Ticket::random() cannot fail; here a refusal changes nothing)
  std::string tok;
  wmnet::Ticket t;
  if (!random_token(&tok) || !random_ticket(&t)) return lobby_error(ERR_NO_RANDOM);
  // a newer SeedHost replaces the older one
  for (size_t i = 0; i < room.specs.size(); ++i) {
    if (room.specs[i].seed != kSeedHost) continue;
    const Room::Spectator old = room.specs[i];
    room.specs.erase(room.specs.begin() + static_cast<long>(i));
    if (old.ticket && relay_) relay_->remove_spectator(old.ticket->second, old.idx);
    break;
  }
  if (room.specs.size() >= SPECT_PER_ROOM) return err_code(ERR_SPECT_FULL, "SPECT_FULL");
  uint8_t idx = 0;
  for (uint8_t c = 0; c < SPECT_PER_ROOM; ++c) {
    bool used = false;
    for (const auto& s : room.specs) used = used || s.idx == c;
    if (!used) {
      idx = c;
      break;
    }
  }
  Room::Spectator sp;
  sp.idx = idx;
  sp.token = tok;
  sp.watch = watch;
  sp.last_poll = now;
  sp.seed = kSeedHost;
  if (relay_) {
    relay_->add_spectator(rr, idx, t);
    relay_->seed_role(rr, idx, kSeedHost);
    sp.ticket = std::make_pair(t, rr);
  }
  room.specs.push_back(std::move(sp));
  std::stable_sort(room.specs.begin(), room.specs.end(),
                   [](const Room::Spectator& a, const Room::Spectator& b) { return a.idx < b.idx; });
  size_t i = 0;
  for (; i < room.specs.size(); ++i)
    if (room.specs[i].idx == idx) break;
  // 3.7 Y-NOKTA (lobby_seed.rs G-SUNUCU-NOKTA, Y-LANESIT): the server keeps round points: the uploader may send its replay points
  return spect_answer(now, room, i, cfg.replay_points);
}

// lobby_seed.rs seed_check_room: a `seed` SpectateRoom "take": the room's parent must have registered its uploader
std::optional<LobbyResponse> Lobby::seed_check_room(const std::string& room_id) const {
  if (!cfg.rejoin || !spect_store()) return err_code(ERR_SEED_OFF, "SEED_OFF");
  auto it = rooms_.find(room_id);
  bool ok = false;
  if (it != rooms_.end() && it->second.in_game)
    for (const auto& s : it->second.specs) ok = ok || s.seed == kSeedHost;
  if (ok) return std::nullopt;
  return err_code(ERR_SEED_NO_HOST, "SEED_NO_HOST");
}

// lobby_seed.rs seed_mark: after a successful `seed` take / RejoinRoom the registration of the answer gets seed role `role`
// (ASKED waits for the parent; OWN is granted at the relay at once). Nothing with seed off or without an uploader.
void Lobby::seed_mark(const std::string& room_id, const LobbyResponse& answer, uint8_t role) {
  if (!cfg.seed || answer.resp.kind != ServerResponse::Kind::Spectating) return;
  Value v;
  if (!blt2::app::json::parse(answer.resp.raw, v, nullptr)) return;
  const Value* body = v.find("Spectating");
  if (!body || !body->find("spect")) return;
  const int64_t spect = (*body)["spect"].as_int(-1);
  auto it = rooms_.find(room_id);
  if (it == rooms_.end()) return;
  Room& room = it->second;
  bool host = false;
  for (const auto& s : room.specs) host = host || s.seed == kSeedHost;
  if (!host) return;
  for (auto& s : room.specs) {
    if (int64_t(s.idx) != spect) continue;
    s.seed = role;
    s.seed_state = role == kSeedOwn ? "granted" : "asked";
    if (s.ticket && relay_) relay_->seed_role(s.ticket->second, s.idx, role);
    break;
  }
}

// ------------------------------------------------------------------ 3.7 P-LANCAST (lobby_cast.rs cast_host, function for function)

LobbyResponse Lobby::cast_host(uint64_t now, const LobbyRequest& lr) {
  const ClientRequest& req = lr.req;
  if (!spect_store()) return err_code(ERR_CAST_OFF, "CAST_OFF");
  auto it = rooms_.find(req.room_id);
  if (it == rooms_.end()) return lobby_error("Oda bulunamadi.");
  Room& room = it->second;
  const uint8_t slot = static_cast<uint8_t>(req.slot);
  if (!check_token(room, slot, req.player_token)) {
    ++abuse.unauthorized;
    return lobby_error("Yetkisiz istek.");
  }
  std::optional<uint8_t> owner;
  for (const auto& p : room.players)
    if (p.is_host) {
      owner = static_cast<uint8_t>(p.slot);
      break;
    }
  if (owner != slot) return err_code(ERR_CAST_NOT_HOST, "CAST_NOT_HOST");
  // a newer CastHost replaces the older registration (and off removes it)
  for (size_t i = 0; i < room.specs.size(); ++i) {
    if (!room.specs[i].cast) continue;
    const Room::Spectator old = room.specs[i];
    room.specs.erase(room.specs.begin() + static_cast<long>(i));
    if (old.ticket && relay_) relay_->remove_spectator(old.ticket->second, old.idx);
    break;
  }
  if (!lr.cast_on) {
    LobbyResponse r;
    r.resp.kind = ServerResponse::Kind::LeftRoom;
    return r;
  }
  const std::string watch = req.watch.value_or(std::string());
  if (!watch_valid(watch) || !watch8(watch)) return err_code(ERR_SPECT_BUILD, "SPECT_BUILD");
  if (room.specs.size() >= SPECT_PER_ROOM) return err_code(ERR_SPECT_FULL, "SPECT_FULL");
  // R-2: every random value first (the Rust token() / Ticket::random() cannot fail; here a refusal changes nothing)
  std::string tok;
  wmnet::Ticket t;
  if (!random_token(&tok) || !random_ticket(&t)) return lobby_error(ERR_NO_RANDOM);
  uint8_t idx = 0;
  for (uint8_t c = 0; c < SPECT_PER_ROOM; ++c) {
    bool used = false;
    for (const auto& s : room.specs) used = used || s.idx == c;
    if (!used) {
      idx = c;
      break;
    }
  }
  Room::Spectator sp;
  sp.idx = idx;
  sp.token = tok;
  sp.watch = watch;
  sp.last_poll = now;
  sp.cast = true;
  // a match of this watch runs now: the ticket at once (the owner turned the cast on mid-match)
  if (room.in_game && room.relay_room && room.match_watch && *room.match_watch == watch && relay_) {
    relay_->add_spectator(*room.relay_room, idx, t);
    sp.ticket = std::make_pair(t, *room.relay_room);
  }
  room.specs.push_back(std::move(sp));
  std::stable_sort(room.specs.begin(), room.specs.end(),
                   [](const Room::Spectator& a, const Room::Spectator& b) { return a.idx < b.idx; });
  size_t i = 0;
  for (; i < room.specs.size(); ++i)
    if (room.specs[i].idx == idx) break;
  return spect_answer(now, room, i);
}

}  // namespace lansrv
