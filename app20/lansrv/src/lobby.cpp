// app20/lansrv/src/lobby.cpp -- see lobby.h (port of net/blt2-net/src/lobby.rs and lobby_party.rs, LAN mode).
#include "lobby.h"

#include <algorithm>
#include <cstdio>
#include <limits>

#include "app/utf8.h"
#include "dsseq.h"        // v3.1 LCAP: L_MIN, l_from_rtt_quantile_uncapped
#include "relay_link.h"   // DS_FRAME_HZ
#include "rng.h"
#include "wm_net_codec.h"

namespace lansrv {

const char* spect_code(const std::string& m);   // lobby_spect.cpp (3.5 LANSRV-PAR)
const char* seed_state_word(const std::string& relay_state);   // lobby_spect.cpp (3.6 DURUM-LANSRV)

// v3.1 LCAP + B10: net/blt2-net src/lcap.rs (clamp_pick, room_ceiling, live_l) and lobby_lcap.rs (refusals, the ping cap)
const char* const ERR_BETS_OFF = "Bahis bu sunucuda kapali.";
const char* const ERR_BETS_NO_MATCH = "Bahis sadece mac suruyorken yapilir.";
const char* const ERR_BETS_BAD = "Gecersiz bahis.";
const char* const ERR_BETS_OUT = "Seciminiz elendi; bu turda yeniden secilemez.";   // v3.1 BAHIS2
const char* const ERR_LCAP_OFF = "Bu sunucu gecikme tavani secimini desteklemiyor.";
const char* const ERR_LCAP_NOT_HOST = "Gecikme tavanini yalnizca oda sahibi degistirebilir.";
const char* const ERR_LCAP_IN_GAME = "Mac suruyor: tavan mac bitince degistirilebilir.";

// 3.6 C-PAY-ODA (lobby_lcap.rs room_cush): a requested cush as the room keeps it: nullopt = no valid value (unchanged),
// an empty inner value = "Oyuncu" (255), else the number 0 | 1 | 2 | 4 (lobby_proto.cpp already dropped every other value)
static std::optional<std::optional<int>> room_cush_of(const std::optional<int>& req) {
  if (!req) return std::nullopt;
  if (*req == blt2::app::kCushPlayerWire) return std::optional<int>{};
  if (blt2::app::room_cush_choice(*req) == blt2::app::kRoomCushPlayer) return std::nullopt;
  return std::optional<int>{*req};
}
// 3.6 TURBO-BOMBA (lobby_lcap.rs room_turbo): a requested turbo as the room keeps it: nullopt = no valid value (unchanged), an empty
// inner value = off (0), else the frames 1..4 (lobby_proto.cpp already dropped every value outside 0..4)
static std::optional<std::optional<int>> room_turbo_of(const std::optional<int>& req) {
  if (!req || *req < 0 || *req > blt2::app::kTurboHalfMax) return std::nullopt;
  if (*req == 0) return std::optional<int>{};
  return std::optional<int>{*req};
}
uint32_t lcap_clamp_pick(uint32_t l) { return std::min(std::max(l, LCAP_CEIL_MIN), LCAP_CEIL_MAX); }

uint32_t lcap_room_ceiling(const std::optional<uint32_t>& pick, uint32_t bound) {
  const uint32_t l = pick ? lcap_clamp_pick(*pick) : LCAP_CEIL_DEFAULT;
  return std::max(std::min(l, bound), L_MIN);
}

std::optional<std::pair<uint32_t, uint8_t>> lcap_live_l(const std::vector<LcapLive>& members) {
  double shortest = std::numeric_limits<double>::infinity(), room_match = 0.0;
  for (const auto& m : members) {
    if (!m.has_q || m.hist_s < 2.0) continue;
    shortest = std::min(shortest, m.hist_s);
    room_match = std::max(room_match, m.match_s);
  }
  const double k = shortest < 20.0 ? 2.0 : (room_match < 60.0 ? 1.5 : 1.0);
  const double f = 1000.0 / DS_FRAME_HZ;
  std::optional<std::pair<uint32_t, uint8_t>> best;
  for (const auto& m : members) {
    double eff;
    if (m.has_q) {
      if (m.hist_s < 2.0) continue;
      eff = m.p50_ms + k * std::max(m.q_ms - m.p50_ms, 0.0);
    } else {
      eff = m.p50_ms + std::max(0.25 * m.p50_ms, f);
    }
    const uint32_t l = l_from_rtt_quantile_uncapped(eff);
    if (!best || l > best->first || (l == best->first && m.slot < best->second)) best = std::make_pair(l, m.slot);
  }
  return best;
}

const char* const ERR_CREATE_RATE = "Cok sik oda kuruluyor; biraz bekleyip tekrar dene.";
const char* const ERR_JOIN_RATE = "Cok sik katilma istegi; biraz bekleyip tekrar dene.";
const char* const ERR_CHAT_RATE = "Cok hizli yaziyorsun; biraz bekle.";
// F2 (lobby.rs ERR_ROOM_MOVED, proto/lobby.rs ERROR_ROOM_MOVED)
const char* const ERR_ROOM_MOVED = "Oda tasindi: sunucu bir sure durdu.";
const char* const ERROR_ROOM_MOVED = "ROOM_MOVED";
// R-2: the OS random source failed (no token or ticket can be made); os_random never aborts the host's game
const char* const ERR_NO_RANDOM = "Sunucu hatasi: guvenli rastgele sayi uretilemedi; tekrar dene.";

// SEC-3 (SEC1-02, lobby.rs voice_key_of): hex(HMAC-SHA256(voice_secret, "B2V/2 key" | slot | token)[0..16])
std::string voice_key_of(const std::array<uint8_t, 32>& secret, uint8_t slot, const std::string& token) {
  std::string m = "B2V/2 key";
  m.push_back(static_cast<char>(slot));
  m += token;
  uint8_t h[32];
  wmnet::hmac_sha256(secret.data(), secret.size(), m.data(), m.size(), h);
  return wmnet::to_hex(h, 16);
}

// SEC-3 (lobby.rs voice_seat): the seat a request speaks for, when it carries a token
bool voice_seat(const ClientRequest& q) {
  using K = ClientRequest::Kind;
  return q.player_token && (q.kind == K::PollRoom || q.kind == K::SetReady || q.kind == K::StartGame || q.kind == K::SendChat ||
                            q.kind == K::SetLocalPlayers || q.kind == K::SetRoomOptions || q.kind == K::SetBet ||
                            q.kind == K::KickPlayer);   // 3.5 SEC-8: the host's answer is its own RoomState
}
const char* const FEATURE_PARTY = "party";
const char* const FEATURE_HOSTMIG = "hostmig";

namespace {

const char* const ERR_NO_ROOM = "Odada yeterli yer yok.";
const char* const ERR_IN_GAME = "Mac suruyor; yerel oyuncular mactan sonra eklenir.";
const char* const ERR_PARTY_OFF = "Bu sunucu ayni cihazdan birden fazla oyuncuyu desteklemiyor.";
const char* const ERR_IP_CAP = "Bu baglantidan cok fazla oyuncu var.";

bool is_control(char32_t c) { return c < 0x20 || (c >= 0x7F && c <= 0x9F); }
bool is_ws(char32_t c) {
  return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
         c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}
std::u32string trim32(const std::u32string& s) {
  size_t a = 0, b = s.size();
  while (a < b && is_ws(s[a])) ++a;
  while (b > a && is_ws(s[b - 1])) --b;
  return s.substr(a, b - a);
}
std::string trim(const std::string& s) { return blt2::app::utf8::encode(trim32(blt2::app::utf8::decode(s))); }

bool ct_eq(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  unsigned char acc = 0;
  for (size_t i = 0; i < a.size(); ++i) acc |= static_cast<unsigned char>(a[i] ^ b[i]);
  return acc == 0;
}

LobbyResponse resp_of(ServerResponse r) {
  LobbyResponse x;
  x.resp = std::move(r);
  return x;
}

std::string first_chars(const std::string& s, size_t n) {
  std::u32string u = blt2::app::utf8::decode(s);
  if (u.size() > n) u.resize(n);
  return blt2::app::utf8::encode(u);
}

}  // namespace

LobbyResponse lobby_error(const std::string& m) {
  ServerResponse r;
  r.kind = ServerResponse::Kind::Error;
  r.message = m;
  return resp_of(std::move(r));
}

std::string trim_unicode(const std::string& s) { return trim(s); }

bool utf8_valid(const std::string& s) {
  size_t i = 0;
  const size_t n = s.size();
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      ++i;
      continue;
    }
    size_t len;
    uint32_t cp;
    if (c >= 0xC2 && c <= 0xDF) {
      len = 2;
      cp = c & 0x1F;
    } else if (c >= 0xE0 && c <= 0xEF) {
      len = 3;
      cp = c & 0x0F;
    } else if (c >= 0xF0 && c <= 0xF4) {
      len = 4;
      cp = c & 0x07;
    } else {
      return false;
    }
    if (i + len > n) return false;
    for (size_t k = 1; k < len; ++k) {
      const unsigned char d = static_cast<unsigned char>(s[i + k]);
      if ((d & 0xC0) != 0x80) return false;
      cp = (cp << 6) | (d & 0x3F);
    }
    if ((len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)))
      return false;
    i += len;
  }
  return true;
}

std::string clean_text(const std::string& s, size_t max) {
  std::u32string u = trim32(blt2::app::utf8::decode(s));
  std::u32string out;
  for (char32_t c : u) {
    if (out.size() >= max) break;
    if (!is_control(c)) out.push_back(c);
  }
  return blt2::app::utf8::encode(trim32(out));
}

// lobby.rs clean_name (SEC1-19): clean_text at PLAYER_NAME_CAP with leading '[' dropped, so no name can start a chat line
// that the apps render as a system line ("[Sistem] ...").
std::string clean_name(const std::string& s) {
  std::u32string u = trim32(blt2::app::utf8::decode(s));
  size_t i = 0;
  while (i < u.size() && u[i] == U'[') ++i;
  return clean_text(blt2::app::utf8::encode(u.substr(i)), PLAYER_NAME_CAP);
}

std::string game_name(const std::string& name, uint8_t slot) {
  std::u32string u = blt2::app::utf8::decode(name);
  std::string o;
  for (char32_t c : u) {
    if (o.size() >= 10) break;
    if (c >= 0x20 && c <= 0x7E) o.push_back(static_cast<char>(c));
  }
  while (!o.empty() && o.back() == ' ') o.pop_back();
  if (o.empty()) return "P" + std::to_string(unsigned(slot) + 1);
  return o;
}

