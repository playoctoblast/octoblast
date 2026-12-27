// app20/lansrv/src/lobby_private.cpp -- 3.5 SEC-8: private rooms and the host kick (twin of net/blt2-net/src/lobby_private.rs; see
// the header comment of lobby.h and docs/v35/SEC-8.md). Same refusals, same JSON, same limits.
#include <algorithm>

#include "lobby.h"
#include "rng.h"

namespace lansrv {

const char* const ERR_ROOM_CODE = "Oda kodu gerekli ya da yanlis.";
const char* const ERR_CODE_RATE = "Cok fazla yanlis kod; biraz bekleyip tekrar dene.";
const char* const ERR_KICKED = "Oda sahibi seni odadan cikardi.";
const char* const ERR_KICK_BANNED = "Bu odadan cikarildin ve geri donemezsin.";
const char* const ERR_KICK_NOT_HOST = "Sadece oda sahibi oyuncu cikarabilir!";
const char* const ERR_KICK_BAD = "Bu oyuncu cikarilamaz.";
const char* const PRIVATE_ROOM_NAME = "Ozel oda";

namespace {
const char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   // 32 symbols: no 0, 1, I, O (proto/lobby.rs ROOM_CODE_ALPHABET)

bool ct_eq_bytes(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  unsigned char acc = 0;
  for (size_t i = 0; i < a.size(); ++i) acc |= static_cast<unsigned char>(a[i] ^ b[i]);
  return acc == 0;
}

void guard_refill(std::pair<double, uint64_t>* b, uint64_t now) {
  if (b->second == 0) {
    b->first = CODE_BURST;
  } else {
    const double dt = static_cast<double>(now > b->second ? now - b->second : 0) / 1e6;
    b->first = std::min(b->first + dt * CODE_PER_S, CODE_BURST);
  }
  b->second = std::max<uint64_t>(now, 1);
}
}  // namespace

LobbyResponse lobby_error_code(const std::string& m, const char* code) {
  LobbyResponse r = lobby_error(m);
  r.error_code = std::string(code);
  return r;
}

const char* private_error_code(const std::string& message) {
  if (message == ERR_ROOM_CODE) return "ROOM_CODE";
  if (message == ERR_CODE_RATE) return "ROOM_CODE_RATE";
  if (message == ERR_KICKED) return "KICKED";
  if (message == ERR_KICK_BANNED) return "KICK_BANNED";
  return nullptr;
}

bool new_room_code(std::string* out) {
  uint8_t b[ROOM_CODE_LEN];
  if (!os_random(b, sizeof b)) return false;
  out->clear();
  for (uint8_t x : b) out->push_back(kAlphabet[x & 31]);
  return true;
}

// ASCII letters and digits only, upper case, at most 16 (lobby_private.rs norm_code)
std::string norm_room_code(const std::string& s) {
  std::string o;
  for (unsigned char c : s) {
    if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - 'a' + 'A');
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
      if (o.size() >= 16) break;
      o.push_back(static_cast<char>(c));
    }
  }
  return o;
}

bool room_code_eq(const std::string& a, const std::string& b) { return ct_eq_bytes(a, b); }

// `nullopt` when the room is public or `given` is its code (a room that does not exist passes: the caller says "not found").
std::optional<LobbyResponse> Lobby::check_code(uint64_t now, const std::string& room_id, const std::optional<std::string>& given, Ip4 peer) {
  auto it = rooms_.find(room_id);
  if (it == rooms_.end() || !it->second.code) return std::nullopt;
  const std::string code = *it->second.code;
  const bool exempt = cfg.rate_exempt(peer);
  if (!exempt) {
    auto g = code_guard_.find(peer);
    if (g != code_guard_.end()) {
      guard_refill(&g->second, now);
      if (g->second.first < 1.0) {
        ++abuse.join_limited;
        return lobby_error_code(ERR_CODE_RATE, "ROOM_CODE_RATE");
      }
    }
  }
  if (given && room_code_eq(norm_room_code(*given), code)) return std::nullopt;
  if (!exempt) {
    if (code_guard_.size() >= CODE_GUARD_MAX && !code_guard_.count(peer)) {
      for (auto i = code_guard_.begin(); i != code_guard_.end();) {
        guard_refill(&i->second, now);
        i = i->second.first >= CODE_BURST ? code_guard_.erase(i) : std::next(i);
      }
      if (code_guard_.size() >= CODE_GUARD_MAX) code_guard_.clear();
    }
    auto& b = code_guard_[peer];   // (0, 0): full on first use
    guard_refill(&b, now);
    b.first = std::max(b.first - 1.0, 0.0);
  }
  return lobby_error_code(ERR_ROOM_CODE, "ROOM_CODE");
}

// 3.5 ODA-AT (lobby_private.rs check_kick_ban): an address the room banned (its KICK_BAN_AT-th kick) is refused
std::optional<LobbyResponse> Lobby::check_kick_ban(const std::string& room_id, Ip4 peer) const {
  auto it = rooms_.find(room_id);
  if (it == rooms_.end()) return std::nullopt;
  for (const auto& e : it->second.kick_count)
    if (e.first == peer && e.second >= KICK_BAN_AT) return lobby_error_code(ERR_KICK_BANNED, "KICK_BANNED");
  return std::nullopt;
}

