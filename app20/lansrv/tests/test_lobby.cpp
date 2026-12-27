// app20/lansrv/tests/test_lobby.cpp -- ctest lansrv_lobby: the lobby port (lobby.h, lobby_wire.h) against
//   * stage 2's golden transcripts (net/blt2-net/tests/golden/lansrv/lobby_transcripts.json, the F4 drift contract
//     also checked by cargo test golden_lansrv): request -> exact response line, relay events, heartbeats (ROOM_MOVED)
//     and the relay commands the lobby sends, with host migration on and off;
//   * the interim vectors/lobby.txt (Rust transcripts byte for byte, tokens and tickets as placeholders), replayed
//     with --hostmig off and on (capless T1 rooms answer the same either way);
// plus discovery, F2 unit checks and the flags-off identity.
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#include "app/json.h"
#include "discovery.h"
#include "wm_net_codec.h"  // wmnet::mode
#include "lobby.h"
#include "lobby_wire.h"
#include "rng.h"
#include "test_main.h"

using namespace lansrv;

namespace {

struct Replay {
  std::unique_ptr<StubRelay> relay;
  std::unique_ptr<Lobby> lobby;
  std::vector<std::string> tokens;
  std::vector<std::string> keys, stoks;
  std::vector<std::string> codes;   // 3.5 SEC-8 (lobby_private.txt): $C<k> join codes ($L<k>: typed loosely, lower case with a dash)
  std::vector<std::string> vkeys;   // SEC-3: $V<k> voice keys (random per room and match on both servers)   // 3.5 LANSRV-PAR (lobby_rejoin.txt): $R<k> return keys, $S<k> spectator tokens
  bool ext = false;
  uint64_t now = 1000;
  size_t log_seen = 0;

  bool hostmig = false;  // the interim transcripts are capless: --hostmig on must answer them the same

  void reset(const std::string& local, bool party, bool rejoin = false, bool rj_hostmig = false, bool takeover = false,
             bool seed = false) {
    relay = std::make_unique<StubRelay>();
    relay->set_party_supported(party);
    LobbyConfig c;
    c.local_ip = local;
    c.party = party;
    c.hostmig = rejoin ? rj_hostmig : hostmig;
    c.spectate = c.rejoin = rejoin;   // 3.5 LANSRV-PAR: blt2-lansrv --rejoin on
    c.takeover = takeover;            // 3.5 BOT-2: blt2-lansrv --takeover on
    c.seed = seed;                    // 3.6 DURUM-LANSRV: blt2-lansrv --seed on
    lobby = std::make_unique<Lobby>(c, relay.get());
    tokens.clear();
    keys.clear();
    stoks.clear();
    vkeys.clear();
    codes.clear();
    ext = rejoin;
    log_seen = 0;
  }
  static std::string subst_field(const std::string& s, const std::string& field, std::vector<std::string>* table,
                                 const std::string& ph) {
    const std::string key = "\"" + field + "\":\"";
    std::string out;
    size_t from = 0;
    for (size_t p = s.find(key, from); p != std::string::npos; p = s.find(key, from)) {
      const size_t a = p + key.size();
      const size_t e = s.find('"', a);
      if (e == std::string::npos) break;
      const std::string v = s.substr(a, e - a);
      size_t k = std::find(table->begin(), table->end(), v) - table->begin();
      if (k == table->size()) table->push_back(v);
      out += s.substr(from, a - from) + ph + std::to_string(k);
      from = e;
    }
    return out + s.substr(from);
  }
  std::string subst_in(std::string s) const {
    for (size_t k = tokens.size(); k-- > 0;) {
      const std::string ph = "$T" + std::to_string(k);
      for (size_t p = s.find(ph); p != std::string::npos; p = s.find(ph, p + tokens[k].size())) s.replace(p, ph.size(), tokens[k]);
    }
    for (size_t k = codes.size(); k-- > 0;) {   // 3.5 SEC-8: $C<k> exact, $L<k> lower case with a dash after the third symbol
      std::string low = codes[k];
      for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      const std::string loose = low.substr(0, 3) + "-" + low.substr(3);
      for (const char* pre : {"$C", "$L"}) {
        const std::string ph = pre + std::to_string(k), rep_ = pre[1] == 'C' ? codes[k] : loose;
        for (size_t p = s.find(ph); p != std::string::npos; p = s.find(ph, p + rep_.size())) s.replace(p, ph.size(), rep_);
      }
    }
    for (const auto* tab : {&keys, &stoks}) {
      const std::string pre = tab == &keys ? "$R" : "$S";
      for (size_t k = tab->size(); k-- > 0;) {
        const std::string ph = pre + std::to_string(k);
        for (size_t p = s.find(ph); p != std::string::npos; p = s.find(ph, p + (*tab)[k].size())) s.replace(p, ph.size(), (*tab)[k]);
      }
    }
    return s;
  }
  std::string subst_out(std::string s) {
    const std::string key = "\"player_token\":\"";
    size_t p = s.find(key);
    if (p != std::string::npos) {
      const size_t a = p + key.size();
      const size_t e = s.find('"', a);
      const std::string tok = s.substr(a, e - a);
      size_t k = std::find(tokens.begin(), tokens.end(), tok) - tokens.begin();
      if (k == tokens.size()) tokens.push_back(tok);
      s = s.substr(0, a) + "$T" + std::to_string(k) + s.substr(e);
    }
    s = subst_field(s, "voice_key", &vkeys, "$V");   // SEC-3 (lobby_vec.rs subst_out)
    s = subst_field(s, "join_code", &codes, "$C");   // SEC-8
    if (ext) {
      s = subst_field(s, "rejoin", &keys, "$R");
      s = subst_field(s, "key", &keys, "$R");
      s = subst_field(s, "spect_token", &stoks, "$S");
    }
    const std::string tk = "\"ticket\":\"b2t1.";
    for (size_t q = s.find(tk); q != std::string::npos; q = s.find(tk)) {
      const size_t a = q + std::strlen("\"ticket\":\"");
      const size_t e = s.find('"', a);
      s = s.substr(0, a) + "$K" + s.substr(e);
    }
    return s;
  }
  std::string handle_bytes(const std::string& bytes, Ip4 peer) {
    now += 1;  // 1 us per request: time-free like the Rust run
    LobbyRequest req;
    if (!parse_lobby_request(bytes, &req)) return lobby_response_line(lobby_error("Gecersiz istek."));
    return lobby_response_line(lobby->handle(now, req, peer));
  }
  std::string relay_log() {
    std::string s;
    for (; log_seen < relay->log.size(); ++log_seen) s += (s.empty() ? "" : " | ") + relay->log[log_seen];
    return s;
  }
};

}  // namespace

namespace {
void interim_transcripts(bool hostmig, const char* file = "lobby.txt", int min_reqs = 1000) {
  Replay rp;
  rp.hostmig = hostmig;
  std::vector<std::string> lines = lt::vector_lines(file);
  int reqs = 0, mism = 0;
  std::string pending_relay;  // what the last request/event logged
  for (size_t i = 0; i < lines.size() && mism < 6; ++i) {
    const std::string& l = lines[i];
    const auto sp = l.find(' ');
    const std::string op = l.substr(0, sp);
    const std::string rest = sp == std::string::npos ? "" : l.substr(sp + 1);
    auto check_relay = [&](const std::string& expect) {
      const std::string got = rp.relay_log();
      if (got != expect) {
        ++mism;
        CHECK_MSG(false, "relay log after line " + std::to_string(i) + "\n    want: " + expect + "\n    got:  " + got);
      }
    };
    // a request or event without a following `relay` line must not have logged anything
    const bool next_is_relay = i + 1 < lines.size() && lines[i + 1].compare(0, 6, "relay ") == 0;
    if (op == "cfg") {
      auto a = lt::split(rest);
      if (a.size() >= 4 && a[2] == "rejoin") {   // 3.5 LANSRV-PAR: cfg <ip> <party> rejoin <hostmig>
        rp.reset(a[0], a[1] == "1", true, a[3] == "1");
      } else if (a.size() >= 5 && a[2] == "take") {   // 3.5 BOT-2: cfg <ip> <party> take <hostmig> <takeover>
        rp.reset(a[0], a[1] == "1", true, a[3] == "1", a[4] == "1");
      } else if (a.size() >= 5 && a[2] == "seed") {   // 3.6 DURUM-LANSRV: cfg <ip> <party> seed <hostmig> <seed> (takeover on)
        rp.reset(a[0], a[1] == "1", true, a[3] == "1", true, a[4] == "1");
      } else {
        rp.reset(a[0], a[1] == "1");
      }
    } else if (op == "req" || op == "reqx") {
      const auto s2 = rest.find(' ');
      const Ip4 peer = *ip4_parse(rest.substr(0, s2));
      std::string body = rest.substr(s2 + 1);
      if (op == "reqx") {
        auto b = lt::unhex(body);
        body.assign(b.begin(), b.end());
      } else {
        body = rp.subst_in(body);
      }
      const std::string got = rp.subst_out(rp.handle_bytes(body, peer));
      ++reqs;
      if (i + 1 >= lines.size() || lines[i + 1].compare(0, 5, "resp ") != 0) {
        CHECK_MSG(false, "vector: req without resp at line " + std::to_string(i));
        ++mism;
        continue;
      }
      const std::string want = lines[i + 1].substr(5);
      if (got != want) {
        ++mism;
        CHECK_MSG(false, "lobby transcript line " + std::to_string(i) + ": " + l.substr(0, 200) + "\n    want: " +
                             want.substr(0, 600) + "\n    got:  " + got.substr(0, 600));
      }
      ++i;  // the resp line
      const bool rel = i + 1 < lines.size() && lines[i + 1].compare(0, 6, "relay ") == 0;
      if (rel) {
        check_relay(lines[i + 1].substr(6));
        ++i;
      } else {
        check_relay("");
      }
    } else if (op == "ev") {
      auto a = lt::split(rest);
      RelayEvent ev;
      if (a[0] == "empty") {
        ev.kind = RelayEvent::Kind::RoomEmpty;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
      } else if (a[0] == "slow_mark") {   // v3.1 B9 (3.5 LANSRV-OZET): marks[slot], comma separated
        ev.kind = RelayEvent::Kind::SlowMark;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
        const auto m = lt::split(a[2], ',');
        for (size_t k = 0; k < m.size() && k < 8; ++k) ev.marks[k] = static_cast<uint8_t>(std::stoul(m[k]));
      } else if (a[0] == "seat_map") {   // 3.5 LANSRV-PAR (lobby_rejoin.txt)
        ev.kind = RelayEvent::Kind::SeatMap;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
        const auto m = lt::split(a[2], ',');
        for (size_t k = 0; k < m.size() && k < 8; ++k) ev.aids[k] = static_cast<uint8_t>(std::stoul(m[k]));
      } else if (a[0] == "ds_slots") {   // 3.7 X-GIRIS
        ev.kind = RelayEvent::Kind::DsSlots;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
        ev.slot = static_cast<uint8_t>(std::stoul(a[2]));
      } else if (a[0] == "host_statue") {
        ev.kind = RelayEvent::Kind::HostStatue;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
        ev.slot = static_cast<uint8_t>(std::stoul(a[2]));
      } else if (a[0] == "spect_state") {
        ev.kind = RelayEvent::Kind::SpectState;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
        ev.slot = static_cast<uint8_t>(std::stoul(a[2]));
        ev.state = a[3];
      } else if (a[0] == "spect_rtt") {   // 3.6 A-YERINE-GEC (H-120)
        ev.kind = RelayEvent::Kind::SpectRtt;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
        ev.slot = static_cast<uint8_t>(std::stoul(a[2]));
        ev.rtt_ms = static_cast<uint32_t>(std::stoul(a[3]));
      } else if (a[0] == "member_left") {   // 3.5 VI-1
        ev.kind = RelayEvent::Kind::MemberLeft;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
        ev.slot = static_cast<uint8_t>(std::stoul(a[2]));
      } else {
        ev.kind = RelayEvent::Kind::MemberState;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
        ev.slot = static_cast<uint8_t>(std::stoul(a[2]));
        ev.state = a[3];
        ev.rtt_ms = static_cast<uint32_t>(std::stoul(a[4]));
      }
      rp.now += 1;
      rp.lobby->on_relay_event(rp.now, ev);
      if (next_is_relay) {
        check_relay(lines[i + 1].substr(6));
        ++i;
      } else {
        check_relay("");
      }
    } else {
      CHECK_MSG(false, "unknown vector op " + op + " at line " + std::to_string(i));
      ++mism;
    }
  }
  CHECK(reqs > min_reqs);
  CHECK_EQ(mism, 0);
}
}  // namespace