std::string LobbyConfig::limits_line() const {
  char b[512];
  std::snprintf(b, sizeof b,
                "conns=%zu/%zuperip req=%g+%g/s create=%g+%g/s join=%g+%g/s chat=%g+%g/s rooms=%zu rooms/ip=%zu "
                "players/ip=%zu strikes=%u/%llus ban=%llus line=%zuB deadline=%llums loopback_exempt=%s",
                max_conns, max_conns_per_ip, req_burst, req_per_s, create_burst, create_per_s, join_burst, join_per_s,
                chat_burst, chat_per_s, max_rooms, max_rooms_per_ip, max_players_per_ip, strike_limit,
                static_cast<unsigned long long>(strike_window_secs), static_cast<unsigned long long>(ban_secs), line_cap,
                static_cast<unsigned long long>(read_deadline_ms), rate_exempt_loopback ? "true" : "false");
  return b;
}

// ------------------------------------------------------------------ Room

std::optional<uint8_t> Lobby::Room::owner_of(uint8_t s) const {
  auto it = virtuals.find(s);
  if (it == virtuals.end()) return std::nullopt;
  return it->second.owner;
}

std::vector<uint8_t> Lobby::Room::of_owner(uint8_t owner) const {
  std::vector<uint8_t> v;
  for (const auto& kv : virtuals)
    if (kv.second.owner == owner) v.push_back(kv.first);
  return v;
}

RoomDetail Lobby::Room::detail(bool hide) const {
  RoomDetail d;
  d.room_id = room_id;
  d.room_name = room_name;
  d.max_players = max_players;
  d.in_game = in_game;
  for (LobbyPlayer p : players) {
    if (hide) p.ip.clear();
    auto it = net.find(static_cast<uint8_t>(p.slot));
    if (it != net.end()) {
      p.net_state = it->second.first;
      p.rtt_ms = static_cast<int>(it->second.second);
    }
    d.players.push_back(std::move(p));
  }
  // 3.6 KATIL-1: a returning station that plays a seat the host kicked (no lobby seat any more) is listed, so the host can kick it again
  // (kick_player ends its registration); the entry is for the others' screens only (the station has no lobby token)
  {
    std::set<uint8_t> shown;
    for (const auto& s : specs) {
      if (!s.rejoin || s.rejoin->first >= 8 || shown.count(s.rejoin->first)) continue;
      bool seated = false;
      for (const auto& p : players) seated = seated || p.slot == s.rejoin->first;
      if (seated) continue;
      shown.insert(s.rejoin->first);
      LobbyPlayer p;
      p.slot = s.rejoin->first;
      p.name = s.name;
      p.game_udp_port = BASE_GAME_UDP_PORT;
      p.ready = true;
      p.is_host = false;
      auto it = net.find(p.slot);
      if (it != net.end()) {
        p.net_state = it->second.first;
        p.rtt_ms = static_cast<int>(it->second.second);
      }
      d.players.push_back(std::move(p));
    }
  }
  // 3.7 N-DONUS (H-424, lobby.rs detail): a returning station that plays its seat again is connected, whatever the seat's old session left
  if (in_game) {
    for (const auto& s : specs) {
      auto dr = driving.find(s.idx);
      if (!s.rejoin || dr == driving.end() || dr->second != s.token) continue;
      for (auto& p : d.players) {
        if (p.slot != s.rejoin->first) continue;
        p.net_state = std::string("connected");
        p.rtt_ms = static_cast<int>(s.rtt_ms.value_or(0));
      }
    }
  }
  d.chat = chat;
  // V22: ready / net_state / rtt_ms of every virtual player from its owner; never an ip, never the host
  const std::vector<LobbyPlayer> owners = d.players;
  for (auto& p : d.players) {
    auto o = owner_of(static_cast<uint8_t>(p.slot));
    if (!o) continue;
    for (const auto& x : owners) {
      if (x.slot == *o) {
        p.ready = x.ready;
        p.net_state = x.net_state;
        p.rtt_ms = x.rtt_ms;
        break;
      }
    }
    p.ip.clear();
    p.is_host = false;
  }
  return d;
}

RoomSummary Lobby::Room::summary(uint8_t mode) const {
  RoomSummary s;
  s.room_id = room_id;
  s.room_name = room_name;
  s.host_name = "Host";
  for (const auto& p : players) {
    if (p.is_host) {
      s.host_name = p.name;
      break;
    }
  }
  if (is_private()) {   // 3.5 SEC-8: a private room's names are not in the list
    s.room_name = PRIVATE_ROOM_NAME;
    s.host_name.clear();
  }
  s.player_count = static_cast<int>(players.size());
  s.max_players = max_players;
  s.in_game = in_game;
  s.net_proto = static_cast<int>(NET_PROTO);
  s.mode = mode == wmnet::mode::DEDICATED ? "dedicated" : "lan";
  return s;
}

void Lobby::Room::push_chat(std::string line) {
  chat.push_back(std::move(line));
  if (chat.size() > 60) chat.erase(chat.begin(), chat.begin() + static_cast<long>(chat.size() - 60));
  size_t total = 0;
  for (const auto& l : chat) total += l.size();
  while (total > CHAT_BYTES_CAP && chat.size() > 1) {
    total -= chat.front().size();
    chat.erase(chat.begin());
  }
}

// 3.5 VI-1 (lobby.rs LobbyRoom::note_departed): remember a departure for RoomDetail.departed ("left" | "lost")
void Lobby::Room::note_departed(const std::string& name, const char* why) {
  departed_n = departed_n + 1 == 0 ? 1 : departed_n + 1;
  departed.push_back(blt2::app::Departed{static_cast<int>(departed_n), name, why});
  while (departed.size() > 4) departed.erase(departed.begin());
}

std::optional<LaunchInstruction> Lobby::Room::launch_for(uint8_t slot, uint8_t mode) const {
  if (!in_game) return std::nullopt;
  const LobbyPlayer* me = nullptr;
  const LobbyPlayer* host = nullptr;
  const bool by_parent = hostmig && match_parent.has_value();
  for (const auto& p : players) {
    if (p.slot == slot) me = &p;
    // F2 (lobby.rs launch_for_parent): role and host slot from the parent fixed at StartGame, not from the
    // (re-electable) owner; the parent may even have left the room
    if (!host && (by_parent ? p.slot == *match_parent : p.is_host)) host = &p;
  }
  if (!me) return std::nullopt;
  if (!host && !by_parent) return std::nullopt;
  const bool lan = mode == wmnet::mode::LAN;
  LaunchInstruction l;
  bool parent;
  int host_slot;
  if (by_parent) {
    parent = slot == *match_parent;
    host_slot = *match_parent;
  } else {
    parent = me->is_host;
    host_slot = host->slot;
  }
  std::string peers;
  for (const auto& p : players) {
    if (p.slot == slot || is_virtual(static_cast<uint8_t>(p.slot))) continue;
    if (!peers.empty()) peers += ",";
    peers += p.ip + ":" + std::to_string(p.game_udp_port);
  }
  l.room_id = room_id;
  l.assigned_slot = slot;
  l.player_name = me->name;
  l.host_ip = lan && host ? host->ip : std::string();
  l.host_udp_port = host ? host->game_udp_port : static_cast<int>(BASE_GAME_UDP_PORT + host_slot);
  l.peers_csv = lan ? peers : std::string();
  l.net_mode = std::string("wm");
  auto t = tickets.find(slot);
  if (t != tickets.end()) l.ticket = t->second.encode();
  l.role = std::string(parent ? "parent" : "child");
  l.host_slot = host_slot;
  return l;
}

void Lobby::Room::promote_host() {
  bool any_host = false;
  for (const auto& p : players) any_host = any_host || p.is_host;
  if (!any_host && !in_game) {
    std::stable_sort(players.begin(), players.end(), [](const LobbyPlayer& a, const LobbyPlayer& b) { return a.slot < b.slot; });
    for (auto& p : players) {
      if (!is_virtual(static_cast<uint8_t>(p.slot))) {
        p.is_host = true;
        p.ready = true;
        break;
      }
    }
  }
}

Caps Lobby::Room::caps_of(uint8_t slot) const {
  auto it = caps.find(slot);
  return it == caps.end() ? Caps::legacy() : it->second;
}

// 3.5 SW-ODA: a real seat whose source address is the server device's own
bool Lobby::Room::host_dev(uint8_t s) const {
  if (!hd_on || is_virtual(s)) return false;
  auto pe = peers.find(s);
  return pe != peers.end() && (ip4_is_loopback(pe->second) || (hd_ip != 0 && pe->second == hd_ip));
}

bool Lobby::Room::present(uint8_t slot, uint64_t now, uint64_t absent_us) const {
  if (in_game) {
    auto it = net.find(slot);
    if (it != net.end() && (it->second.first == "connected" || it->second.first == "stalled")) return true;
  }
  auto ls = last_seen.find(slot);
  return ls != last_seen.end() && now - std::min(now, ls->second) < absent_us;
}

// lobby.rs elect_host: keep the owner while it is present (and not `exclude`d, nor the seat of the running match's
// host statue), else elect the lowest present real slot with caps.parent (the lowest present real slot when none has
// it); with no owner at all and nobody present, the lowest real slot (as promote_host). Works during a match too.
bool Lobby::Room::elect_host(uint64_t now, uint64_t absent_us, std::optional<uint8_t> exclude) {
  if (!hostmig) {
    promote_host();
    return false;
  }
  // the seat of a match's host statue cannot lead the room while that match runs (its app is gone, or it is a
  // stale old host)
  if (!exclude && in_game && match_host_statue) exclude = match_parent;
  std::optional<uint8_t> owner;
  for (const auto& p : players)
    if (p.is_host) {
      owner = static_cast<uint8_t>(p.slot);
      break;
    }
  if (owner && owner != exclude && present(*owner, now, absent_us)) return false;
  // 3.5 SW-ODA (AND11-2): the host device's own member keeps the room while it is seated, silent or not (its app may be in
  // the background while this very server keeps running); the owner never moves to another member. Its leave or its
  // timeout closes the room (LeaveRoom, prune).
  if (owner && owner != exclude && host_dev(*owner)) return false;
  std::vector<uint8_t> real;
  for (const auto& p : players) {
    const uint8_t s = static_cast<uint8_t>(p.slot);
    if (!is_virtual(s) && std::optional<uint8_t>(s) != owner && std::optional<uint8_t>(s) != exclude) real.push_back(s);
  }
  std::sort(real.begin(), real.end());
  std::vector<uint8_t> here;
  for (uint8_t s : real)
    if (present(s, now, absent_us)) here.push_back(s);
  std::optional<uint8_t> pick;
  for (uint8_t s : here)
    if (caps_of(s).parent) {
      pick = s;
      break;
    }
  if (!pick && !here.empty()) pick = here.front();
  if (!pick) {
    if (owner) return false;
    for (uint8_t s : real)
      if (caps_of(s).parent) {
        pick = s;
        break;
      }
    if (!pick && !real.empty()) pick = real.front();
    if (!pick) return false;
  }
  std::string name;
  for (auto& p : players) {
    p.is_host = p.slot == *pick;
    if (p.slot == *pick) {
      p.ready = true;
      name = p.name;
    }
  }
  push_chat("[Sistem] Oda sahibi artik " + name + ".");
  return true;
}