std::optional<LobbyResponse> Lobby::kicked_answer(const std::string& room_id, const std::optional<std::string>& tok) const {
  auto it = rooms_.find(room_id);
  if (it == rooms_.end() || !tok) return std::nullopt;
  int hit = -1;   // constant time over the list, like lobby_private.rs
  for (const auto& k : it->second.kicked)
    if (ct_eq_bytes(*tok, k.first)) hit = k.second ? 1 : 0;
  if (hit < 0) return std::nullopt;
  return hit ? lobby_error_code(ERR_KICK_BANNED, "KICK_BANNED") : lobby_error_code(ERR_KICKED, "KICKED");
}

bool Lobby::token_was_kicked(const std::string& room_id, const std::optional<std::string>& tok) const {
  return kicked_answer(room_id, tok).has_value();
}

// KickPlayer (lobby_private.rs kick_player): the removal is a LeaveRoom's.
LobbyResponse Lobby::kick_player(uint64_t now, const std::string& room_id, uint8_t slot, const std::optional<std::string>& tok, uint8_t target) {
  return slot_op(now, room_id, slot, tok, [&](Room& room, uint8_t slot) -> std::optional<LobbyResponse> {
    bool is_host = false;
    for (const auto& p : room.players) is_host = is_host || (p.slot == slot && p.is_host);
    if (!is_host) return lobby_error(ERR_KICK_NOT_HOST);
    if (target == slot || room.is_virtual(target)) return lobby_error(ERR_KICK_BAD);
    // 3.6 KATIL-1 (lobby_private.rs kick_player): a seat the host kicked earlier in this match that came back ("Oyuna dön") has no lobby
    // seat, but its returning station plays it: the kick ends that registration
    auto pos = std::find_if(room.players.begin(), room.players.end(), [target](const LobbyPlayer& p) { return p.slot == target; });
    const auto ret = room.rejoiner_of(target);
    if (pos == room.players.end() && !ret) return lobby_error(ERR_KICK_BAD);
    const std::string name = pos != room.players.end() ? pos->name : ret->first;
    if (pos != room.players.end()) room.players.erase(pos);
    room.pings.erase(target);   // lcap_forget
    room.sess_rtt.erase(target);
    room.bets.erase(std::remove_if(room.bets.begin(), room.bets.end(), [target](const blt2::app::BetWire& b) { return b.slot == int(target); }),
                    room.bets.end());   // bets_forget
    room.last_seen.erase(target);
    // 3.5 ODA-AT (ruling 254): count the kick of this address in this room; the KICK_BAN_AT-th bans it
    bool banned = false;
    std::optional<Ip4> addr;
    auto pe = room.peers.find(target);
    if (pe != room.peers.end()) {
      addr = pe->second;
      room.peers.erase(pe);
    } else if (ret) {
      addr = ret->second;
    }
    if (addr && !ip4_is_loopback(*addr)) {
      auto kc = std::find_if(room.kick_count.begin(), room.kick_count.end(), [&](const std::pair<Ip4, uint8_t>& e) { return e.first == *addr; });
      uint8_t n = 1;
      if (kc != room.kick_count.end()) n = kc->second = static_cast<uint8_t>(kc->second < 255 ? kc->second + 1 : 255);
      else room.kick_count.emplace_back(*addr, 1);
      banned = n >= KICK_BAN_AT;
      while (room.kick_count.size() > KICK_COUNT_KEEP) {
        auto old = std::find_if(room.kick_count.begin(), room.kick_count.end(), [](const std::pair<Ip4, uint8_t>& e) { return e.second < KICK_BAN_AT; });
        room.kick_count.erase(old != room.kick_count.end() ? old : room.kick_count.begin());
      }
    }
    auto t = room.tokens.find(target);
    if (t != room.tokens.end()) {
      room.kicked.emplace_back(t->second, banned);
      while (room.kicked.size() > KICK_KEEP) room.kicked.erase(room.kicked.begin());
      room.tokens.erase(t);
    }
    if (ret) {
      const auto gone = room.kick_rejoiner(target, banned);   // 3.6 KATIL-1: its registration goes ...
      if (gone && gone->second && relay_) relay_->remove_spectator(*gone->second, gone->first);   // ... and the relay ends its session
    }
    if (room.in_game) room.kicked_names[target] = name;   // 3.6 KATIL-1: a return keeps the name
    if (banned) room.rejoin_keys.erase(target);   // 3.5 KATIL-35: kicks 1 and 2 keep the return key (net lobby_private.rs); the ban kick drops it (SEC-8B)
    room.caps.erase(target);
    room.push_chat("[Sistem] " + name + " oda sahibi tarafindan cikarildi.");
    room.note_departed(name, "kicked");
    owner_left(room, target);
    return std::nullopt;
  });
}

}  // namespace lansrv