TEST(lobby, interim_transcripts) { interim_transcripts(false); }
TEST(lobby, interim_transcripts_hostmig_on_capless_rooms_unchanged) { interim_transcripts(true); }
// 3.5 LANSRV-PAR: the match return of a LAN room (REJOIN-1 / REJOIN-LAN), Rust lobby_spect.rs byte for byte
TEST(lobby, rejoin_transcripts) { interim_transcripts(false, "lobby_rejoin.txt", 40); }
TEST(lobby, take_transcripts) { interim_transcripts(false, "lobby_take.txt", 60); }   // 3.5 BOT-2 (BOT-1's takeover)
TEST(lobby, private_transcripts) { interim_transcripts(false, "lobby_private.txt", 40); }   // 3.5 SEC-8 (private rooms, the kick)
TEST(lobby, take_free_transcripts) { interim_transcripts(false, "lobby_take_free.txt", 30); }   // 3.5 GEC-1 (empty seats)
TEST(lobby, seed_transcripts) { interim_transcripts(false, "lobby_seed_lan.txt", 60); }   // 3.6 DURUM-LANSRV (lobby_seed.rs)
TEST(lobby, cast_transcripts) { interim_transcripts(false, "lobby_cast_lan.txt", 24); }   // 3.7 P-LANCAST (lobby_cast.rs CastHost)

TEST(lobby, discovery_v1_v2_and_refusal) {
  Discovery d("192.168.1.5", 26700);
  const Ip4 lan = *ip4_parse("192.168.1.9"), wan = *ip4_parse("8.8.4.4");
  const std::string v1 = "BLT2_DISCOVER_V1";
  auto r = d.handle(1, lan, reinterpret_cast<const uint8_t*>(v1.data()), v1.size(), 0);
  CHECK(r && *r == "BLT2_SERVER=192.168.1.5:26700");
  const std::string v2 = "BLT2_DISCOVER_V2 abc123";
  r = d.handle(2, lan, reinterpret_cast<const uint8_t*>(v2.data()), v2.size(), 3);
  CHECK(r && *r == "{\"v\":2,\"nonce\":\"abc123\",\"lobby\":26700,\"relay\":26700,\"proto\":2,\"mode\":\"lan\",\"rooms\":3}");
  CHECK(r && r->size() <= 200);
  CHECK(!d.handle(3, wan, reinterpret_cast<const uint8_t*>(v1.data()), v1.size(), 0));
  // 5 burst per source, then refused
  const Ip4 b = *ip4_parse("10.1.2.3");
  int ok = 0;
  for (int k = 0; k < 8; ++k) ok += d.handle(10, b, reinterpret_cast<const uint8_t*>(v1.data()), v1.size(), 0) ? 1 : 0;
  CHECK_EQ(ok, 5);
  CHECK(is_discovery(reinterpret_cast<const uint8_t*>(v1.data()), v1.size()));
  const uint8_t b2w[2] = {0xB2, 0x57};
  CHECK(!is_discovery(b2w, 2));
}

// ---- F2 lobby unit checks (stage 2's rules; the golden transcripts below are the binding contract)

namespace {
struct F2 {
  StubRelay relay;
  std::unique_ptr<Lobby> lobby;
  uint64_t now = 1000000;
  explicit F2(bool hostmig) {
    LobbyConfig c;
    c.local_ip = "192.168.1.5";
    c.hostmig = hostmig;
    lobby = std::make_unique<Lobby>(c, &relay);
  }
  std::string req(const std::string& json, const char* ip = "192.168.1.20") {
    LobbyRequest r;
    if (!parse_lobby_request(json, &r)) return "PARSE";
    return lobby_response_line(lobby->handle(now, r, *ip4_parse(ip)));
  }
  static std::string token_of(const std::string& resp) {
    const std::string key = "\"player_token\":\"";
    const size_t a = resp.find(key) + key.size();
    return resp.substr(a, resp.find('"', a) - a);
  }
};
const char* kCapsDesk = "\"caps\":{\"parent\":true,\"lan_server\":true,\"lan_port\":26700,\"hostmig\":true}";
const char* kCapsSwitch = "\"caps\":{\"parent\":false,\"lan_server\":false,\"hostmig\":true}";
}  // namespace

// SEC-3: a seat's voice key is random per room (another value in every lobby); comparisons of two lobbies leave it out
static std::string strip_voice_key(std::string s) {
  const std::string k = ",\"voice_key\":\"";
  for (size_t p = s.find(k); p != std::string::npos; p = s.find(k)) s.erase(p, k.size() + 32 + 1);
  return s;
}

TEST(lobby, flags_off_rooms_without_caps_are_todays) {
  // --hostmig on, but a T1 app's room (no caps): byte for byte as with --hostmig off (features are per room)
  F2 on(true), off(false);
  const std::string c = "{\"CreateRoom\":{\"room_name\":\"A\",\"player_name\":\"Ali\",\"client_ip_override\":null}}";
  std::string a = strip_voice_key(on.req(c)), b = strip_voice_key(off.req(c));
  CHECK_EQ(a.substr(0, a.find("player_token")), b.substr(0, b.find("player_token")));
  CHECK(a.find("caps") == std::string::npos);
  CHECK_EQ(on.req("\"ListRooms\""), off.req("\"ListRooms\""));
  CHECK(on.req("\"ListRooms\"").find("features") == std::string::npos);
  // caps sent to a --hostmig off server are ignored: no host migration, no caps echoed, no rehome_of
  const std::string cc = std::string("{\"CreateRoom\":{\"room_name\":\"B\",\"player_name\":\"Veli\",\"client_ip_override\":null,") +
                         kCapsDesk + ",\"rehome_of\":\"ODA-009\"}}";
  const std::string x = off.req(cc);
  CHECK(x.find("caps") == std::string::npos);
  CHECK(off.req("\"ListRooms\"").find("rehome_of") == std::string::npos);
  // a 6 s pause never closes a room with --hostmig off
  CHECK(off.lobby->heartbeat(1000000, 1000000).empty());
  CHECK(off.lobby->heartbeat(9000000, 9000000).empty());
  CHECK_EQ(off.lobby->room_count(), size_t(2));
  CHECK(on.relay.open_rooms().empty());
}