// ------------------------------------------------------------------ Lobby

Lobby::Lobby(LobbyConfig c, RelayPort* relay)
    : cfg(std::move(c)),
      relay_(relay),
      create_rate_(ABUSE_TABLE_SLOTS, cfg.create_burst, cfg.create_per_s),
      join_rate_(ABUSE_TABLE_SLOTS, cfg.join_burst, cfg.join_per_s) {}

bool Lobby::party_on() const { return cfg.party && relay_ && relay_->party_supported(); }

bool Lobby::hide_ip() const { return cfg.mode == wmnet::mode::DEDICATED; }

bool Lobby::rate_ok(uint64_t now, bool create, Ip4 ip) {
  const double burst = create ? cfg.create_burst : cfg.join_burst;
  if (burst <= 0.0 || cfg.rate_exempt(ip)) return true;
  return create ? create_rate_.allow(now, ip) : join_rate_.allow(now, ip);
}

bool Lobby::check_token(const Room& room, uint8_t slot, const std::optional<std::string>& tok) const {
  if (!tok) return false;  // SEC1-06 (lobby.rs check_token): a request without a token is refused in every mode
  std::optional<uint8_t> owner;
  for (const auto& kv : room.tokens)
    if (ct_eq(*tok, kv.second)) owner = kv.first;
  return owner == slot;
}

std::pair<size_t, size_t> Lobby::ip_usage(Ip4 ip) const {
  size_t rooms = 0, players = 0;
  for (const auto& kv : rooms_) {
    const Room& r = kv.second;
    std::optional<int> host_slot;
    for (const auto& p : r.players)
      if (p.is_host) {
        host_slot = p.slot;
        break;
      }
    for (const auto& pe : r.peers) {
      if (pe.second == ip) {
        ++players;
        if (host_slot && *host_slot == pe.first) ++rooms;
      }
    }
  }
  return {rooms, players};
}

void Lobby::tick(uint64_t now) {
  prune(now);
  voice_sync();
}

void Lobby::set_voice(std::function<void(VoiceCmd)> sink) {
  voice_ = std::move(sink);
  voice_sync();
}

void Lobby::voice_sync() {
  if (!voice_) return;
  for (const auto& kv : rooms_) {
    const Room& room = kv.second;
    std::vector<std::pair<uint8_t, std::string>> members;
    for (const auto& p : room.players) {
      if (p.slot < 0 || p.slot > 255) continue;
      const uint8_t s = static_cast<uint8_t>(p.slot);
      if (room.is_virtual(s)) continue;
      auto t = room.tokens.find(s);
      if (t != room.tokens.end()) members.emplace_back(s, voice_key_of(room.voice_secret, s, t->second));   // SEC-3: never the token
    }
    for (auto& m : room.spect_voice_members()) members.push_back(std::move(m));   // RJ-SES: returning stations / live newcomers
    std::sort(members.begin(), members.end());
    auto sent = voice_sent_.find(kv.first);
    if (sent == voice_sent_.end() || sent->second != members) {
      voice_(VoiceCmd::room(kv.first, members));
      voice_sent_[kv.first] = std::move(members);
    }
  }
  for (auto it = voice_sent_.begin(); it != voice_sent_.end();) {
    if (!rooms_.count(it->first)) {
      voice_(VoiceCmd::close(it->first));
      it = voice_sent_.erase(it);
    } else {
      ++it;
    }
  }
}

void Lobby::prune_unbound(uint64_t now, Room& room, bool* host_nobind) {
  if (cfg.bind_secs == 0 || !room.in_game || room.bind_done || room.net.empty() || !room.started) return;
  if (now - std::min(now, *room.started) < cfg.bind_secs * 1000000) return;
  room.bind_done = true;
  std::vector<uint8_t> unbound;   // room.tickets is a std::map: ascending by slot
  for (const auto& kv : room.tickets) {
    bool seated = false;   // only seats that are still in the room (a seat that left after the start has nobody to drop)
    for (const auto& p : room.players) seated = seated || static_cast<uint8_t>(p.slot) == kv.first;
    if (seated && !room.net.count(kv.first)) unbound.push_back(kv.first);
  }
  *host_nobind = room.bind_host && std::find(unbound.begin(), unbound.end(), *room.bind_host) != unbound.end();
  // the host's seat unbound: the start is undone by the caller, only the host is named; else each unbound seat is dropped
  if (*host_nobind) unbound.assign(1, *room.bind_host);
  for (uint8_t s : unbound) {
    std::string name;
    for (const auto& p : room.players)
      if (static_cast<uint8_t>(p.slot) == s) name = p.name;
    if (*host_nobind) {
      room.push_chat("[Sistem] " + name + " oyuna baglanamadi (host); oyun iptal edildi, oda tekrar hazir.");
    } else {
      room.net[s] = {"gone", 0};   // a K1 drop for the apps, with its own reason
      room.nobind.insert(s);
      room.push_chat("[Sistem] " + name + " oyuna bağlanamadı; oyun onsuz sürüyor.");
    }
  }
}

void Lobby::prune(uint64_t now) {
  const uint64_t stale = cfg.stale_secs * 1000000;
  for (auto& kv : rooms_) {
    Room& room = kv.second;
    bool never_connected =
        room.in_game && room.net.empty() && room.started && now - std::min(now, *room.started) >= START_TIMEOUT_US;
    bool host_nobind = false;
    prune_unbound(now, room, &host_nobind);   // 3.6 A-BAGLANAMAYAN (H-110)
    never_connected = never_connected || host_nobind;
    if (never_connected) {
      room.in_game = false;
      room.net.clear();   // 3.6 A-BAGLANAMAYAN: empty in the old case; the bound children's states when the host never bound
      room.left.clear();
      room.nobind.clear();
      room.match_parent.reset();
      room.match_host_statue = false;
      room.match_parent_lost = false;
      room.tickets.clear();
      room.aids.clear();
      room.ds_slots.reset();   // 3.7 X-GIRIS
      room.bets.clear();
      room.slow.fill(0);   // v3.1 B9
      room.started.reset();
      room.spect_match_end();   // 3.5 LANSRV-PAR
      if (!os_random(room.voice_secret.data(), room.voice_secret.size())) {}   // SEC-3: new voice keys (else the old stay)
      for (const auto& p : room.players) room.last_seen[static_cast<uint8_t>(p.slot)] = now;
      if (room.relay_room && relay_) relay_->close_room(*room.relay_room);
      room.relay_room.reset();
      if (!host_nobind) room.push_chat("[Sistem] Oyun baslatilamadi (kimse baglanmadi), oda tekrar hazir.");
    }
  }
  std::vector<std::string> empty;
  for (auto& kv : rooms_) {
    Room& room = kv.second;
    spect_prune(now, room);   // 3.5 LANSRV-PAR (lobby.rs prune: before the players)
    std::vector<std::pair<uint8_t, std::string>> gone;
    const bool in_game = room.in_game;
    std::vector<LobbyPlayer> keep;
    for (const auto& p : room.players) {
      const uint8_t s = static_cast<uint8_t>(p.slot);
      if (room.is_virtual(s)) {  // a virtual player lives as long as its owner (below)
        keep.push_back(p);
        continue;
      }
      bool relay_alive = false;
      if (in_game) {
        auto it = room.net.find(s);
        relay_alive = it != room.net.end() && (it->second.first == "connected" || it->second.first == "stalled");
      }
      auto ls = room.last_seen.find(s);
      const bool alive = relay_alive || (ls != room.last_seen.end() && now - std::min(now, ls->second) < stale);
      if (alive) {
        keep.push_back(p);
      } else {
        gone.emplace_back(s, p.name);
      }
    }
    room.players = std::move(keep);
    bool host_dev_gone = false;   // 3.5 SW-ODA: the host device's own member timed out: the room closes
    for (const auto& g : gone) host_dev_gone = host_dev_gone || room.host_dev(g.first);
    if (host_dev_gone) {
      empty.push_back(kv.first);
      continue;
    }
    for (const auto& g : gone) {
      room.peers.erase(g.first);
      room.caps.erase(g.first);
      if (cfg.party) room.tokens.erase(g.first);  // V22 (G-V2): its slot may become a virtual player's
    }
    for (const auto& g : gone) {
      room.push_chat("[Sistem] " + g.second + " zaman aşımı nedeniyle ayrıldı.");
      room.note_departed(g.second, "lost");   // 3.5 VI-1
    }
    prune_orphans(room);
    if (room.players.empty()) {
      empty.push_back(kv.first);
    } else {
      room.elect_host(now, cfg.host_absent_us, std::nullopt);
    }
  }
  for (const auto& id : empty) {
    auto it = rooms_.find(id);
    if (it == rooms_.end()) continue;
    if (it->second.relay_room && relay_) relay_->close_room(*it->second.relay_room);
    rooms_.erase(it);
  }
}

void Lobby::on_relay_event(uint64_t now, const RelayEvent& ev) {
  for (auto& kv : rooms_) {
    Room& room = kv.second;
    if (room.relay_room != ev.room) continue;
    switch (ev.kind) {
      case RelayEvent::Kind::RoomEmpty:
        room.in_game = false;
        room.spect_match_end();   // 3.5 LANSRV-PAR
        if (!os_random(room.voice_secret.data(), room.voice_secret.size())) {}   // SEC-3: new voice keys (else the old stay)
        room.net.clear();
        room.left.clear();   // 3.5 VI-1
        room.nobind.clear();   // 3.6 A-BAGLANAMAYAN
        room.kicked_names.clear();   // 3.6 KATIL-1
        room.aids.clear();
        room.ds_slots.reset();   // 3.7 X-GIRIS
        room.bets.clear();
        room.slow.fill(0);   // v3.1 B9
        room.tickets.clear();
        room.started.reset();
        for (const auto& p : room.players) room.last_seen[static_cast<uint8_t>(p.slot)] = now;
        room.push_chat("[Sistem] Mac bitti, oda tekrar hazir.");
        if (relay_) relay_->close_room(ev.room);
        room.relay_room.reset();
        room.match_parent.reset();
        room.match_host_statue = false;
        room.match_parent_lost = false;
        break;
      case RelayEvent::Kind::MemberLeft:   // 3.5 VI-1: this slot's session ended with its own BYE; the "gone" that follows is a leave
        room.left.insert(ev.slot);
        break;
      case RelayEvent::Kind::MemberState:
        room.net[ev.slot] = {ev.state, ev.rtt_ms};
        if (ev.state != "gone") {
          room.left.erase(ev.slot);   // 3.5 VI-1: back or alive: no leave to report
          room.nobind.erase(ev.slot);   // 3.6 A-BAGLANAMAYAN: it bound after all (late): a seat of the match again
        }
        break;
      case RelayEvent::Kind::HostStatue: {  // F2: rooms with host migration only
        if (!room.hostmig) break;
        room.match_host_statue = true;
        std::string name = "Host";
        for (const auto& p : room.players)
          if (p.slot == ev.slot) {
            name = p.name;
            break;
          }
        room.push_chat(room.left.count(ev.slot) ? "[Sistem] " + name + " odadan ayrildi; mac suruyor."   // 3.5 VI-1
                                                : "[Sistem] " + name + " koptu; mac suruyor.");
        // the statue's seat cannot lead the room any more
        bool owner_is_slot = false;
        for (const auto& p : room.players)
          if (p.is_host) {
            owner_is_slot = p.slot == ev.slot;
            break;
          }
        if (owner_is_slot) room.elect_host(now, cfg.host_absent_us, ev.slot);
        break;
      }
      case RelayEvent::Kind::ParentLost:
        if (!room.hostmig) break;
        room.match_parent_lost = true;
        room.push_chat(room.left.count(ev.slot) ? "[Sistem] Host odadan ayrildi; mac bitti."   // 3.5 VI-1
                                                : "[Sistem] Host koptu; mac bitti.");
        break;
      case RelayEvent::Kind::SeatMap:   // v3.1 NAME-SEAT: every room
        merge_seat_map(room.aids, ev.aids);
        break;
      case RelayEvent::Kind::DsSlots:   // 3.7 X-GIRIS: latched while the session is open
        if (!room.in_game) break;
        if (ev.slot == 0) room.ds_slots.reset();
        else room.ds_slots = static_cast<uint8_t>(room.ds_slots.value_or(0) | ev.slot);
        break;
      case RelayEvent::Kind::SpectState: {   // 3.5 LANSRV-PAR (lobby_spect.rs spect_event): information only
        // 3.5 BOT-2 (BOT-1): "taken<aid>" = a newcomer's seat is a human seat now (u8 digits after the prefix)
        std::optional<uint8_t> taken;
        if (ev.state.size() > 5 && ev.state.size() <= 8 && ev.state.compare(0, 5, "taken") == 0) {
          unsigned v = 0;
          bool digits = true;
          for (size_t k = 5; k < ev.state.size(); ++k) {
            digits = digits && ev.state[k] >= '0' && ev.state[k] <= '9';
            v = v * 10 + unsigned(ev.state[k] - '0');
          }
          if (digits && v <= 255) taken = static_cast<uint8_t>(v);
        }
        // 3.7 N-DONUS (H-424, lobby_spect.rs spect_event): a returning station drives its seat (REJOIN_LIVE) until its session ends
        if (ev.state == "live") {
          for (const auto& sp : room.specs)
            if (sp.idx == ev.slot) {
              room.driving[ev.slot] = sp.token;
              // 3.7 N-HOSTDONUS (N-DONUS REV-1): the player is back: its old leave is over, a later drop is a drop
              if (sp.rejoin) room.left.erase(sp.rejoin->first);
            }
          break;
        }
        if (ev.state == "gone") {
          if (auto dr = room.driving.find(ev.slot); dr != room.driving.end()) {
            room.drove[ev.slot] = dr->second;   // 3.7 N-CILA (KI-4)
            room.driving.erase(dr);
          }
        }
        for (auto& sp : room.specs) {
          if (sp.idx != ev.slot) continue;
          // 3.6 DURUM-LANSRV (lobby_spect.rs spect_event): the relay's word on a newcomer's state transfer
          if (const char* w = seed_state_word(ev.state)) {
            sp.seed_state = w;
            continue;
          }
          if (taken && sp.take) {
            sp.take_aid = static_cast<uint8_t>(*taken & 7);
            if (sp.unnamed) sp.name = "Bomber" + std::to_string(unsigned(*sp.take_aid) + 1);   // 3.6 A-YERINE-GEC (H-119)
            continue;
          }
          sp.bound = ev.state == "bound";
        }
        break;
      }
      case RelayEvent::Kind::SpectRtt:   // 3.6 A-YERINE-GEC (H-120, lobby_spect.rs spect_rtt): 0 forgets the sample
        for (auto& sp : room.specs)
          if (sp.idx == ev.slot) sp.rtt_ms = ev.rtt_ms > 0 ? std::optional<uint32_t>(ev.rtt_ms) : std::nullopt;
        break;
      case RelayEvent::Kind::SlowMark:   // v3.1 B9 (lobby.rs): the newest marks of a running match (3.5 LANSRV-OZET)
        if (room.in_game) room.slow = ev.marks;
        break;
      case RelayEvent::Kind::MatchLcap: {   // v3.1 B10 (lobby_lcap.rs lcap_event): names from the seats
        blt2::app::MatchLcap m;
        m.secs = static_cast<int>(ev.secs);
        m.slow_pct = static_cast<int>(ev.slow_pct);
        m.l_used = static_cast<int>(ev.l_used);
        m.l_max = static_cast<int>(ev.l_max);
        m.wanted_l = static_cast<int>(ev.wanted_l);
        m.cause = ev.cause;
        for (uint8_t s : ev.slots) {
          m.slots.push_back(s);
          std::string name = "Slot" + std::to_string(unsigned(s));
          for (const auto& p : room.players)
            if (p.slot == s) {
              name = p.name;
              break;
            }
          m.names.push_back(name);
        }
        m.rec_l = static_cast<int>(ev.rec_l);
        m.late_fill = ev.late_fill;
        room.lcap_last = std::move(m);
        for (const auto& r : ev.rtt) room.sess_rtt[r.slot] = r;
        break;
      }
    }
  }
}

bool merge_seat_map(std::map<uint8_t, uint8_t>& latched, const std::array<uint8_t, 8>& aids) {
  const std::map<uint8_t, uint8_t> before = latched;
  for (uint8_t slot = 0; slot < 8; ++slot) {
    const uint8_t aid = aids[slot];
    if (aid > 7) continue;
    for (auto it = latched.begin(); it != latched.end();) {
      if (it->second == aid && it->first != slot) {
        it = latched.erase(it);
      } else {
        ++it;
      }
    }
    latched[slot] = aid;
  }
  return latched != before;
}

std::vector<std::string> Lobby::heartbeat(uint64_t mono_us, uint64_t wall_us) {
  std::optional<uint64_t> gap;
  if (alive_) {
    const uint64_t a = mono_us > alive_->first ? mono_us - alive_->first : 0;
    const uint64_t b = wall_us > alive_->second ? wall_us - alive_->second : 0;
    gap = std::max(a, b);
  }
  alive_ = std::make_pair(mono_us, wall_us);
  for (auto it = moved_.begin(); it != moved_.end();) {
    if (mono_us - std::min(mono_us, it->second) >= MOVED_KEEP_US) {
      it = moved_.erase(it);
    } else {
      ++it;
    }
  }
  if (gap && *gap >= cfg.suspend_us) return close_moved(mono_us, *gap);
  return {};
}

std::vector<std::string> Lobby::on_pause(uint64_t gap_us, uint64_t mono_us) {
  if (gap_us < cfg.suspend_us) return {};
  return close_moved(mono_us, gap_us);
}

void Lobby::close_room_now(std::map<std::string, Room>::iterator it) {
  if (it->second.relay_room && relay_) relay_->close_room(*it->second.relay_room);
  rooms_.erase(it);
}

size_t Lobby::close_all_rooms() {
  size_t others = 0;   // seats that are not the host device's own: the members who need the poll's answer
  for (auto it = rooms_.begin(); it != rooms_.end();) {
    for (const auto& p : it->second.players) {
      const uint8_t s = static_cast<uint8_t>(p.slot);
      if (!it->second.is_virtual(s) && !it->second.host_dev(s)) ++others;
    }
    auto cur = it++;
    close_room_now(cur);
  }
  if (others) voice_sync();
  return others;
}

std::vector<std::string> Lobby::close_moved(uint64_t mono_us, uint64_t gap_us) {
  std::vector<std::string> ids;
  if (!cfg.hostmig || cfg.mode != wmnet::mode::LAN) return ids;
  for (auto it = rooms_.begin(); it != rooms_.end();) {
    if (!it->second.hostmig) {
      ++it;
      continue;
    }
    if (it->second.relay_room && relay_) relay_->close_room(*it->second.relay_room);
    ids.push_back(it->first);
    moved_[it->first] = mono_us;
    it = rooms_.erase(it);
  }
  if (!ids.empty())
    std::fprintf(stderr, "[lobby] server loop paused %llu ms: %zu room(s) closed as moved\n",
                 static_cast<unsigned long long>(gap_us / 1000), ids.size());
  return ids;
}

LobbyResponse Lobby::slot_op(uint64_t now, const std::string& room_id, uint8_t slot,
                             const std::optional<std::string>& tok, const SlotFn& f, bool virt_ok) {
  auto it = rooms_.find(room_id);
  if (it == rooms_.end()) return lobby_error("Oda bulunamadi.");
  Room& room = it->second;
  // v3.1 BAHIS2 (lobby.rs slot_op_as): a virtual slot is acted for by its owner's token when the operation allows it
  const std::optional<uint8_t> vowner = virt_ok ? room.owner_of(slot) : std::nullopt;
  const bool authorised = vowner ? check_token(room, *vowner, tok) : (check_token(room, slot, tok) && !room.is_virtual(slot));
  if (!authorised) {
    if (auto k = kicked_answer(room_id, tok)) return *k;   // 3.5 SEC-8: not an unauthorised request (ODA-AT: KICKED or KICK_BANNED)
    ++abuse.unauthorized;
    return lobby_error("Yetkisiz istek.");
  }
  bool seated = false;
  for (const auto& p : room.players) seated = seated || p.slot == slot;
  if (!seated) return lobby_error("Bu slot odada degil.");
  room.last_seen[slot] = now;
  if (auto e = f(room, slot)) return *e;
  ServerResponse r;
  r.kind = ServerResponse::Kind::RoomState;
  r.room = room.detail(hide_ip());
  r.launch = room.launch_for(slot, cfg.mode);
  return resp_of(std::move(r));
}