TEST(lobby, caps_election_match_parent_and_rehome) {
  F2 f(true);
  const std::string r0 = f.req(std::string("{\"CreateRoom\":{\"room_name\":\"Ev\",\"player_name\":\"Ali\",\"client_ip_override\":null,") +
                               kCapsDesk + "}}");
  CHECK(r0.find("\"caps\":{\"parent\":true,\"lan_server\":true,\"lan_port\":26700,\"hostmig\":true}") != std::string::npos);
  const std::string t0 = F2::token_of(r0);
  const std::string r1 = f.req(std::string("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Sw\",\"client_ip_override\":null,") +
                               kCapsSwitch + "}}", "192.168.1.21");
  const std::string t1 = F2::token_of(r1);
  const std::string r2 = f.req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Mac\",\"client_ip_override\":null}}", "192.168.1.22");
  const std::string t2 = F2::token_of(r2);
  // a seat with caps of the wrong type reads as capless (serde SeatCaps fails as a whole)
  LobbyRequest bad;
  CHECK(parse_lobby_request("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"X\",\"client_ip_override\":null,"
                            "\"caps\":{\"parent\":1,\"hostmig\":true}}}", &bad));
  CHECK(!bad.caps);
  CHECK(parse_lobby_request("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"X\",\"client_ip_override\":null,"
                            "\"caps\":{\"lan_port\":70000,\"hostmig\":true}}}", &bad));
  CHECK(!bad.caps);
  CHECK(parse_lobby_request("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"X\",\"client_ip_override\":null,"
                            "\"caps\":{\"lan_port\":null,\"extra\":5}}}", &bad));
  CHECK(bad.caps && !bad.caps->lan_port && !bad.caps->hostmig && !bad.caps->parent);
  // start: the parent is the owner (slot 0); the relay gets the room's activation
  const std::string s0 = f.req("{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + t0 + "\"}}");
  CHECK(!f.relay.open_rooms().empty() && f.relay.open_rooms()[0].opt.hostmig);
  CHECK(strip_voice_key(s0).find("\"match\":{\"parent_slot\":0}}") != std::string::npos);
  // the owner goes silent for 6 s during the match: slot 1 (a Switch without parent caps) is skipped, slot 2 owns
  f.now += 3000000;
  f.req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"player_token\":\"" + t1 + "\"}}", "192.168.1.21");
  f.req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":2,\"player_token\":\"" + t2 + "\"}}", "192.168.1.22");
  f.now += 3500000;
  f.req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"player_token\":\"" + t1 + "\"}}", "192.168.1.21");
  const std::string p2 = f.req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":2,\"player_token\":\"" + t2 + "\"}}", "192.168.1.22");
  CHECK(p2.find("[Sistem] Oda sahibi artik Mac.") != std::string::npos);
  CHECK(p2.find("\"slot\":2,\"name\":\"Mac\",\"ip\":\"192.168.1.22\",\"game_udp_port\":26712,\"ready\":true,\"is_host\":true") != std::string::npos);
  // ... but this match's launch still names slot 0 as the parent (match_parent)
  CHECK(p2.find("\"role\":\"child\",\"host_slot\":0") != std::string::npos);
  // the relay reports a host statue: chat line and the match mark
  RelayEvent ev;
  ev.kind = RelayEvent::Kind::HostStatue;
  ev.room = f.relay.open_rooms()[0].id;
  ev.slot = 0;
  f.lobby->on_relay_event(f.now, ev);
  const std::string p3 = f.req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":2,\"player_token\":\"" + t2 + "\"}}", "192.168.1.22");
  CHECK(p3.find("[Sistem] Ali koptu; mac suruyor.") != std::string::npos);
  CHECK(strip_voice_key(p3).find("\"match\":{\"parent_slot\":0,\"host_statue\":true}}") != std::string::npos);
  // the server's own suspension (heartbeat gap >= 5 s): the room closes; a request for it answers with the code
  CHECK(f.lobby->heartbeat(100000000, 1000).empty());
  CHECK(f.lobby->heartbeat(100500000, 4500000).empty());
  const auto moved = f.lobby->heartbeat(100600000, 9600000);  // wall clock jumped 5.1 s
  CHECK(moved.size() == 1 && moved[0] == "ODA-001");
  const std::string m = f.req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":2,\"player_token\":\"" + t2 + "\"}}", "192.168.1.22");
  CHECK_EQ(m, std::string("{\"Error\":{\"message\":\"Oda tasindi: sunucu bir sure durdu.\",\"code\":\"ROOM_MOVED\"}}"));
  CHECK_EQ(f.req("{\"LeaveRoom\":{\"room_id\":\"ODA-001\",\"slot\":2,\"player_token\":\"" + t2 + "\"}}", "192.168.1.22"), m);
  // 120 s later the id is forgotten
  f.lobby->heartbeat(100600000 + MOVED_KEEP_US, 9600000 + MOVED_KEEP_US);
  CHECK(f.req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":2,\"player_token\":\"" + t2 + "\"}}", "192.168.1.22") ==
        "{\"Error\":{\"message\":\"Oda bulunamadi.\"}}");
  // the successor's room carries the re-home tag (cut to 64 characters); joiners see it in the list
  const std::string rh = f.req(std::string("{\"CreateRoom\":{\"room_name\":\"Ev\",\"player_name\":\"Mac\",\"client_ip_override\":null,"
                                           "\"rehome_of\":\"ODA-001@192.168.1.5:26700\",") + kCapsDesk + "}}", "192.168.1.22");
  CHECK(rh.find("ODA-002") != std::string::npos);
  const std::string list = f.req("\"ListRooms\"");
  CHECK(list.find("\"features\":[\"hostmig\"],\"rehome_of\":\"ODA-001@192.168.1.5:26700\"") != std::string::npos);
}

// R-2 (stage 2 review): without an OS random source the lobby refuses CreateRoom, JoinRoom and StartGame and
// changes nothing; before the fix os_random aborted the process (on the Switch: the host's game).
TEST(lobby, no_os_random_refuses_instead_of_aborting) {
  F2 f(false);
  const std::string create = "{\"CreateRoom\":{\"room_name\":\"A\",\"player_name\":\"Ali\",\"client_ip_override\":null}}";
  const std::string join = "{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Veli\",\"client_ip_override\":null}}";
  const std::string refused = "{\"Error\":{\"message\":\"Sunucu hatasi: guvenli rastgele sayi uretilemedi; tekrar dene.\"}}";
  testing::force_os_random_failure(true);
  CHECK_EQ(f.req(create), refused);
  CHECK_EQ(f.lobby->room_count(), size_t(0));
  testing::force_os_random_failure(false);
  const std::string r0 = f.req(create);
  CHECK(r0.find("\"assigned_slot\":0") != std::string::npos);
  CHECK(r0.find("ODA-001") != std::string::npos);  // the refused create used no room number
  const std::string t0 = F2::token_of(r0);
  const std::string list0 = f.req("\"ListRooms\"");
  testing::force_os_random_failure(true);
  CHECK_EQ(f.req(join, "192.168.1.21"), refused);
  CHECK_EQ(f.req("\"ListRooms\""), list0);  // the room unchanged
  testing::force_os_random_failure(false);
  CHECK(f.req(join, "192.168.1.21").find("\"assigned_slot\":1") != std::string::npos);
  const std::string list1 = f.req("\"ListRooms\"");
  const std::string start = "{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + t0 + "\"}}";
  testing::force_os_random_failure(true);
  CHECK_EQ(f.req(start), refused);
  CHECK(f.relay.open_rooms().empty());
  CHECK_EQ(f.req("\"ListRooms\""), list1);  // not in game
  testing::force_os_random_failure(false);
  const std::string s1 = f.req(start);
  CHECK(s1.find("\"launch\"") != std::string::npos || s1.find("[Sistem] Oyun başladı.") != std::string::npos);
  CHECK_EQ(f.relay.open_rooms().size(), size_t(1));
}

TEST(lobby, text_helpers) {
  CHECK_EQ(clean_text("  a\x07" "b\n c  ", 10), std::string("ab c"));
  CHECK_EQ(clean_text("\xC2\xA0 Çok Uzun Oyuncu Adı", 10), std::string("Çok Uzun O"));
  // SEC1-19 (lobby.rs clean_name): a name never starts with '[' (a chat line could pose as "[Sistem] ...")
  CHECK_EQ(clean_name("[Sistem] A"), std::string("Sistem] A"));
  CHECK_EQ(clean_name("  [[x"), std::string("x"));
  CHECK_EQ(clean_name("["), std::string(""));
  CHECK_EQ(clean_name("Ali [TR]"), std::string("Ali [TR]"));
  CHECK_EQ(game_name("Ali Veli Deli Kızı", 2), std::string("Ali Veli D"));
  CHECK_EQ(game_name("ğğğ", 2), std::string("P3"));
  CHECK(utf8_valid("Ayşe"));
  CHECK(!utf8_valid(std::string("\xff", 1)));
  CHECK(!utf8_valid(std::string("\xED\xA0\x80", 3)));  // a surrogate
}

// ------------------------------------------------------------------ stage 2 golden transcripts

namespace {

using blt2::app::json::Value;

// The relay side of the lobby as golden_lansrv.rs's relay_stub: answers OpenRoom with 7, 8, ... and logs every
// command in a canonical form (the JSON objects of the transcript are written the same way below).
struct GoldenRelay final : RelayPort {
  uint32_t next = 7;
  std::vector<std::string> log;
  std::optional<uint32_t> open_room(uint64_t, const std::string& name, const std::vector<RelayMember>& members,
                                    uint64_t ttl_us, bool dev, const RoomOptions& opt) override {
    std::string m;
    for (const auto& x : members) m += std::to_string(x.slot) + ":" + std::to_string(x.role) + ",";
    log.push_back("OpenRoom name=" + name + " members=" + m + " ttl=" + std::to_string(ttl_us) + " dev=" +
                  (dev ? "1" : "0") + " hostmig=" + (opt.hostmig ? "1" : "0") + " reply=" + std::to_string(next));
    return next++;
  }
  void close_room(uint32_t room) override { log.push_back("CloseRoom " + std::to_string(room)); }
  void set_room_l_max(uint32_t room, uint32_t l_max) override {   // v3.1 LCAP
    log.push_back("SetRoomLMax room=" + std::to_string(room) + " l_max=" + std::to_string(l_max));
  }
  void set_virtuals(uint32_t room, const std::vector<VirtualSpec>& v) override {
    std::string s = "SetVirtuals room=" + std::to_string(room) + " ";
    for (const auto& x : v)
      s += std::to_string(x.slot) + "/" + std::to_string(x.owner_slot) + "/" + x.name + "/" + std::to_string(x.color) + ",";
    log.push_back(s);
  }
  bool party_supported() const override { return true; }
};

std::string canon_relay(const Value& cmd) {
  if (const Value* o = cmd.find("OpenRoom")) {
    std::string m;
    for (const Value& x : (*o)["members"].items())
      m += std::to_string(x.items()[0].as_int()) + ":" + std::to_string(x.items()[1].as_int()) + ",";
    const Value& hm = (*o)["hostmig"];
    return "OpenRoom name=" + (*o)["name"].as_string() + " members=" + m + " ttl=" + std::to_string((*o)["ttl_us"].as_int()) +
           " dev=" + ((*o)["dev"].as_bool() ? "1" : "0") + " hostmig=" + (hm.is_null() ? "null" : hm.as_bool() ? "1" : "0") +
           " reply=" + std::to_string((*o)["reply"].as_int());
  }
  if (const Value* c = cmd.find("CloseRoom")) return "CloseRoom " + std::to_string(c->as_int());
  if (const Value* lm = cmd.find("SetRoomLMax"))   // v3.1 LCAP
    return "SetRoomLMax room=" + std::to_string((*lm)["room"].as_int()) + " l_max=" + std::to_string((*lm)["l_max"].as_int());
  if (const Value* v = cmd.find("SetVirtuals")) {
    std::string s = "SetVirtuals room=" + std::to_string((*v)["room"].as_int()) + " ";
    for (const Value& x : (*v)["virtuals"].items())
      s += std::to_string(x["slot"].as_int()) + "/" + std::to_string(x["owner_slot"].as_int()) + "/" + x["name"].as_string() +
           "/" + std::to_string(x["color"].as_int()) + ",";
    return s;
  }
  return "?" + blt2::app::json::dump(cmd);
}

std::string join_lines(const std::vector<std::string>& v) {
  std::string s;
  for (const auto& x : v) s += x + " | ";
  return s;
}

struct GoldenRun {
  GoldenRelay relay;
  std::unique_ptr<Lobby> lobby;
  std::map<std::string, std::string> toks, tickets;  // real -> "$T<n>" / "$K<n>"
  uint64_t now = 1000000;
  const uint64_t mono0 = 50000000, wall0 = 1700000000000000ull;

  void walk(const Value& v, std::vector<std::string>* t, std::vector<std::string>* k) {
    if (v.is_object()) {
      for (const auto& kv : v.members()) {
        if (kv.first == "player_token" && kv.second.is_string()) t->push_back(kv.second.as_string());
        if (kv.first == "ticket" && kv.second.is_string()) k->push_back(kv.second.as_string());
        walk(kv.second, t, k);
      }
    } else if (v.is_array()) {
      for (const auto& x : v.items()) walk(x, t, k);
    }
  }
  static void replace_all(std::string* s, const std::string& a, const std::string& b) {
    for (size_t p = s->find(a); p != std::string::npos; p = s->find(a, p + b.size())) s->replace(p, a.size(), b);
  }
  std::string normalize(const std::string& line_in) {
    // SEC-3 (golden_lansrv.rs normalize): a seat's voice key is random per room and match: written as "$V"
    std::string line = line_in;
    const std::string vk = "\"voice_key\":\"";
    if (size_t p = line.find(vk); p != std::string::npos) line.replace(p + vk.size(), 32, "$V");
    Value v;
    std::vector<std::string> t, k;
    if (blt2::app::json::parse(line, v, nullptr)) walk(v, &t, &k);
    for (const auto& x : t)
      if (!toks.count(x)) toks[x] = "$T" + std::to_string(toks.size() + 1);
    for (const auto& x : k)
      if (!tickets.count(x)) tickets[x] = "$K" + std::to_string(tickets.size() + 1);
    std::string s = line;
    for (const auto& kv : toks) replace_all(&s, kv.first, kv.second);
    for (const auto& kv : tickets) replace_all(&s, kv.first, kv.second);
    return s;
  }
  std::string req(const std::string& line, const std::string& peer) {
    std::string real = line;
    for (const auto& kv : toks) replace_all(&real, "\"" + kv.second + "\"", "\"" + kv.first + "\"");
    now += 1000;  // 1 ms per step: the whole transcript well inside the 6 s absence and the 25 s prune
    LobbyRequest r;
    std::string out;
    if (!parse_lobby_request(real, &r)) {
      out = lobby_response_line(lobby_error("Gecersiz istek."));
    } else {
      out = lobby_response_line(lobby->handle(now, r, *ip4_parse(peer)));
    }
    return normalize(out);
  }
};

}  // namespace

TEST(lobby, golden_lobby_transcripts) {
  Value g;
  std::string err;
  if (!blt2::app::json::parse(lt::read_file(lt::golden_dir() + "/lobby_transcripts.json"), g, &err)) {
    CHECK_MSG(false, "lobby_transcripts.json: " + err);
    return;
  }
  CHECK_EQ(g["format"].as_int(), int64_t(1));  // a reader must reject an unknown format
  if (g["format"].as_int() != 1) return;
  int transcripts = 0, steps = 0, reqs = 0, mism = 0;
  for (const Value& t : g["transcripts"].items()) {
    const std::string name = t["name"].as_string();
    const Value& c = t["config"];
    CHECK_EQ(c["mode"].as_string(), std::string("lan"));
    GoldenRun run;
    LobbyConfig cfg;
    cfg.mode = wmnet::mode::LAN;
    cfg.local_ip = c["local_ip"].as_string();
    cfg.hostmig = c["hostmig"].as_bool();
    cfg.party = c["party"].as_bool();
    cfg.host_absent_us = static_cast<uint64_t>(c["host_absent_secs"].as_int()) * 1000000;
    cfg.suspend_us = static_cast<uint64_t>(c["suspend_us"].as_int());
    // v3.1 LCAP + B10: absent in the older transcripts (the defaults: on, bound 5)
    if (c.has("lcap")) cfg.lcap = c["lcap"].as_bool();
    if (c.has("bets")) cfg.bets = c["bets"].as_bool();   // v3.1 B13
    if (c.has("l_max_bound")) cfg.l_max_bound = static_cast<uint32_t>(c["l_max_bound"].as_int());
    run.lobby = std::make_unique<Lobby>(cfg, &run.relay);
    ++transcripts;
    int idx = 0;
    for (const Value& st : t["steps"].items()) {
      if (mism > 8) break;
      ++idx;
      ++steps;
      run.relay.log.clear();
      std::string what;
      if (st.has("req")) {
        ++reqs;
        what = "req " + st["req"].as_string();
        const std::string got = run.req(st["req"].as_string(), st["peer"].as_string());
        const std::string want = st["resp"].as_string();
        if (got != want) {
          ++mism;
          CHECK_MSG(false, name + " step " + std::to_string(idx) + " " + what.substr(0, 160) + "\n    want: " + want +
                               "\n    got:  " + got);
        }
      } else if (st.has("relay_event")) {
        const Value& e = st["relay_event"];
        RelayEvent ev;
        if (const Value* m = e.find("MemberState")) {
          ev.kind = RelayEvent::Kind::MemberState;
          ev.room = static_cast<uint32_t>((*m)["room"].as_int());
          ev.slot = static_cast<uint8_t>((*m)["slot"].as_int());
          ev.state = (*m)["state"].as_string();
          ev.rtt_ms = static_cast<uint32_t>((*m)["rtt_ms"].as_int());
        } else if (const Value* h = e.find("HostStatue")) {
          ev.kind = RelayEvent::Kind::HostStatue;
          ev.room = static_cast<uint32_t>((*h)["room"].as_int());
          ev.slot = static_cast<uint8_t>((*h)["slot"].as_int());
        } else if (const Value* pl = e.find("ParentLost")) {
          ev.kind = RelayEvent::Kind::ParentLost;
          ev.room = static_cast<uint32_t>((*pl)["room"].as_int());
          ev.slot = static_cast<uint8_t>((*pl)["slot"].as_int());
        } else if (const Value* re = e.find("RoomEmpty")) {
          ev.kind = RelayEvent::Kind::RoomEmpty;
          ev.room = static_cast<uint32_t>(re->as_int());
        } else if (const Value* ml = e.find("MatchLcap")) {   // v3.1 B10
          ev.kind = RelayEvent::Kind::MatchLcap;
          ev.room = static_cast<uint32_t>((*ml)["room"].as_int());
          const Value& sm = (*ml)["sum"];
          ev.secs = static_cast<uint32_t>(sm["secs"].as_int());
          ev.slow_pct = static_cast<uint32_t>(sm["slow_pct"].as_int());
          ev.l_used = static_cast<uint32_t>(sm["l_used"].as_int());
          ev.l_max = static_cast<uint32_t>(sm["l_max"].as_int());
          ev.wanted_l = static_cast<uint32_t>(sm["wanted_l"].as_int());
          ev.rec_l = static_cast<uint32_t>(sm["rec_l"].as_int());
          ev.cause = sm["cause"].as_string();
          if (const Value* sl = sm.find("slots"))
            for (const Value& x : sl->items()) ev.slots.push_back(static_cast<uint8_t>(x.as_int()));
          if (const Value* lf = sm.find("late_fill")) ev.late_fill = lf->as_bool();
          for (const Value& x : (*ml)["rtt"].items()) {
            RelayEvent::LcapRtt r;
            r.slot = static_cast<uint8_t>(x["slot"].as_int());
            r.p50_ms = static_cast<uint32_t>(x["p50_ms"].as_int());
            r.q_ms = static_cast<uint32_t>(x["q_ms"].as_int());
            r.hist_s = static_cast<uint32_t>(x["hist_s"].as_int());
            r.match_s = static_cast<uint32_t>(x["match_s"].as_int());
            ev.rtt.push_back(r);
          }
        } else {
          CHECK_MSG(false, name + ": unknown relay event " + blt2::app::json::dump(e));
          ++mism;
          continue;
        }
        what = "relay_event " + blt2::app::json::dump(e);
        run.now += 1000;
        run.lobby->on_relay_event(run.now, ev);
      } else if (st.has("heartbeat")) {
        const Value& h = st["heartbeat"];
        what = "heartbeat " + blt2::app::json::dump(h);
        const auto moved = run.lobby->heartbeat(run.mono0 + static_cast<uint64_t>(h["mono_ms"].as_int()) * 1000,
                                                run.wall0 + static_cast<uint64_t>(h["wall_ms"].as_int()) * 1000);
        std::vector<std::string> want;
        for (const Value& m : st["moved"].items()) want.push_back(m.as_string());
        if (moved != want) {
          ++mism;
          CHECK_MSG(false, name + " step " + std::to_string(idx) + " " + what + "\n    want moved: " + join_lines(want) +
                               "\n    got moved:  " + join_lines(moved));
        }
      } else {
        CHECK_MSG(false, name + ": unknown step");
        ++mism;
        continue;
      }
      std::vector<std::string> want_relay;
      for (const Value& cmd : st["relay"].items()) want_relay.push_back(canon_relay(cmd));
      if (run.relay.log != want_relay) {
        ++mism;
        CHECK_MSG(false, name + " step " + std::to_string(idx) + " " + what.substr(0, 160) + " relay\n    want: " +
                             join_lines(want_relay) + "\n    got:  " + join_lines(run.relay.log));
      }
    }
  }
  std::printf("  golden lobby_transcripts.json: %d transcripts, %d steps, %d requests\n", transcripts, steps, reqs);
  CHECK_EQ(transcripts, 11);  // v3.1 LCAP + B10: lcap, lcap_off; v3.1 B13: bets, bets_off; BAHIS2: bets_party, bets_out;
                              // 3.6 C-PAY-ODA: cush; 3.6 D-KAHIN: bets_lock; 3.6 TURBO-BOMBA: turbo
  CHECK(steps >= 80);
  CHECK_EQ(mism, 0);
}

// v3.1 LCAP33 (ruling 111; lcap.rs clamp_pick / room_ceiling): the stepper runs 33..150 ms (L = 2..9).
TEST(lobby, lcap_pick_clamp_and_room_ceiling_33) {
  CHECK_EQ(lcap_clamp_pick(0), 2u);
  CHECK_EQ(lcap_clamp_pick(1), 2u);
  CHECK_EQ(lcap_clamp_pick(2), 2u);
  CHECK_EQ(lcap_clamp_pick(3), 3u);
  CHECK_EQ(lcap_clamp_pick(9), 9u);
  CHECK_EQ(lcap_clamp_pick(12), 9u);
  CHECK_EQ(lcap_room_ceiling(std::nullopt, 9), 5u);          // no pick: 83 ms
  CHECK_EQ(lcap_room_ceiling(std::optional<uint32_t>(2), 5), 2u);   // 33 ms is below a --l-max 5 bound: it works
  CHECK_EQ(lcap_room_ceiling(std::optional<uint32_t>(1), 9), 2u);
  CHECK_EQ(lcap_room_ceiling(std::optional<uint32_t>(8), 5), 5u);   // the bound is still the hard limit
}