void Lobby::owner_left(Room& room, uint8_t slot) {
  for (uint8_t v : room.of_owner(slot)) {
    room.virtuals.erase(v);
    room.bets.erase(std::remove_if(room.bets.begin(), room.bets.end(), [v](const blt2::app::BetWire& b) { return b.slot == int(v); }),
                    room.bets.end());   // v3.1 BAHIS2 (lobby_party.rs owner_left): a guest's picks go with it
    room.players.erase(std::remove_if(room.players.begin(), room.players.end(),
                                      [v](const LobbyPlayer& p) { return p.slot == v; }),
                       room.players.end());
    room.peers.erase(v);
    room.last_seen.erase(v);
  }
}

void Lobby::prune_orphans(Room& room) {
  std::vector<uint8_t> gone;
  for (const auto& kv : room.virtuals) {
    bool seated = false;
    for (const auto& p : room.players)
      seated = seated || (p.slot == kv.second.owner && !room.is_virtual(static_cast<uint8_t>(p.slot)));
    if (!seated) gone.push_back(kv.second.owner);
  }
  for (uint8_t o : gone) owner_left(room, o);
}

LobbyResponse Lobby::handle(uint64_t now, const LobbyRequest& lr, Ip4 peer) {
  LobbyResponse r = handle_inner(now, lr, peer);
  // SEC-3 (lobby.rs extend_voice): the requesting seat's voice key in its own JoinedRoom / RoomState
  {
    const ServerResponse& s = r.resp;
    std::optional<std::pair<uint8_t, std::string>> seat;
    if (s.kind == ServerResponse::Kind::JoinedRoom && s.player_token && s.assigned_slot >= 0 && s.assigned_slot < 256)
      seat = std::make_pair(static_cast<uint8_t>(s.assigned_slot), *s.player_token);
    else if (s.kind == ServerResponse::Kind::RoomState && voice_seat(lr.req) && lr.req.room_id == s.room.room_id &&
             lr.req.slot >= 0 && lr.req.slot < 256)
      seat = std::make_pair(static_cast<uint8_t>(lr.req.slot), *lr.req.player_token);
    auto it = seat ? rooms_.find(s.room.room_id) : rooms_.end();
    if (it != rooms_.end()) {
      auto t = it->second.tokens.find(seat->first);
      if (t != it->second.tokens.end() && t->second == seat->second && !it->second.is_virtual(seat->first))
        r.room_voice_key = voice_key_of(it->second.voice_secret, seat->first, seat->second);
      // 3.5 SEC-8 (lobby.rs extend_private / fill_join_code): the room's current host gets the code in its own answers
      if (it->second.code && t != it->second.tokens.end() && t->second == seat->second && !it->second.is_virtual(seat->first)) {
        bool host = false;
        for (const auto& p : it->second.players) host = host || (p.slot == seat->first && p.is_host);
        if (host) r.room_join_code = *it->second.code;
      }
    }
  }
  voice_sync();  // lobby.rs handle_ext: after every request
  return r;
}