// v3.1 NAME-SEAT (lobby.rs / lobby_party.rs extend_seats; net/blt2-net/tests/seat_map.rs): the relay's SeatMap is
// latched per match and listed as the players' "aid" (after caps) while the match runs, in every room.
TEST(lobby, seat_map_aids_while_the_match_runs) {
  F2 f(true);
  const std::string r0 = f.req(std::string("{\"CreateRoom\":{\"room_name\":\"Ev\",\"player_name\":\"Ali\",\"client_ip_override\":null,") +
                               kCapsDesk + "}}");
  const std::string t0 = F2::token_of(r0);
  const std::string t1 = F2::token_of(f.req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Veli\",\"client_ip_override\":null}}", "192.168.1.21"));
  f.req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Can\",\"client_ip_override\":null}}", "192.168.1.22");
  auto poll = [&]() {
    return f.req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"player_token\":\"" + t1 + "\"}}", "192.168.1.21");
  };
  auto seat_map = [&](uint32_t room, std::array<uint8_t, 8> aids) {
    RelayEvent ev;
    ev.kind = RelayEvent::Kind::SeatMap;
    ev.room = room;
    ev.aids = aids;
    f.lobby->on_relay_event(f.now, ev);
  };
  const uint8_t N = 0xFF;
  CHECK(poll().find("\"aid\"") == std::string::npos);
  f.req("{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + t0 + "\"}}");
  CHECK(!f.relay.open_rooms().empty());
  const uint32_t rr = f.relay.open_rooms()[0].id;
  CHECK(poll().find("\"aid\"") == std::string::npos);
  seat_map(rr + 1, {{0, 1, 2, N, N, N, N, N}});   // another relay room: nothing here
  CHECK(poll().find("\"aid\"") == std::string::npos);
  // slot 2 associated before slot 1: aids 0, 2, 1; the field follows the caps (LobbyPlayerExt order)
  seat_map(rr, {{0, 2, 1, N, N, N, N, N}});
  std::string p = poll();
  CHECK(p.find("\"is_host\":true,\"caps\":{\"parent\":true,\"lan_server\":true,\"lan_port\":26700,\"hostmig\":true},\"aid\":0}") !=
        std::string::npos);
  CHECK(p.find("\"name\":\"Veli\"") != std::string::npos && p.find("\"is_host\":false,\"aid\":2}") != std::string::npos);
  CHECK(p.find("\"is_host\":false,\"aid\":1}") != std::string::npos);
  // latched: no aid for slot 2 now (a re-association gap) keeps its 1; aid 1 given to slot 1 moves it there
  seat_map(rr, {{0, 2, N, N, N, N, N, N}});
  CHECK(poll().find("\"is_host\":false,\"aid\":1}") != std::string::npos);
  seat_map(rr, {{0, 1, N, N, N, N, N, N}});
  p = poll();
  CHECK(p.find("\"is_host\":false,\"aid\":1}") != std::string::npos && p.find("\"aid\":2") == std::string::npos);
  std::map<uint8_t, uint8_t> m;
  CHECK(merge_seat_map(m, {{0, N, 3, N, N, N, 9, N}}));
  CHECK(!merge_seat_map(m, {{N, N, N, N, N, N, N, N}}));
  CHECK(m.size() == 2 && m[0] == 0 && m[2] == 3);
  // the match ends: no aid any more
  RelayEvent empty;
  empty.kind = RelayEvent::Kind::RoomEmpty;
  empty.room = rr;
  f.lobby->on_relay_event(f.now, empty);
  CHECK(poll().find("\"aid\"") == std::string::npos);
}

// ---- 3.6 D-KUCUK H-341 (lobby_spect.rs a_returning_station_sees_and_places_its_seats_bets): a returning station's picks

TEST(lobby, a_returning_station_sees_and_places_its_seats_bets) {
  const std::string W = "8c1e5502a0376bd40011223344556677889900aabbccddeeff00112233445566";
  for (const bool bets_on : {false, true}) {
    StubRelay relay;
    LobbyConfig c;
    c.local_ip = "192.168.1.5";
    c.spectate = c.rejoin = true;
    c.bets = bets_on;
    Lobby lobby(c, &relay);
    uint64_t now = 1000000;
    auto req = [&](const std::string& json, const char* ip = "192.168.1.20") {
      LobbyRequest r;
      if (!parse_lobby_request(json, &r)) return std::string("PARSE");
      now += 1;
      return lobby_response_line(lobby.handle(now, r, *ip4_parse(ip)));
    };
    auto field = [](const std::string& s, const std::string& key) {
      const std::string k = "\"" + key + "\":\"";
      const size_t a = s.find(k) + k.size();
      return s.substr(a, s.find('"', a) - a);
    };
    const std::string t0 = F2::token_of(req("{\"CreateRoom\":{\"room_name\":\"Ev\",\"player_name\":\"Ali\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}"));
    const std::string t1 = F2::token_of(req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Veli\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}", "192.168.1.21"));
    const std::string t2 = F2::token_of(req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Can\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}", "192.168.1.22"));
    req("{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"engine\":\"jit-a64\",\"player_token\":\"" + t0 + "\"}}");
    CHECK(!relay.open_rooms().empty());
    const uint32_t rr = relay.open_rooms()[0].id;
    const std::string k1 = field(req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"player_token\":\"" + t1 + "\"}}", "192.168.1.21"), "rejoin");
    CHECK_EQ(k1.size(), size_t(32));
    RelayEvent sm;
    sm.kind = RelayEvent::Kind::SeatMap;
    sm.room = rr;
    sm.aids = {{0, 1, 2, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};
    lobby.on_relay_event(now, sm);
    RelayEvent gone;
    gone.kind = RelayEvent::Kind::MemberState;
    gone.room = rr;
    gone.slot = 1;
    gone.state = "gone";
    lobby.on_relay_event(now, gone);
    auto bet = [&](int slot, const std::string& tok, const std::string& body) {
      return req("{\"SetBet\":{\"room_id\":\"ODA-001\",\"slot\":" + std::to_string(slot) + ",\"player_token\":\"" + tok + "\"," + body + "}}");
    };
    const std::string live = bet(0, t0, "\"pick\":2,\"pts\":5,\"rnd\":256");
    CHECK_EQ(live.find("\"RoomState\"") != std::string::npos, bets_on);
    const std::string rj = req("{\"RejoinRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"rejoin_key\":\"" + k1 + "\",\"watch\":\"" + W + "\",\"client_build\":\"u3-app-3.5\",\"net_proto\":2}}", "192.168.1.21");
    CHECK(rj.find("\"Spectating\"") != std::string::npos);
    const std::string st = field(rj, "spect_token");
    if (!bets_on) {
      CHECK(rj.find("\"bets\"") == std::string::npos);
      CHECK(bet(1, st, "\"pick\":0,\"pts\":4,\"rnd\":256").find("\"Error\"") != std::string::npos);
      continue;
    }
    CHECK(rj.find("\"bets\":{\"slots\":[0,1,2],\"list\":[{\"slot\":0,\"pick\":2,\"pts\":5,\"rnd\":256") != std::string::npos);
    // its own seat's pick with the registration's token: taken, answered with Spectating listing both picks
    const std::string a = bet(1, st, "\"pick\":0,\"pts\":4,\"rnd\":256");
    CHECK(a.find("\"Spectating\"") != std::string::npos);
    CHECK(a.find("\"list\":[{\"slot\":0,\"pick\":2,\"pts\":5,\"rnd\":256") != std::string::npos);
    CHECK(a.find("{\"slot\":1,\"pick\":0,\"pts\":4,\"rnd\":256") != std::string::npos);
    const std::string po = req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + t0 + "\"}}");
    CHECK(po.find("\"bets\":[{\"slot\":0,\"pick\":2,\"pts\":5,\"rnd\":256") != std::string::npos);
    CHECK(po.find("{\"slot\":1,\"pick\":0,\"pts\":4,\"rnd\":256") != std::string::npos);
    // the lock: another pick with 3 or fewer alive is refused, the same pick is not
    const std::string lk = "\"rnd\":256,\"alive\":7,\"at\":100";
    CHECK(bet(1, st, "\"pick\":2,\"pts\":4,\"rnd\":256,\"alive\":15,\"at\":90").find("\"Spectating\"") != std::string::npos);   // 4 alive: a change is taken
    CHECK(bet(1, st, "\"pick\":1,\"pts\":3," + lk).find("\"Error\"") != std::string::npos);
    CHECK(bet(1, st, "\"pick\":2,\"pts\":4," + lk).find("\"Spectating\"") != std::string::npos);
    // another seat, another token: unauthorised
    const std::string e1 = bet(2, st, "\"pick\":0,\"pts\":4,\"rnd\":256");
    CHECK(e1.find("Yetkisiz istek.") != std::string::npos);
    CHECK(bet(0, st, "\"pick\":0,\"pts\":4,\"rnd\":256").find("Yetkisiz istek.") != std::string::npos);
    CHECK(bet(1, t2, "\"pick\":0,\"pts\":4,\"rnd\":256").find("Yetkisiz istek.") != std::string::npos);
    // the match ends: the credential goes with the registration
    RelayEvent empty;
    empty.kind = RelayEvent::Kind::RoomEmpty;
    empty.room = rr;
    lobby.on_relay_event(now, empty);
    CHECK(bet(1, st, "\"pick\":0,\"pts\":4,\"rnd\":256").find("\"Error\"") != std::string::npos);
  }
}

// 3.7 N-DONUS (H-424; lobby_spect.rs tests, the rejoin round trip): the seat of a returning station shows "gone" while it catches up,
// "connected" with its driving session's round trip once the relay gives it the seat back (SpectState "live"), "gone" again when that
// session ends or the registration leaves
TEST(lobby, a_returning_station_that_plays_shows_connected) {
  const std::string W = "8c1e5502a0376bd40011223344556677889900aabbccddeeff00112233445566";
  StubRelay relay;
  LobbyConfig c;
  c.local_ip = "192.168.1.5";
  c.spectate = c.rejoin = true;
  Lobby lobby(c, &relay);
  uint64_t now = 1000000;
  auto req = [&](const std::string& json, const char* ip = "192.168.1.20") {
    LobbyRequest r;
    if (!parse_lobby_request(json, &r)) return std::string("PARSE");
    now += 1;
    return lobby_response_line(lobby.handle(now, r, *ip4_parse(ip)));
  };
  auto field = [](const std::string& s, const std::string& key) {
    const std::string k = "\"" + key + "\":\"";
    const size_t a = s.find(k) + k.size();
    return s.substr(a, s.find('"', a) - a);
  };
  const std::string t0 = F2::token_of(req("{\"CreateRoom\":{\"room_name\":\"Ev\",\"player_name\":\"Ali\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}"));
  const std::string t1 = F2::token_of(req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Veli\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}", "192.168.1.21"));
  req("{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"engine\":\"jit-a64\",\"player_token\":\"" + t0 + "\"}}");
  CHECK(!relay.open_rooms().empty());
  const uint32_t rr = relay.open_rooms()[0].id;
  const std::string k1 = field(req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"player_token\":\"" + t1 + "\"}}", "192.168.1.21"), "rejoin");
  CHECK_EQ(k1.size(), size_t(32));
  auto ev = [&](RelayEvent::Kind k, uint8_t slot, const std::string& state, uint32_t rtt = 0) {
    RelayEvent e;
    e.kind = k;
    e.room = rr;
    e.slot = slot;
    e.state = state;
    e.rtt_ms = rtt;
    lobby.on_relay_event(now, e);
  };
  RelayEvent sm;
  sm.kind = RelayEvent::Kind::SeatMap;
  sm.room = rr;
  sm.aids = {{0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};
  lobby.on_relay_event(now, sm);
  ev(RelayEvent::Kind::MemberState, 1, "gone");
  // slot 1's row as the owner's poll shows it: "<net_state>/<rtt_ms>"
  auto row1 = [&]() {
    const std::string po = req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + t0 + "\"}}");
    const size_t a = po.find("\"slot\":1,");
    if (a == std::string::npos) return std::string("none");
    const size_t e = po.find('}', a);
    const std::string p = po.substr(a, e - a);
    auto val = [&](const std::string& key) {
      const size_t q = p.find("\"" + key + "\":");
      if (q == std::string::npos) return std::string("-");
      size_t v = q + key.size() + 3, w = v;
      while (w < p.size() && p[w] != ',' && p[w] != '}') ++w;
      std::string x = p.substr(v, w - v);
      if (!x.empty() && x.front() == '"') x = x.substr(1, x.size() - 2);
      return x;
    };
    return val("net_state") + "/" + val("rtt_ms");
  };
  CHECK_EQ(row1().substr(0, 5), std::string("gone/"));
  const std::string rj = req("{\"RejoinRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"rejoin_key\":\"" + k1 + "\",\"watch\":\"" + W + "\",\"client_build\":\"u3-app-3.5\",\"net_proto\":2}}", "192.168.1.21");
  CHECK(rj.find("\"Spectating\"") != std::string::npos);
  if (rj.find("\"Spectating\"") == std::string::npos) std::fprintf(stderr, "  rejoin answer: %s\n", rj.c_str());
  const size_t sp = rj.find("\"spect\":");
  CHECK(sp != std::string::npos);
  const uint8_t idx = static_cast<uint8_t>(std::atoi(rj.c_str() + sp + 8));
  ev(RelayEvent::Kind::SpectRtt, idx, "", 37);
  CHECK_EQ(row1().substr(0, 5), std::string("gone/"));   // catching up: not playing yet
  ev(RelayEvent::Kind::SpectState, idx, "live");
  CHECK_EQ(row1(), std::string("connected/37"));
  ev(RelayEvent::Kind::SpectState, idx, "gone");
  CHECK_EQ(row1().substr(0, 5), std::string("gone/"));
  // live again, then the registration leaves (LeaveSpectate with its end reason): the seat is gone again
  ev(RelayEvent::Kind::SpectState, idx, "live");
  CHECK_EQ(row1(), std::string("connected/37"));
  req("{\"LeaveSpectate\":{\"room_id\":\"ODA-001\",\"spect\":" + std::to_string(idx) + ",\"spect_token\":\"" + field(rj, "spect_token") +
      "\",\"end\":\"diverged_rec@100029\"}}", "192.168.1.21");
  CHECK_EQ(row1().substr(0, 5), std::string("gone/"));
}

// 3.7 N-HOSTDONUS (N-DONUS REV-1; lobby_spect.rs a_returned_players_second_departure_has_its_own_reason): the reason of the FIRST
// departure ("left") ends with the return: a drop after it is a drop; a second leave on purpose is "left" again
TEST(lobby, a_returned_players_second_departure_has_its_own_reason) {
  const std::string W = "8c1e5502a0376bd40011223344556677889900aabbccddeeff00112233445566";
  // how the return ends: "" = its session drops, else LeaveSpectate with this `end` ("-" = none, a 3.6 app)
  const std::pair<std::string, bool> cases[] = {{"", false}, {"link", false}, {"diverged_rec@9", false}, {"gave_up", true}, {"user", true}, {"-", true}};
  // 3.7 N-CILA (KI-4): `gone_first` = the session's end reaches the lobby before the LeaveSpectate
  for (int k = 0; k < 12; ++k) {
    const auto& [end, want_left] = cases[k / 2];
    const bool gone_first = k % 2 == 1;
    StubRelay relay;
    LobbyConfig c;
    c.local_ip = "192.168.1.5";
    c.spectate = c.rejoin = true;
    Lobby lobby(c, &relay);
    uint64_t now = 1000000;
    auto req = [&](const std::string& json, const char* ip = "192.168.1.20") {
      LobbyRequest r;
      if (!parse_lobby_request(json, &r)) return std::string("PARSE");
      now += 1;
      return lobby_response_line(lobby.handle(now, r, *ip4_parse(ip)));
    };
    auto field = [](const std::string& s, const std::string& key) {
      const std::string k = "\"" + key + "\":\"";
      const size_t a = s.find(k) + k.size();
      return s.substr(a, s.find('"', a) - a);
    };
    const std::string t0 = F2::token_of(req("{\"CreateRoom\":{\"room_name\":\"Ev\",\"player_name\":\"Ali\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}"));
    const std::string t1 = F2::token_of(req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Veli\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}", "192.168.1.21"));
    req("{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"engine\":\"jit-a64\",\"player_token\":\"" + t0 + "\"}}");
    const uint32_t rr = relay.open_rooms()[0].id;
    const std::string k1 = field(req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"player_token\":\"" + t1 + "\"}}", "192.168.1.21"), "rejoin");
    auto ev = [&](RelayEvent::Kind k, uint8_t slot, const std::string& state) {
      RelayEvent e;
      e.kind = k;
      e.room = rr;
      e.slot = slot;
      e.state = state;
      lobby.on_relay_event(now, e);
    };
    RelayEvent sm;
    sm.kind = RelayEvent::Kind::SeatMap;
    sm.room = rr;
    sm.aids = {{0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};
    lobby.on_relay_event(now, sm);
    auto says_left = [&]() {
      return req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + t0 + "\"}}").find("\"gone_why\":\"left\"") != std::string::npos;
    };
    ev(RelayEvent::Kind::MemberLeft, 1, "");
    ev(RelayEvent::Kind::MemberState, 1, "gone");
    CHECK(says_left());
    const std::string rj = req("{\"RejoinRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"rejoin_key\":\"" + k1 + "\",\"watch\":\"" + W + "\",\"client_build\":\"u3-app-3.5\",\"net_proto\":2}}", "192.168.1.21");
    const size_t sp = rj.find("\"spect\":");
    CHECK(sp != std::string::npos);
    if (sp == std::string::npos) return;
    const uint8_t idx = static_cast<uint8_t>(std::atoi(rj.c_str() + sp + 8));
    CHECK(says_left());   // catching up: still the first leave
    ev(RelayEvent::Kind::SpectState, idx, "live");
    CHECK(!says_left());
    if (end.empty()) {
      ev(RelayEvent::Kind::SpectState, idx, "gone");
    } else {
      if (gone_first) ev(RelayEvent::Kind::SpectState, idx, "gone");
      req("{\"LeaveSpectate\":{\"room_id\":\"ODA-001\",\"spect\":" + std::to_string(idx) + ",\"spect_token\":\"" + field(rj, "spect_token") + "\"" +
          (end == "-" ? std::string() : ",\"end\":\"" + end + "\"") + "}}", "192.168.1.21");
    }
    CHECK_EQ(says_left(), want_left);
  }
}

// 3.7 M-PARTI2 (H-384; lobby_spect.rs spect_view, net/blt2-net tests/lobby_spect.rs the_spectating_answer_tells_the_rooms_turbo): the
// Spectating answer of a returning station tells the room's turbo bomb (view.turbo), so its seat follows the room's rule; a room with
// the turbo off writes no field (the 3.6 line)
TEST(lobby, a_spectating_answer_tells_the_rooms_turbo) {
  const std::string W = "8c1e5502a0376bd40011223344556677889900aabbccddeeff00112233445566";
  for (const char* turbo : {",\"turbo\":2", ",\"turbo\":0", ""}) {
    StubRelay relay;
    LobbyConfig c;
    c.local_ip = "192.168.1.5";
    c.spectate = c.rejoin = true;
    c.lcap = true;
    c.l_max_bound = 9;
    Lobby lobby(c, &relay);
    uint64_t now = 1000000;
    auto req = [&](const std::string& json, const char* ip = "192.168.1.20") {
      LobbyRequest r;
      if (!parse_lobby_request(json, &r)) return std::string("PARSE");
      now += 1;
      return lobby_response_line(lobby.handle(now, r, *ip4_parse(ip)));
    };
    auto field = [](const std::string& s, const std::string& key) {
      const std::string k = "\"" + key + "\":\"";
      const size_t a = s.find(k) + k.size();
      return s.substr(a, s.find('"', a) - a);
    };
    const std::string t0 = F2::token_of(req("{\"CreateRoom\":{\"room_name\":\"Ev\",\"player_name\":\"Ali\",\"client_ip_override\":null,\"l_max\":5" +
                                            std::string(turbo) + ",\"watch\":\"" + W + "\"}}"));
    const std::string t1 = F2::token_of(req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Veli\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}", "192.168.1.21"));
    req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Can\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}", "192.168.1.22");
    req("{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"engine\":\"jit-a64\",\"player_token\":\"" + t0 + "\"}}");
    CHECK(!relay.open_rooms().empty());
    if (relay.open_rooms().empty()) continue;
    const uint32_t rr = relay.open_rooms()[0].id;
    const std::string k1 = field(req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"player_token\":\"" + t1 + "\"}}", "192.168.1.21"), "rejoin");
    CHECK_EQ(k1.size(), size_t(32));
    RelayEvent sm;   // (as a_returning_station_sees_and_places_its_seats_bets: three players, the relay's seat map)
    sm.kind = RelayEvent::Kind::SeatMap;
    sm.room = rr;
    sm.aids = {{0, 1, 2, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};
    lobby.on_relay_event(now, sm);
    RelayEvent gone;
    gone.kind = RelayEvent::Kind::MemberState;
    gone.room = rr;
    gone.slot = 1;
    gone.state = "gone";
    lobby.on_relay_event(now, gone);
    const std::string rj = req("{\"RejoinRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"rejoin_key\":\"" + k1 + "\",\"watch\":\"" + W +
                               "\",\"client_build\":\"u3-app-3.7\",\"net_proto\":2}}", "192.168.1.21");
    CHECK(rj.find("\"Spectating\"") != std::string::npos);
    if (rj.find("\"Spectating\"") == std::string::npos) std::fprintf(stderr, "  rejoin answer: %s\n", rj.c_str());
    const bool on = std::string(turbo) == ",\"turbo\":2";
    CHECK_EQ(rj.find("\"turbo\":2") != std::string::npos, on);
    if (!on) CHECK(rj.find("turbo") == std::string::npos);
    const std::string st = field(rj, "spect_token");
    const size_t si = rj.find("\"spect\":");
    const int spect = si == std::string::npos ? 0 : std::atoi(rj.c_str() + si + 8);
    const std::string p = req("{\"PollSpectate\":{\"room_id\":\"ODA-001\",\"spect\":" + std::to_string(spect) + ",\"spect_token\":\"" + st + "\"}}", "192.168.1.21");
    CHECK(p.find("\"Spectating\"") != std::string::npos);
    CHECK_EQ(p.find("\"turbo\":2") != std::string::npos, on);
  }
}