LobbyResponse Lobby::handle_inner(uint64_t now, const LobbyRequest& lr, Ip4 peer) {
  prune(now);
  const ClientRequest& req = lr.req;
  using K = ClientRequest::Kind;
  // F2: a room closed after the server's suspension (lobby.rs: before every other check)
  if (req.kind != K::ListRooms && req.kind != K::CreateRoom && !rooms_.count(req.room_id) && moved_.count(req.room_id)) {
    LobbyResponse r = lobby_error(ERR_ROOM_MOVED);
    if (cfg.hostmig) r.error_code = std::string(ERROR_ROOM_MOVED);
    return r;
  }
  const bool hide = hide_ip();
  const uint8_t mode = cfg.mode;
  auto resolve_ip = [&](const std::optional<std::string>& ov, const std::string& local) -> std::string {
    if (ov) {
      const std::string t = trim(*ov);
      if (!t.empty() && t != "127.0.0.1" && t.size() <= 64) return t;
    }
    return ip4_is_loopback(peer) ? local : ip4_str(peer);
  };
  LobbyResponse out;
  // 3.5 LANSRV-PAR (lobby_spect.rs): SpectateRoom, PollSpectate, LeaveSpectate, RejoinRoom
  if (lr.spect_req) {
    // 3.5 SEC-8 (lobby.rs: before spectate_room): a private room needs its code to be watched or joined for a computer seat
    if (req.kind == K::SpectateRoom && req.spect_mode == "take")   // 3.5 ODA-AT: a banned address takes no computer seat either
      if (auto e = check_kick_ban(req.room_id, peer)) return *e;
    if (req.kind == K::SpectateRoom)
      if (auto e = check_code(now, req.room_id, req.join_code, peer)) return *e;
    out = spect_request(now, lr, peer);
    finish(out);
    return out;
  }
  switch (req.kind) {
    case K::ListRooms: {
      ServerResponse r;
      r.kind = ServerResponse::Kind::RoomList;
      for (const auto& kv : rooms_) r.rooms.push_back(kv.second.summary(mode));  // std::map: sorted by room_id
      out = resp_of(std::move(r));
      break;
    }
    case K::CreateRoom: {
      if (!rate_ok(now, true, peer)) {
        ++abuse.create_limited;
        return lobby_error(ERR_CREATE_RATE);
      }
      if (rooms_.size() >= cfg.max_rooms) return lobby_error("Sunucu dolu: oda kurulamiyor.");
      if (hide) {
        auto u = ip_usage(peer);
        if (u.first >= cfg.max_rooms_per_ip || u.second >= cfg.max_players_per_ip)
          return lobby_error("Bu baglantidan cok fazla oda/oyuncu var.");
      }
      std::string tok;
      if (!random_token(&tok)) return lobby_error(ERR_NO_RANDOM);  // R-2: refused, nothing changed
      char idb[32];
      std::snprintf(idb, sizeof idb, "ODA-%03llu", static_cast<unsigned long long>(room_seq_));
      const std::string room_id = idb;
      ++room_seq_;  // u64 as lobby.rs (SEC1-10); wraps like wrapping_add
      std::string pname = clean_name(req.player_name);
      if (pname.empty()) pname = "Bomber1";
      std::string rname = clean_text(req.room_name, cfg.room_name_cap);
      if (rname.empty()) rname = pname + " Arenasi";
      Room room;
      if (!os_random(room.voice_secret.data(), room.voice_secret.size())) return lobby_error(ERR_NO_RANDOM);  // SEC-3
      room.hd_on = cfg.host_leave_closes;   // 3.5 SW-ODA
      room.hd_ip = ip4_parse(cfg.local_ip).value_or(0);
      room.room_id = room_id;
      room.room_name = rname;
      LobbyPlayer p;
      p.slot = 0;
      p.name = pname;
      p.ip = resolve_ip(req.client_ip_override, cfg.local_ip);
      p.game_udp_port = BASE_GAME_UDP_PORT;
      p.ready = true;
      p.is_host = true;
      room.players.push_back(p);
      room.tokens[0] = tok;
      room.last_seen[0] = now;
      room.chat.push_back("[Sistem] '" + room_id + "' odasi " + pname + " tarafindan kuruldu.");
      room.peers[0] = peer;
      if (room.host_dev(0)) {
        // 3.5 SW-ODA: the host device owns one room; an older room it still owns (a rename + new room) is stale and
        // closes now, so the list never shows two
        for (auto old = rooms_.begin(); old != rooms_.end();) {
          bool mine = false;
          for (const auto& op : old->second.players) mine = mine || (op.is_host && old->second.host_dev(static_cast<uint8_t>(op.slot)));
          auto cur = old++;
          if (mine) close_room_now(cur);
        }
      }
      if (req.watch) room.watch[0] = *req.watch;   // 3.5 LANSRV-PAR (lobby.rs: spect.set_watch(0, ext.watch))
      if (lr.sim) room.sim[0] = *lr.sim;           // 3.7 P-YEREL-LANSRV (lobby.rs: spect.set_sim(0, ext.sim))
      if (lr.take) room.take_caps.insert(0);       // 3.5 BOT-2 (lobby.rs: spect.set_take(0, ext.take))
      // F2: only a creator that asks for it (plan finding 2)
      if (cfg.hostmig && lr.caps && lr.caps->hostmig) {
        room.hostmig = true;
        room.caps[0] = *lr.caps;
        if (lr.rehome_of) {
          const std::string tag = clean_text(*lr.rehome_of, REHOME_TAG_CAP);
          if (!tag.empty()) room.rehome_of = tag;
        }
      }
      if (cfg.lcap && lr.l_max) room.lcap = lcap_clamp_pick(*lr.l_max);   // v3.1 LCAP (lobby_lcap.rs lcap_create)
      if (cfg.lcap) room.cush = room_cush_of(req.cush).value_or(std::nullopt);   // 3.6 C-PAY-ODA (lcap_create)
      if (cfg.lcap) room.turbo = room_turbo_of(req.turbo).value_or(std::nullopt);   // 3.6 TURBO-BOMBA (lcap_create)
      if (req.private_room) {   // 3.5 SEC-8 (lobby.rs: private_create)
        std::string c;
        if (!new_room_code(&c)) return lobby_error(ERR_NO_RANDOM);   // R-2: refused, nothing changed
        room.code = std::move(c);
      }
      ServerResponse r;
      r.kind = ServerResponse::Kind::JoinedRoom;
      r.assigned_slot = 0;
      r.room = room.detail(hide);
      r.player_token = tok;
      rooms_.emplace(room_id, std::move(room));
      out = resp_of(std::move(r));
      break;
    }
    case K::JoinRoom: {
      const std::string local = cfg.local_ip;
      if (!rate_ok(now, false, peer)) {
        ++abuse.join_limited;
        return lobby_error(ERR_JOIN_RATE);
      }
      if (hide && rooms_.count(req.room_id)) {
        if (ip_usage(peer).second >= cfg.max_players_per_ip) return lobby_error("Bu baglantidan cok fazla oyuncu var.");
      }
      // 3.5 SEC-8: a banned address (ODA-AT: the third kick), then a private room's code (a room that does not exist falls through)
      if (auto e = check_kick_ban(req.room_id, peer)) return *e;
      if (auto e = check_code(now, req.room_id, req.join_code, peer)) return *e;
      auto it = rooms_.find(req.room_id);
      if (it == rooms_.end()) return lobby_error("Oda bulunamadi: " + first_chars(req.room_id, 16));
      Room& room = it->second;
      if (room.in_game) return lobby_error("Bu odada mac suruyor.");
      if (static_cast<int>(room.players.size()) >= room.max_players) return lobby_error("Bu oda dolu (8/8)!");
      std::optional<uint8_t> slot;
      for (uint8_t c = 0; c < 8; ++c) {
        bool used = room.is_virtual(c);
        for (const auto& p : room.players) used = used || p.slot == c;
        if (!used) {
          slot = c;
          break;
        }
      }
      if (!slot) return lobby_error("Bos slot kalmadi!");
      std::string tok;
      if (!random_token(&tok)) return lobby_error(ERR_NO_RANDOM);  // R-2: refused, the room unchanged
      const std::string ip = resolve_ip(req.client_ip_override, local);
      std::string name = clean_name(req.player_name);
      if (name.empty()) name = "Bomber" + std::to_string(unsigned(*slot) + 1);
      room.peers[*slot] = peer;
      // 3.5 LANSRV-PAR (lobby.rs: spect.set_watch(slot, ext.watch))
      if (req.watch) {
        room.watch[*slot] = *req.watch;
      } else {
        room.watch.erase(*slot);
      }
      // 3.7 P-YEREL-LANSRV (lobby.rs: spect.set_sim(slot, ext.sim))
      if (lr.sim) {
        room.sim[*slot] = *lr.sim;
      } else {
        room.sim.erase(*slot);
      }
      // 3.5 BOT-2 (lobby.rs: spect.set_take(slot, ext.take))
      if (lr.take) {
        room.take_caps.insert(*slot);
      } else {
        room.take_caps.erase(*slot);
      }
      room.pings.erase(*slot);   // v3.1 B10 (lcap_forget)
      room.sess_rtt.erase(*slot);
      LobbyPlayer p;
      p.slot = *slot;
      p.name = name;
      p.ip = ip;
      p.game_udp_port = BASE_GAME_UDP_PORT + *slot;
      p.ready = *slot == 0;
      p.is_host = false;
      room.players.push_back(p);
      if (room.hostmig) {
        // a seat's caps are its own (never a pruned player's)
        if (lr.caps) {
          room.caps[*slot] = *lr.caps;
        } else {
          room.caps.erase(*slot);
        }
      }
      std::stable_sort(room.players.begin(), room.players.end(),
                       [](const LobbyPlayer& a, const LobbyPlayer& b) { return a.slot < b.slot; });
      room.last_seen[*slot] = now;  // before the election, so the joiner counts as present
      room.elect_host(now, cfg.host_absent_us, std::nullopt);
      room.tokens[*slot] = tok;
      room.push_chat("[Sistem] " + name + " odaya katildi (Slot " + std::to_string(unsigned(*slot)) + ").");
      ServerResponse r;
      r.kind = ServerResponse::Kind::JoinedRoom;
      r.assigned_slot = *slot;
      r.room = room.detail(hide);
      r.player_token = tok;
      out = resp_of(std::move(r));
      break;
    }
    case K::PollRoom:
      out = slot_op(now, req.room_id, static_cast<uint8_t>(req.slot), req.player_token,
                    [](Room&, uint8_t) -> std::optional<LobbyResponse> { return std::nullopt; });
      // v3.1 B10 (lobby_lcap.rs lcap_poll): the app's own round trip, after a RoomState
      if (out.resp.kind == ServerResponse::Kind::RoomState && cfg.lcap && lr.ping_ms) {
        auto it = rooms_.find(req.room_id);
        if (it != rooms_.end() && it->second.lcap) {
          const uint8_t s = static_cast<uint8_t>(req.slot);
          bool seated = false;
          for (const auto& p : it->second.players) seated = seated || p.slot == s;
          if (seated) it->second.pings[s] = std::min<uint32_t>(*lr.ping_ms, LCAP_PING_CAP_MS);
        }
      }
      // 3.5 BOT-2 (lobby_spect.rs take_poll, BOT-1): the parent's computer seats, after a RoomState
      if (out.resp.kind == ServerResponse::Kind::RoomState) take_poll(req.room_id, static_cast<uint8_t>(req.slot), lr);
      break;
    case K::SetReady: {
      const bool ready = req.ready;
      out = slot_op(now, req.room_id, static_cast<uint8_t>(req.slot), req.player_token,
                    [ready](Room& room, uint8_t slot) -> std::optional<LobbyResponse> {
                      for (auto& p : room.players)
                        if (p.slot == slot) p.ready = ready;
                      return std::nullopt;
                    });
      break;
    }
    case K::SendChat: {
      const size_t cap = cfg.chat_cap;
      const double burst = cfg.chat_burst, rate = cfg.chat_per_s;
      const bool limited = burst > 0.0 && !cfg.rate_exempt(peer);
      bool refused = false;
      const std::string msg = req.message;
      out = slot_op(now, req.room_id, static_cast<uint8_t>(req.slot), req.player_token,
                    [&](Room& room, uint8_t slot) -> std::optional<LobbyResponse> {
                      const std::string m = clean_text(msg, cap);
                      if (m.empty()) return std::nullopt;
                      if (limited) {
                        auto& b = room.chat_rate[slot];  // starts (0, 0): full
                        if (!bucket_take(&b, now, burst, rate)) {
                          refused = true;
                          return lobby_error(ERR_CHAT_RATE);
                        }
                      }
                      std::string sender = "Slot" + std::to_string(unsigned(slot));
                      for (const auto& p : room.players)
                        if (p.slot == slot) {
                          sender = p.name;
                          break;
                        }
                      room.push_chat(sender + ": " + m);
                      return std::nullopt;
                    });
      if (refused) ++abuse.chat_limited;
      break;
    }
    case K::StartGame: {
      const uint64_t ttl = cfg.ticket_ttl_us;
      const std::optional<std::string> start_engine = req.engine;   // 3.5 LANSRV-PAR
      out = slot_op(now, req.room_id, static_cast<uint8_t>(req.slot), req.player_token,
                    [&](Room& room, uint8_t slot) -> std::optional<LobbyResponse> {
                      bool is_host = false;
                      for (const auto& p : room.players) is_host = is_host || (p.slot == slot && p.is_host);
                      if (!is_host) return lobby_error("Sadece oda sahibi (Host) oyunu baslatabilir!");
                      if (!room.in_game) {
                        // R-2: every ticket first; without an OS random source the start is refused and the room
                        // stays as it was (no abort: on the Switch that would end the host's game)
                        std::map<uint8_t, wmnet::Ticket> fresh;
                        for (const auto& p : room.players) {
                          const uint8_t s = static_cast<uint8_t>(p.slot);
                          if (room.is_virtual(s)) continue;
                          if (!random_ticket(&fresh[s])) return lobby_error(ERR_NO_RANDOM);
                        }
                        room.in_game = true;
                        room.started = now;
                        room.net.clear();
                        room.left.clear();   // 3.5 VI-1
                        room.nobind.clear();   // 3.6 A-BAGLANAMAYAN
                        room.bind_host = slot;
                        room.bind_done = false;
                        room.kicked_names.clear();   // 3.6 KATIL-1
                        room.aids.clear();
                        room.ds_slots.reset();   // 3.7 X-GIRIS
                        room.bets.clear();
                        room.slow.fill(0);   // v3.1 B9
                        room.tickets.clear();
                        if (room.hostmig) {  // F2: the owner's slot holds the PARENT ticket
                          room.match_parent = slot;
                          room.match_host_statue = false;
                          room.match_parent_lost = false;
                        }
                        std::vector<RelayMember> members;
                        for (const auto& p : room.players) {
                          const uint8_t s = static_cast<uint8_t>(p.slot);
                          if (room.is_virtual(s)) continue;  // V22: no ticket, the relay plays it
                          RelayMember m;
                          m.ticket = fresh[s];
                          m.slot = s;
                          m.role = p.is_host ? wmnet::role::PARENT : wmnet::role::CHILD;
                          room.tickets[s] = m.ticket;
                          members.push_back(m);
                        }
                        if (relay_) {
                          RoomOptions opt;
                          opt.hostmig = room.hostmig;
                          room.relay_room = relay_->open_room(now, room.room_id, members, ttl, false, opt);
                          // 3.5 LANSRV-PAR (lobby.rs StartGame): right after OpenRoom, the parent's watch and engine
                          // make the room's set store live, then the players' return keys (REJOIN-1)
                          spect_on_start(room, slot, start_engine);
                          if (room.relay_room && !room.virtuals.empty()) {
                            std::vector<VirtualSpec> specs;
                            for (const auto& kv : room.virtuals)
                              specs.push_back(VirtualSpec{kv.first, kv.second.owner, kv.second.game_name, kv.second.color});
                            relay_->set_virtuals(*room.relay_room, specs);
                          }
                          // v3.1 LCAP: the room's own ceiling (lobby.rs StartGame)
                          if (room.relay_room && cfg.lcap) {
                            const uint32_t l = lcap_room_ceiling(room.lcap, cfg.l_max_bound);
                            if (l < cfg.l_max_bound) relay_->set_room_l_max(*room.relay_room, l);
                          }
                        }
                        room.push_chat("[Sistem] Oyun başladı.");
                      }
                      return std::nullopt;
                    });
      break;
    }
    case K::LeaveRoom: {
      const uint8_t slot = static_cast<uint8_t>(req.slot);
      auto it = rooms_.find(req.room_id);
      const bool ok = it == rooms_.end() || (check_token(it->second, slot, req.player_token) && !it->second.is_virtual(slot));
      if (!ok) {
        if (token_was_kicked(req.room_id, req.player_token)) {   // 3.5 SEC-8: a kicked app's leave is simply answered
          ServerResponse lr_;
          lr_.kind = ServerResponse::Kind::LeftRoom;
          return resp_of(std::move(lr_));
        }
        ++abuse.unauthorized;
        return lobby_error("Yetkisiz istek.");
      }
      if (it != rooms_.end()) {
        Room& room = it->second;
        auto pos = std::find_if(room.players.begin(), room.players.end(), [slot](const LobbyPlayer& p) { return p.slot == slot; });
        if (pos != room.players.end() && room.host_dev(slot)) {
          // 3.5 SW-ODA (ruling 148): the host device's own member leaves its room: the room closes at once; the members'
          // next poll answers "Oda bulunamadi." (their RoomClosed card), a running match's sessions get BYE ROOM_CLOSED
          if (std::any_of(room.players.begin(), room.players.end(),
                          [&](const LobbyPlayer& p) { return p.slot != slot && !room.is_virtual(static_cast<uint8_t>(p.slot)); }))
            ++host_closes_;   // 3.7 Q-CILA1 LAN46: members wait for that answer (the in-process server's stop drain)
          close_room_now(it);
          ServerResponse r0;
          r0.kind = ServerResponse::Kind::LeftRoom;
          out = resp_of(std::move(r0));
          break;
        }
        if (pos != room.players.end()) {
          const std::string name = pos->name;
          room.players.erase(pos);
          room.pings.erase(slot);   // v3.1 B10 (lcap_forget)
          room.bets.erase(std::remove_if(room.bets.begin(), room.bets.end(), [slot](const blt2::app::BetWire& b) { return b.slot == int(slot); }),
                          room.bets.end());   // v3.1 B13 (bets_forget)
          room.sess_rtt.erase(slot);
          room.last_seen.erase(slot);
          room.tokens.erase(slot);
          room.peers.erase(slot);
          room.push_chat("[Sistem] " + name + " odadan ayrildi.");
          room.note_departed(name, "left");   // 3.5 VI-1
          owner_left(room, slot);
        }
        if (room.players.empty()) {
          if (room.relay_room && relay_) relay_->close_room(*room.relay_room);
          rooms_.erase(it);
        } else {
          room.caps.erase(slot);
          room.elect_host(now, cfg.host_absent_us, std::nullopt);
        }
      }
      ServerResponse r;
      r.kind = ServerResponse::Kind::LeftRoom;
      out = resp_of(std::move(r));
      break;
    }
    case K::CloseRoom:
    case K::TransferHost:   // 3.5 ODA-YETKI: dedicated (internet) servers only; a LAN server answers them as an unknown request
      out = lobby_error("Gecersiz istek.");
      break;
    case K::KickPlayer:   // 3.5 SEC-8
      out = kick_player(now, req.room_id, static_cast<uint8_t>(req.slot), req.player_token, static_cast<uint8_t>(req.kick_target));
      break;
    case K::SetLocalPlayers:
      out = set_local_players(now, req.room_id, static_cast<uint8_t>(req.slot), req.player_token, req.players, peer);
      break;
    case K::SetRoomOptions:   // v3.1 LCAP
      out = set_room_options(now, req.room_id, static_cast<uint8_t>(req.slot), req.player_token, req.l_max, req.cush, req.turbo);
      break;
    case K::SetBet:   // v3.1 B13
      out = set_bet(now, req.room_id, static_cast<uint8_t>(req.slot), req.player_token, req.bet_pick, req.bet_pts, req.bet_rnd, req.bet_alive,
                    req.bet_at);
      break;
  }
  finish(out);
  return out;
}