// 3.7 X-GIRIS (H-222; net/blt2-net tests/lobby_spect.rs the_spectating_answer_tells_the_rooms_cush): the room's "Yetişme payı" in the
// Spectating answer (view.cush); "Oyuncu" writes no field (the 3.6 line)
TEST(lobby, a_spectating_answer_tells_the_rooms_cush) {
  const std::string W = "8c1e5502a0376bd40011223344556677889900aabbccddeeff00112233445566";
  for (const char* cush : {",\"cush\":4", ",\"cush\":0", ""}) {
    StubRelay relay;
    LobbyConfig c;
    c.local_ip = "192.168.1.5";
    c.spectate = c.rejoin = true;
    c.lcap = true;
    c.l_max_bound = 9;
    Lobby lobby(c, &relay);
    uint64_t now = 1000000;
    auto req = [&](const std::string& json, const char* ip = "192.168.1.20") {
      LobbyRequest r;
      if (!parse_lobby_request(json, &r)) return std::string("PARSE");
      now += 1;
      return lobby_response_line(lobby.handle(now, r, *ip4_parse(ip)));
    };
    auto field = [](const std::string& s, const std::string& key) {
      const std::string k = "\"" + key + "\":\"";
      const size_t a = s.find(k) + k.size();
      return s.substr(a, s.find('"', a) - a);
    };
    const std::string t0 = F2::token_of(req("{\"CreateRoom\":{\"room_name\":\"Ev\",\"player_name\":\"Ali\",\"client_ip_override\":null,\"l_max\":5" +
                                            std::string(cush) + ",\"watch\":\"" + W + "\"}}"));
    const std::string t1 = F2::token_of(req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Veli\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}", "192.168.1.21"));
    req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Can\",\"client_ip_override\":null,\"watch\":\"" + W + "\"}}", "192.168.1.22");
    req("{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"engine\":\"jit-a64\",\"player_token\":\"" + t0 + "\"}}");
    CHECK(!relay.open_rooms().empty());
    if (relay.open_rooms().empty()) continue;
    const uint32_t rr = relay.open_rooms()[0].id;
    const std::string k1 = field(req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"player_token\":\"" + t1 + "\"}}", "192.168.1.21"), "rejoin");
    CHECK_EQ(k1.size(), size_t(32));
    RelayEvent sm;   // (as a_returning_station_sees_and_places_its_seats_bets: three players, the relay's seat map)
    sm.kind = RelayEvent::Kind::SeatMap;
    sm.room = rr;
    sm.aids = {{0, 1, 2, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};
    lobby.on_relay_event(now, sm);
    RelayEvent gone;
    gone.kind = RelayEvent::Kind::MemberState;
    gone.room = rr;
    gone.slot = 1;
    gone.state = "gone";
    lobby.on_relay_event(now, gone);
    const std::string rj = req("{\"RejoinRoom\":{\"room_id\":\"ODA-001\",\"slot\":1,\"rejoin_key\":\"" + k1 + "\",\"watch\":\"" + W +
                               "\",\"client_build\":\"u3-app-3.7\",\"net_proto\":2}}", "192.168.1.21");
    CHECK(rj.find("\"Spectating\"") != std::string::npos);
    if (rj.find("\"Spectating\"") == std::string::npos) std::fprintf(stderr, "  rejoin answer: %s\n", rj.c_str());
    const bool on = *cush != 0;
    const std::string want = on ? std::string(cush).substr(1) + "}" : std::string("\"cush\"");
    CHECK_EQ(rj.find(want) != std::string::npos, on);
    if (!on) CHECK(rj.find("cush") == std::string::npos);
    const std::string st = field(rj, "spect_token");
    const size_t si = rj.find("\"spect\":");
    const int spect = si == std::string::npos ? 0 : std::atoi(rj.c_str() + si + 8);
    const std::string p = req("{\"PollSpectate\":{\"room_id\":\"ODA-001\",\"spect\":" + std::to_string(spect) + ",\"spect_token\":\"" + st + "\"}}", "192.168.1.21");
    CHECK(p.find("\"Spectating\"") != std::string::npos);
    CHECK_EQ(p.find(want) != std::string::npos, on);
  }
}

// ---- 3.5 SW-ODA (ruling 148): the host device's own member leaving closes the room

namespace {
struct Oda {
  StubRelay relay;
  std::unique_ptr<Lobby> lobby;
  uint64_t now = 1000000;
  const char* host_ip = "127.0.0.1";    // the in-process host app's own seat
  const char* member_ip = "192.168.1.20";
  Oda(bool closes, bool hostmig) {
    LobbyConfig c;
    c.local_ip = "192.168.1.5";
    c.hostmig = hostmig;
    c.host_leave_closes = closes;
    lobby = std::make_unique<Lobby>(c, &relay);
  }
  std::string req(const std::string& json, const char* ip) {
    LobbyRequest r;
    if (!parse_lobby_request(json, &r)) return "PARSE";
    return lobby_response_line(lobby->handle(now, r, *ip4_parse(ip)));
  }
  std::string create(const char* name, const char* ip, bool caps) {
    return req(std::string("{\"CreateRoom\":{\"room_name\":\"") + name + "\",\"player_name\":\"Host\",\"client_ip_override\":null" +
                   (caps ? std::string(",") + kCapsSwitch : std::string()) + "}}", ip);
  }
  std::string join(const char* id, const char* name, const char* ip, bool caps) {
    return req(std::string("{\"JoinRoom\":{\"room_id\":\"") + id + "\",\"player_name\":\"" + name + "\",\"client_ip_override\":null" +
                   (caps ? std::string(",") + kCapsSwitch : std::string()) + "}}", ip);
  }
  std::string poll(const char* id, int slot, const std::string& tok, const char* ip) {
    return req("{\"PollRoom\":{\"room_id\":\"" + std::string(id) + "\",\"slot\":" + std::to_string(slot) + ",\"player_token\":\"" + tok + "\"}}", ip);
  }
  std::string leave(const char* id, int slot, const std::string& tok, const char* ip) {
    return req("{\"LeaveRoom\":{\"room_id\":\"" + std::string(id) + "\",\"slot\":" + std::to_string(slot) + ",\"player_token\":\"" + tok + "\"}}", ip);
  }
};
const char* kGone = "{\"Error\":{\"message\":\"Oda bulunamadi.\"}}";
}  // namespace

TEST(oda, host_leave_closes_the_room_for_everyone) {
  for (bool hostmig : {false, true}) {
    Oda o(true, hostmig);
    const std::string t0 = F2::token_of(o.create("Ev", o.host_ip, hostmig));
    const std::string t1 = F2::token_of(o.join("ODA-001", "Ali", o.member_ip, hostmig));
    const std::string t2 = F2::token_of(o.join("ODA-001", "Veli", o.member_ip, hostmig));
    CHECK(o.poll("ODA-001", 1, t1, o.member_ip).find("RoomState") != std::string::npos);
    CHECK(o.lobby->room_count() == 1 && o.relay.open_rooms().empty());
    CHECK(o.leave("ODA-001", 0, t0, o.host_ip).find("LeftRoom") != std::string::npos);
    CHECK_EQ(o.lobby->room_count(), size_t(0));   // closed at once, not handed to Ali
    CHECK_EQ(o.poll("ODA-001", 1, t1, o.member_ip), std::string(kGone));   // the members' RoomClosed card
    CHECK_EQ(o.poll("ODA-001", 2, t2, o.member_ip), std::string(kGone));
    CHECK(o.req("\"ListRooms\"", o.member_ip).find("ODA-001") == std::string::npos);
  }
}

TEST(oda, host_leave_during_a_match_closes_the_relay_room) {
  Oda o(true, false);
  const std::string t0 = F2::token_of(o.create("Ev", o.host_ip, false));
  const std::string t1 = F2::token_of(o.join("ODA-001", "Ali", o.member_ip, false));
  o.req("{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + t0 + "\"}}", o.host_ip);
  CHECK(!o.relay.open_rooms().empty());
  const uint32_t rid = o.relay.open_rooms()[0].id;
  o.leave("ODA-001", 0, t0, o.host_ip);
  CHECK_EQ(o.lobby->room_count(), size_t(0));
  CHECK(o.relay.open_rooms().empty());
  CHECK(std::find(o.relay.log.begin(), o.relay.log.end(), "close " + std::to_string(rid)) != o.relay.log.end());
  CHECK_EQ(o.poll("ODA-001", 1, t1, o.member_ip), std::string(kGone));
}

TEST(oda, flag_off_and_remote_hosts_are_unchanged) {
  // flag off: the room passes to the next member as before
  Oda off(false, false);
  const std::string t0 = F2::token_of(off.create("Ev", off.host_ip, false));
  const std::string t1 = F2::token_of(off.join("ODA-001", "Ali", off.member_ip, false));
  off.leave("ODA-001", 0, t0, off.host_ip);
  CHECK_EQ(off.lobby->room_count(), size_t(1));
  CHECK(off.poll("ODA-001", 1, t1, off.member_ip).find("\"is_host\":true") != std::string::npos);
  // flag on, a member (another address) leaves: the room stays; a remote creator leaving hands the room over
  Oda on(true, false);
  const std::string a0 = F2::token_of(on.create("Ev", on.member_ip, false));   // created from another address
  const std::string a1 = F2::token_of(on.join("ODA-001", "Ali", "192.168.1.21", false));
  on.leave("ODA-001", 0, a0, on.member_ip);
  CHECK_EQ(on.lobby->room_count(), size_t(1));
  CHECK(on.poll("ODA-001", 1, a1, "192.168.1.21").find("\"is_host\":true") != std::string::npos);
  Oda on2(true, false);
  const std::string h0 = F2::token_of(on2.create("Ev", on2.host_ip, false));
  const std::string h1 = F2::token_of(on2.join("ODA-001", "Ali", on2.member_ip, false));
  on2.leave("ODA-001", 1, h1, on2.member_ip);
  CHECK_EQ(on2.lobby->room_count(), size_t(1));   // a member's leave never closes the room
  CHECK(on2.poll("ODA-001", 0, h0, on2.host_ip).find("RoomState") != std::string::npos);
}

TEST(oda, the_servers_own_address_is_the_host_device_too) {
  // the console's own IP instead of 127.0.0.1 (the 'lanhostip' NRO token)
  Oda o(true, false);
  const std::string t0 = F2::token_of(o.create("Ev", "192.168.1.5", false));
  o.join("ODA-001", "Ali", o.member_ip, false);
  o.leave("ODA-001", 0, t0, "192.168.1.5");
  CHECK_EQ(o.lobby->room_count(), size_t(0));
}

TEST(oda, owner_stays_with_the_host_device_while_its_app_is_silent) {
  // AND11-2: a silent (backgrounded) host app, 8 s, with the server alive: the owner must not move to a member
  for (bool closes : {false, true}) {
    Oda o(closes, true);
    const std::string t0 = F2::token_of(o.create("Ev", o.host_ip, true));
    const std::string t1 = F2::token_of(o.join("ODA-001", "Ali", o.member_ip, true));
    for (int i = 0; i < 8; ++i) {
      o.now += 1000000;
      o.poll("ODA-001", 1, t1, o.member_ip);
    }
    const std::string p = o.poll("ODA-001", 1, t1, o.member_ip);
    if (closes) {
      CHECK(p.find("\"slot\":0,\"name\":\"Host\"") != std::string::npos && p.find("\"is_host\":true") != std::string::npos);
      CHECK(p.find("\"slot\":1,\"name\":\"Ali\",\"ip\":\"192.168.1.20\",\"game_udp_port\":26711,\"ready\":false,\"is_host\":false") != std::string::npos);
      CHECK(p.find("Oda sahibi artik") == std::string::npos);
    } else {
      CHECK(p.find("Oda sahibi artik Ali") != std::string::npos);   // the 3.1 behaviour it replaces
    }
    // it comes back: still the owner
    if (closes) CHECK(o.poll("ODA-001", 0, t0, o.host_ip).find("\"slot\":0,\"name\":\"Host\"") != std::string::npos);
  }
}

TEST(oda, host_device_seat_that_times_out_closes_the_room) {
  Oda o(true, false);
  o.create("Ev", o.host_ip, false);
  const std::string t1 = F2::token_of(o.join("ODA-001", "Ali", o.member_ip, false));
  // the host seat polls nothing for 30 s while the member keeps polling
  for (int i = 0; i < 30; ++i) {
    o.now += 1000000;
    o.poll("ODA-001", 1, t1, o.member_ip);
    o.lobby->tick(o.now);
  }
  CHECK_EQ(o.lobby->room_count(), size_t(0));
  CHECK_EQ(o.poll("ODA-001", 1, t1, o.member_ip), std::string(kGone));
}

TEST(oda, rename_and_recreate_leaves_one_room) {
  Oda o(true, false);
  o.create("Eski Ad", o.host_ip, false);
  const std::string t1 = F2::token_of(o.join("ODA-001", "Ali", o.member_ip, false));
  // the host app creates its new room without a leave (the rename path lost its old seat)
  o.create("Yeni Ad", o.host_ip, false);
  const std::string list = o.req("\"ListRooms\"", o.member_ip);
  CHECK(list.find("Eski Ad") == std::string::npos && list.find("Yeni Ad") != std::string::npos);
  CHECK_EQ(o.lobby->room_count(), size_t(1));
  CHECK_EQ(o.poll("ODA-001", 1, t1, o.member_ip), std::string(kGone));
  // rooms of other (remote) owners are never touched by it
  o.create("Uzak", o.member_ip, false);
  o.create("Yeni Ad 2", o.host_ip, false);
  const std::string l2 = o.req("\"ListRooms\"", o.member_ip);
  CHECK(l2.find("Uzak") != std::string::npos && l2.find("Yeni Ad 2") != std::string::npos && l2.find("\"Yeni Ad\"") == std::string::npos);
}

TEST(oda, close_all_rooms_counts_the_members_to_wait_for) {
  Oda o(true, false);
  o.create("Ev", o.host_ip, false);
  o.join("ODA-001", "Ali", o.member_ip, false);
  o.join("ODA-001", "Veli", o.member_ip, false);
  CHECK_EQ(o.lobby->close_all_rooms(), size_t(2));
  CHECK_EQ(o.lobby->room_count(), size_t(0));
  CHECK_EQ(o.lobby->close_all_rooms(), size_t(0));
}

// 3.7 Q-CILA1 LAN46: the host device's own leave counts a close that members wait for (the in-process server's stop drain then keeps
// answering "Oda bulunamadi."); a room left alone by its host, or a member's leave, does not count
TEST(oda, host_close_with_members_is_counted_for_the_stop_drain) {
  Oda o(true, true);
  const std::string t0 = F2::token_of(o.create("Ev", o.host_ip, true));
  CHECK_EQ(o.lobby->host_closes_with_members(), uint64_t(0));
  const std::string t1 = F2::token_of(o.join("ODA-001", "Ali", o.member_ip, true));
  CHECK(o.leave("ODA-001", 1, t1, o.member_ip).find("LeftRoom") != std::string::npos);
  CHECK_EQ(o.lobby->host_closes_with_members(), uint64_t(0));
  CHECK(o.leave("ODA-001", 0, t0, o.host_ip).find("LeftRoom") != std::string::npos);   // alone in it: nobody waits
  CHECK_EQ(o.lobby->host_closes_with_members(), uint64_t(0));
  const std::string u0 = F2::token_of(o.create("Ev", o.host_ip, true));
  const std::string u1 = F2::token_of(o.join("ODA-002", "Ali", o.member_ip, true));
  CHECK(o.leave("ODA-002", 0, u0, o.host_ip).find("LeftRoom") != std::string::npos);
  CHECK_EQ(o.lobby->host_closes_with_members(), uint64_t(1));
  CHECK_EQ(o.poll("ODA-002", 1, u1, o.member_ip), std::string(kGone));
  CHECK_EQ(o.lobby->close_all_rooms(), size_t(0));   // nothing left to close: the drain needs the count above
}

// 3.6 A-BAGLANAMAYAN (H-110; lobby.rs a_child_that_never_binds_is_dropped_at_the_bound and the two after it): a ticketed seat
// whose relay session is not up when bind_secs ran out is dropped from the starting match; an unbound host undoes the start.
namespace {
struct NB {
  F2 f{true};
  std::string t[3];
  NB() {
    t[0] = F2::token_of(f.req(std::string("{\"CreateRoom\":{\"room_name\":\"Ev\",\"player_name\":\"Ali\",\"client_ip_override\":null,") + kCapsDesk + "}}"));
    t[1] = F2::token_of(f.req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Veli\",\"client_ip_override\":null}}", "192.168.1.21"));
    t[2] = F2::token_of(f.req("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Can\",\"client_ip_override\":null}}", "192.168.1.22"));
    f.req("{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + t[0] + "\"}}");
  }
  void state(uint8_t slot, const char* st) {
    RelayEvent ev;
    ev.kind = RelayEvent::Kind::MemberState;
    ev.room = f.relay.open_rooms()[0].id;
    ev.slot = slot;
    ev.state = st;
    ev.rtt_ms = 5;
    f.lobby->on_relay_event(f.now, ev);
  }
  std::string poll(int slot) {
    return f.req("{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":" + std::to_string(slot) + ",\"player_token\":\"" + t[slot] + "\"}}",
                 slot == 0 ? "192.168.1.20" : slot == 1 ? "192.168.1.21" : "192.168.1.22");
  }
  // `secs` later, every seat polling every 5 s (nobody is stale), ticking the lobby
  void advance(uint64_t secs) {
    for (uint64_t i = 0; i < secs; i += 5) {
      f.now += 5000000;
      for (int s = 0; s < 3; ++s) poll(s);
      f.lobby->tick(f.now);
    }
  }
};
size_t count_of(const std::string& hay, const std::string& needle) {
  size_t n = 0;
  for (size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + 1)) ++n;
  return n;
}
}  // namespace

TEST(lobby, a_child_that_never_binds_is_dropped_at_the_bound) {
  NB n;
  n.state(0, "connected");
  n.state(1, "connected");
  n.advance(35);   // 35 s: not yet
  std::string p = n.poll(0);
  CHECK(p.find("\"in_game\":true") != std::string::npos && p.find("nobind") == std::string::npos);
  n.advance(10);   // 45 s: dropped
  p = n.poll(0);
  CHECK(p.find("\"in_game\":true") != std::string::npos);   // the match goes on for the others
  CHECK(p.find("\"slot\":2") != std::string::npos);
  CHECK_EQ(count_of(p, "\"gone_why\":\"nobind\""), size_t(1));
  CHECK_EQ(count_of(p, "[Sistem] Can oyuna bağlanamadı; oyun onsuz sürüyor."), size_t(1));
  CHECK(p.find("\"net_state\":\"gone\"") != std::string::npos);
  // its own poll says the same (that is how the failed member learns why); the check runs once per match
  CHECK_EQ(count_of(n.poll(2), "\"gone_why\":\"nobind\""), size_t(1));
  n.advance(30);
  CHECK_EQ(count_of(n.poll(0), "oyuna bağlanamadı"), size_t(1));
  // a late bind makes it a seat of the match again
  n.state(2, "connected");
  p = n.poll(0);
  CHECK(p.find("nobind") == std::string::npos);
  // the match ends: the next one starts clean
  RelayEvent ev;
  ev.kind = RelayEvent::Kind::RoomEmpty;
  ev.room = n.f.relay.open_rooms()[0].id;
  n.f.lobby->on_relay_event(n.f.now, ev);
  CHECK(n.poll(0).find("\"in_game\":false") != std::string::npos);
}

TEST(lobby, a_host_that_never_binds_undoes_the_start) {
  NB n;
  n.state(1, "connected");
  n.advance(45);
  const std::string p = n.poll(1);
  CHECK(p.find("\"in_game\":false") != std::string::npos);
  CHECK(p.find("net_state") == std::string::npos);
  CHECK_EQ(count_of(p, "(host); oyun iptal edildi"), size_t(1));
  CHECK_EQ(count_of(p, "oyun onsuz suruyor"), size_t(0));
  // the room can start again
  n.f.req("{\"StartGame\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"" + n.t[0] + "\"}}");
  CHECK(n.poll(0).find("\"in_game\":true") != std::string::npos);
}

TEST(lobby, bound_rooms_nobody_bound_and_bind_secs_zero_keep_the_old_rules) {
  {  // everybody bound: nothing changes
    NB n;
    n.state(0, "connected");
    n.state(1, "connected");
    n.state(2, "connected");
    n.advance(60);
    const std::string p = n.poll(0);
    CHECK(p.find("\"in_game\":true") != std::string::npos && p.find("baglanamadi") == std::string::npos && p.find("bağlanamadı") == std::string::npos);
  }
  {  // nobody bound: 60 s still waits, 95 s is the old "kimse baglanmadi" undo
    NB n;
    n.advance(60);
    CHECK(n.poll(0).find("\"in_game\":true") != std::string::npos);
    n.advance(35);
    const std::string p = n.poll(0);
    CHECK(p.find("\"in_game\":false") != std::string::npos && p.find("kimse baglanmadi") != std::string::npos);
  }
  {  // off
    NB n;
    n.f.lobby->cfg.bind_secs = 0;
    n.state(0, "connected");
    n.advance(80);
    const std::string p = n.poll(0);
    CHECK(p.find("\"in_game\":true") != std::string::npos && p.find("nobind") == std::string::npos);
  }
}