// v3.1 LCAP (lobby_lcap.rs set_room_options): the owner's new ceiling, outside a match
LobbyResponse Lobby::set_room_options(uint64_t now, const std::string& room_id, uint8_t slot, const std::optional<std::string>& tok,
                                      std::optional<int> l_max, std::optional<int> cush, std::optional<int> turbo) {
  if (!cfg.lcap) return lobby_error(ERR_LCAP_OFF);
  return slot_op(now, room_id, slot, tok, [&](Room& room, uint8_t slot_) -> std::optional<LobbyResponse> {
    if (!room.lcap) return lobby_error(ERR_LCAP_OFF);
    bool host = false;
    for (const auto& p : room.players) host = host || (p.slot == slot_ && p.is_host);
    if (!host) return lobby_error(ERR_LCAP_NOT_HOST);
    if (room.in_game) return lobby_error(ERR_LCAP_IN_GAME);
    if (l_max) room.lcap = lcap_clamp_pick(static_cast<uint32_t>(std::max(0, *l_max)));
    if (const auto c = room_cush_of(cush)) room.cush = *c;   // 3.6 C-PAY-ODA
    if (const auto t = room_turbo_of(turbo)) room.turbo = *t;   // 3.6 TURBO-BOMBA
    return std::nullopt;
  });
}

// v3.1 B13 (lobby_bets.rs): a slot's pick for `rnd` replaced or withdrawn; the oldest round beyond two goes. True = changed.
bool Lobby::Room::bets_put(uint8_t slot, uint32_t rnd, const std::optional<std::pair<int, int>>& pick_pts, std::optional<uint32_t> at) {
  const std::vector<blt2::app::BetWire> before = bets;
  bets.erase(std::remove_if(bets.begin(), bets.end(), [&](const blt2::app::BetWire& b) { return b.slot == int(slot) && b.rnd == rnd; }),
             bets.end());
  if (pick_pts) {
    bets.push_back(blt2::app::BetWire{int(slot), pick_pts->first, pick_pts->second, rnd, at});
    for (;;) {
      size_t n = 0;
      for (const auto& b : bets) n += b.slot == int(slot) ? 1 : 0;
      if (n <= BET_ROUNDS_PER_SLOT) break;
      auto it = std::find_if(bets.begin(), bets.end(), [&](const blt2::app::BetWire& b) { return b.slot == int(slot); });
      bets.erase(it);
    }
  }
  return bets != before;
}

// 3.6 D-KUCUK H-341 (lobby_bets.rs LobbyRoom::bets_apply): what the closure of set_bet did, for a seat's own request and a returning station's
std::optional<LobbyResponse> Lobby::Room::bets_apply(uint8_t slot_, const std::optional<std::pair<int, int>>& value, uint32_t rn, std::optional<int> alive,
                                                     std::optional<uint32_t> at) {
  if (!in_game) return lobby_error(ERR_BETS_NO_MATCH);
  // v3.1 BAHIS2 (lobby_bets.rs): the stored pick of this round is dead -> lost, no new pick and no withdrawal
  if (alive)
    for (const auto& b : bets)
      if (b.slot == int(slot_) && b.rnd == rn && b.pick >= 0 && b.pick < 8 && ((*alive >> b.pick) & 1) == 0) return lobby_error(ERR_BETS_OUT);
  // 3.6 D-KAHIN (lobby_bets.rs): a request with `at` meets the lock: a stored pick made with 3 or fewer alive, or a sender who sees 3 or
  // fewer alive, cannot change or be withdrawn (the same pick again changes nothing and is no error)
  if (at)
    for (const auto& b : bets)
      if (b.slot == int(slot_) && b.rnd == rn) {
        int seen = 0;
        for (int s = 0; alive && s < 8; ++s) seen += (*alive >> s) & 1;
        if (b.pts <= BET_LOCK_ALIVE || (alive && seen <= BET_LOCK_ALIVE)) {
          if (value && value->first == b.pick && value->second == b.pts) return std::nullopt;
          return lobby_error(ERR_BETS_BAD);
        }
        break;
      }
  bets_put(slot_, rn, value, at);
  return std::nullopt;
}

// v3.1 B13 (lobby_bets.rs set_bet)
LobbyResponse Lobby::set_bet(uint64_t now, const std::string& room_id, uint8_t slot, const std::optional<std::string>& tok,
                             std::optional<int> pick, std::optional<int> pts, std::optional<uint32_t> rnd,
                             std::optional<int> alive, std::optional<uint32_t> at) {
  if (!cfg.bets) return lobby_error(ERR_BETS_OFF);
  std::optional<std::pair<int, int>> value;
  if (pick) {
    if (!pts || *pick < 0 || *pick >= 8 || *pts < 1 || *pts > 8) return lobby_error(ERR_BETS_BAD);
    value = std::make_pair(*pick, *pts);
  }
  if (!rnd) return lobby_error(ERR_BETS_BAD);
  const uint32_t rn = *rnd;
  // 3.6 D-KUCUK H-341 (lobby_bets.rs set_bet): a returning station has no lobby seat token: its registration's token bets for its own
  // seat; the answer is that registration's Spectating
  if (const auto i = rejoin_bettor(room_id, slot, tok)) {
    Room& room = rooms_.find(room_id)->second;
    if (auto e = room.bets_apply(slot, value, rn, alive, at)) return *e;
    return spect_answer(now, room, *i);
  }
  return slot_op(now, room_id, slot, tok, [&](Room& room, uint8_t slot_) -> std::optional<LobbyResponse> {
    return room.bets_apply(slot_, value, rn, alive, at);
  }, true);   // v3.1 BAHIS2: a guest of the sender's device bets for its own seat (the owner's token)
}

LobbyResponse Lobby::set_local_players(uint64_t now, const std::string& room_id, uint8_t slot,
                                       const std::optional<std::string>& tok, const std::vector<LocalPlayerSpec>& players,
                                       Ip4 peer) {
  if (!party_on()) return lobby_error(ERR_PARTY_OFF);
  std::optional<std::pair<size_t, size_t>> ip_cap;
  if (hide_ip()) {
    const size_t used = ip_usage(peer).second;
    auto it = rooms_.find(room_id);
    const size_t mine = it == rooms_.end() ? 0 : it->second.of_owner(slot).size();
    ip_cap = std::make_pair(used - std::min(used, mine), cfg.max_players_per_ip);
  }
  const size_t n = players.size();
  return slot_op(now, room_id, slot, tok, [&](Room& room, uint8_t slot_) -> std::optional<LobbyResponse> {
    if (room.in_game) return lobby_error(ERR_IN_GAME);
    const std::vector<uint8_t> mine = room.of_owner(slot_);
    size_t others = 0;
    for (const auto& p : room.players)
      if (room.owner_of(static_cast<uint8_t>(p.slot)) != std::optional<uint8_t>(slot_)) ++others;
    if (n > LOCAL_PLAYERS_MAX || static_cast<int>(others + n) > room.max_players) return lobby_error(ERR_NO_ROOM);
    if (ip_cap && ip_cap->first + n > ip_cap->second) return lobby_error(ERR_IP_CAP);
    // slots: the device's own first (stable when the count stays), then the lowest free ones
    std::vector<uint8_t> free = mine;
    for (uint8_t s = 0; s < 8; ++s) {
      if (free.size() >= n) break;
      bool used = std::find(free.begin(), free.end(), s) != free.end();
      for (const auto& p : room.players) used = used || p.slot == s;
      if (!used) free.push_back(s);
    }
    if (free.size() > n) free.resize(n);
    std::sort(free.begin(), free.end());
    std::optional<Ip4> owner_ip;
    auto pe = room.peers.find(slot_);
    if (pe != room.peers.end()) owner_ip = pe->second;
    std::string owner_name;
    for (const auto& p : room.players)
      if (p.slot == slot_) owner_name = p.name;
    std::vector<std::pair<uint8_t, std::string>> before;
    for (uint8_t s : mine)
      for (const auto& p : room.players)
        if (p.slot == s) before.emplace_back(s, p.name);
    owner_left(room, slot_);
    std::vector<std::pair<uint8_t, std::string>> names;
    for (size_t k = 0; k < players.size() && k < free.size(); ++k) {
      const LocalPlayerSpec& spec = players[k];
      const uint8_t s = free[k];
      std::string name = clean_name(spec.name);  // SEC1-19
      if (name.empty()) name = "Oyuncu " + std::to_string(unsigned(s) + 1);
      const std::string gname = game_name(trim(spec.game_name).empty() ? name : spec.game_name, s);
      const uint8_t color = static_cast<uint8_t>((spec.color ? *spec.color : s) & 0x0F);
      room.virtuals[s] = VPlayer{slot_, gname, color};
      room.tokens.erase(s);  // G-V2: no old token (a pruned player's) acts for this slot
      LobbyPlayer p;
      p.slot = s;
      p.name = name;
      p.ip = "";
      p.game_udp_port = BASE_GAME_UDP_PORT + s;
      p.ready = false;
      p.is_host = false;
      room.players.push_back(p);
      if (owner_ip) room.peers[s] = *owner_ip;
      room.last_seen[s] = now;
      names.emplace_back(s, name);
    }
    std::stable_sort(room.players.begin(), room.players.end(),
                     [](const LobbyPlayer& a, const LobbyPlayer& b) { return a.slot < b.slot; });
    if (before != names) {
      if (names.empty()) {
        room.push_chat("[Sistem] " + owner_name + " yerel oyunculari cikardi.");
      } else {
        std::string list;
        for (size_t i = 0; i < names.size(); ++i) list += (i ? ", " : "") + names[i].second;
        room.push_chat("[Sistem] " + owner_name + " ile ayni cihazdan: " + list + ".");
      }
    }
    return std::nullopt;
  });
}

void Lobby::finish(LobbyResponse& x) const {
  ServerResponse& r = x.resp;
  const bool party = party_on();
  using K = ServerResponse::Kind;
  // F2 (lobby_party.rs extend_hostmig): the ROOM_MOVED code
  if (r.kind == K::Error) {
    if (cfg.hostmig && r.message == ERR_ROOM_MOVED) x.error_code = std::string(ERROR_ROOM_MOVED);
    if (const char* c = spect_code(r.message)) x.error_code = std::string(c);   // 3.5 LANSRV-PAR (extend_spect)
    if (const char* c = private_error_code(r.message)) x.error_code = std::string(c);   // 3.5 SEC-8 (extend_private)
    return;
  }
  if (r.kind == K::RoomList) {
    for (auto& s : r.rooms) {
      if (auto pr = rooms_.find(s.room_id); pr != rooms_.end() && pr->second.is_private()) x.summary_private.insert(s.room_id);   // 3.5 SEC-8
      // v3.1 LCAP (lobby_lcap.rs extend_lcap): the ceiling of an LCAP room
      if (cfg.lcap) {
        auto lc = rooms_.find(s.room_id);
        if (lc != rooms_.end() && lc->second.lcap)
          x.summary_l_max[s.room_id] = static_cast<int>(lcap_room_ceiling(lc->second.lcap, cfg.l_max_bound));
      }
      if (party) s.features = std::vector<std::string>{FEATURE_PARTY};
      // F2: "hostmig" and the re-home tag, only for rooms with host migration
      auto it = rooms_.find(s.room_id);
      if (cfg.hostmig && it != rooms_.end() && it->second.hostmig) {
        if (!s.features) s.features = std::vector<std::string>();
        s.features->push_back(FEATURE_HOSTMIG);
        if (it->second.rehome_of) x.summary_rehome_of[s.room_id] = *it->second.rehome_of;
      }
      // 3.5 LANSRV-PAR (extend_spect, REJOIN-LAN): "rejoin" for a room that sent a watch identity (no spectator field)
      if (spect_store() && it != rooms_.end() && it->second.spect_watch()) {
        if (!s.features) s.features = std::vector<std::string>();
        s.features->push_back("rejoin");
        // 3.5 BOT-2 (extend_spect, BOT-1): a running match whose computer seats a newcomer may take, and how many are free
        // 3.5 GEC-1: and its empty seats ("free_seats" only when one is left; "com_seats" then counts the computer seats
        // left after the empty ones)
        if (cfg.takeover && it->second.take_ok()) {
          if (auto f = it->second.seats_free(); f && f->first + f->second > 0) {
            s.features->push_back("takeover");
            x.summary_com_seats[s.room_id] = f->second;
            if (f->first > 0) x.summary_free_seats[s.room_id] = f->first;
          }
        }
        // 3.6 DURUM-LANSRV (extend_spect, DURUM-ROLE): the parent sends the round-start state: a newcomer may ask for it
        if (cfg.seed && it->second.in_game) {
          bool host = false;
          for (const auto& sp : it->second.specs) host = host || sp.seed == 1;   // seed::seed_role::HOST
          if (host) s.features->push_back("seed");
        }
      }
    }
    return;
  }
  if (r.kind != K::JoinedRoom && r.kind != K::RoomState) return;
  auto it = rooms_.find(r.room.room_id);
  if (it == rooms_.end()) return;
  const Room& room = it->second;
  // v3.1 LCAP + B10 (lobby_lcap.rs extend_lcap): the room's ceiling and recommendation
  if (cfg.lcap && room.lcap) {
    blt2::app::RoomLcap lc;
    lc.l_max = static_cast<int>(lcap_room_ceiling(room.lcap, cfg.l_max_bound));
    lc.bound = static_cast<int>(cfg.l_max_bound);
    std::vector<LcapLive> live;
    for (const auto& p : room.players) {
      const uint8_t s = static_cast<uint8_t>(p.slot);
      if (room.is_virtual(s)) continue;   // a local player shares its owner's link
      auto h = room.sess_rtt.find(s);
      if (h != room.sess_rtt.end()) {
        live.push_back(LcapLive{s, double(h->second.p50_ms), true, double(h->second.q_ms), double(h->second.hist_s),
                                double(h->second.match_s)});
      } else {
        auto pg = room.pings.find(s);
        if (pg != room.pings.end()) live.push_back(LcapLive{s, double(pg->second), false, 0.0, 0.0, 0.0});
      }
    }
    if (auto l = lcap_live_l(live)) {
      lc.live_l = static_cast<int>(l->first);
      lc.live_slot = static_cast<int>(l->second);
    }
    lc.last = room.lcap_last;
    lc.cush = room.cush;   // 3.6 C-PAY-ODA
    lc.turbo = room.turbo;   // 3.6 TURBO-BOMBA
    x.room_lcap = std::move(lc);
  }
  if (party) {
    for (auto& p : r.room.players) {
      auto o = room.owner_of(static_cast<uint8_t>(p.slot));
      if (o) p.owner_slot = *o;
    }
    if (r.kind == K::RoomState && r.launch) {
      const std::vector<uint8_t> mine = room.of_owner(static_cast<uint8_t>(r.launch->assigned_slot));
      if (!mine.empty()) {
        std::vector<LaunchInstruction::PartySlot> ps;
        for (uint8_t s : mine) {
          LaunchInstruction::PartySlot e;
          e.slot = s;
          for (const auto& p : room.players)
            if (p.slot == s) e.name = p.name;
          ps.push_back(e);
        }
        r.launch->party = ps;
      }
    }
  }
  // v3.1 NAME-SEAT (lobby_party.rs extend_seats): every room while its match runs; v3.1 B9: only a raised mark is listed
  if (room.in_game) {
    for (const auto& p : r.room.players) {
      auto a = room.aids.find(static_cast<uint8_t>(p.slot));
      if (a != room.aids.end()) x.player_aid[p.slot] = a->second;
      if (p.slot >= 0 && p.slot < 8 && room.slow[static_cast<size_t>(p.slot)] > 0) x.player_slow[p.slot] = room.slow[static_cast<size_t>(p.slot)];
    }
  }
  // 3.7 X-GIRIS (H-125, lobby_party.rs extend_seats): the members the open session went on without, and the seats a newcomer may take
  if (room.in_game && room.ds_slots) {
    blt2::app::LeftOut lo;
    for (const auto& p : room.players)
      if (p.slot >= 0 && p.slot < 8 && !(*room.ds_slots & (1u << p.slot)) && !room.owner_of(static_cast<uint8_t>(p.slot)))
        lo.slots.push_back(p.slot);
    if (spect_store() && cfg.takeover && cfg.rejoin && room.take_ok())
      if (const auto n = room.com_free(); n && *n > 0) lo.seats = int(*n);
    if (!lo.slots.empty()) x.room_left_out = std::move(lo);
  }
  // 3.5 VI-1 (lobby_party.rs extend_leave): why a "gone" player is gone (a local player follows its owner, like its net_state),
  // and the room's newest departures
  if (!room.departed.empty()) x.room_departed = room.departed;
  // 3.5 BOT-2 (extend_spect, BOT-1): the running match's newcomers for computer seats
  if (spect_store() && cfg.takeover && room.in_game) {
    auto t = room.takers();
    if (!t.empty()) x.room_takers = std::move(t);
  }
  if (!room.left.empty() || !room.nobind.empty()) {
    for (const auto& p : r.room.players) {
      const uint8_t s = static_cast<uint8_t>(p.slot);
      auto o = room.owner_of(s);
      if (p.net_state && *p.net_state == "gone" && room.left.count(o ? *o : s)) x.player_gone_why[p.slot] = "left";
      else if (p.net_state && *p.net_state == "gone" && room.nobind.count(o ? *o : s)) x.player_gone_why[p.slot] = "nobind";   // 3.6 A-BAGLANAMAYAN (lobby_party.rs extend_leave)
    }
  }
  // v3.1 B13 (lobby_bets.rs extend_bets): the running match's picks of the seated players, `[]` when none
  if (cfg.bets && room.in_game) {
    std::vector<blt2::app::BetWire> list;
    for (const auto& b : room.bets) {
      bool seated = false;
      for (const auto& p : r.room.players) seated = seated || p.slot == b.slot;
      if (seated) list.push_back(b);
    }
    x.room_bets = std::move(list);
  }
  // 3.5 LANSRV-PAR (extend_spect, REJOIN-1): the player's own return key in its own launch while the match runs
  if (spect_store() && r.kind == K::RoomState && r.launch && room.in_game) {
    auto k = room.rejoin_keys.find(static_cast<uint8_t>(r.launch->assigned_slot));
    r.launch->rejoin = k == room.rejoin_keys.end() ? std::nullopt : std::optional<std::string>(k->second);
  }
  // 3.7 P-LANCAST (lobby_cast.rs extend_cast): the owner may turn the cast on; it is on (every member's badge)
  if (spect_store()) {
    x.room_cast_ok = true;
    for (const auto& s : room.specs) x.room_cast = x.room_cast || s.cast;
  }
  // F2: the seats' caps and the running match, only for rooms with host migration
  if (!cfg.hostmig || !room.hostmig) return;
  for (const auto& p : r.room.players) {
    auto c = room.caps.find(static_cast<uint8_t>(p.slot));
    if (c != room.caps.end()) x.player_caps[p.slot] = c->second;
  }
  if (room.in_game && room.match_parent)
    x.room_match = MatchInfo{*room.match_parent, room.match_host_statue, room.match_parent_lost};
}

}  // namespace lansrv
