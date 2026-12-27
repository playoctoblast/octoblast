// app20/lansrv/tests/test_voice.cpp -- ctest lansrv_voice: the voice hub port (voice_hub.h), its IO shell
// (voice_shell.h) and the server wiring (docs/V3_LANSRV.md §17):
//   * the Rust VoiceHub transcripts vectors/voice_*.txt (normal, forged, unknown key, replay, oversize, rate limits,
//     room and global caps, member leave): every output datagram byte for byte and in order, the counters after
//     every operation;
//   * vectors/voice_dir.txt: the lobby's voice directory (lobby.rs voice_sync) next to the lobby's responses;
//   * the hub-side decoders on the B2V/1 golden vectors (net/blt2-net/tests/golden/b2v1_vectors.txt);
//   * the shell: the bounded queue, oversize, the sendto budget, the Switch proposal;
//   * end to end over loopback (POSIX; LANSRV_TEST_PORT_BASE + 10..13): two and four members through a real
//     blt2-lansrv Server with the lobby's tokens, a leave (BYE REMOVED), voice off (no answer), a suspension that
//     recreates the sockets while voice sessions live on.
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "lobby.h"
#include "lobby_wire.h"
#include "server.h"
#include "chan_exchange.h"
#include "test_main.h"
#include "voice_hub.h"
#include "voice_shell.h"

using namespace lansrv;
namespace bv = blt2::voice;

namespace {

constexpr uint64_t TEST_HELLO_KEY = 0x5EED5EED5EED5EEDull;  // the HELLO table's slot-hash key in the transcripts

std::string hexs(const uint8_t* p, size_t n) { return bv::to_hex(p, n); }

std::pair<Ip4, uint16_t> ipport(const std::string& s) {
  const size_t c = s.rfind(':');
  return {*ip4_parse(s.substr(0, c)), static_cast<uint16_t>(std::stoul(s.substr(c + 1)))};
}

std::string k_line(const VoiceHub& h) {
  std::string s = "K";
  for (const auto& f : h.counters.fields())
    if (f.second) s += " " + std::string(f.first) + "=" + std::to_string(f.second);
  s += " sessions=" + std::to_string(h.session_count()) + " rooms=" + std::to_string(h.room_count());
  return s;
}

HubConfig parse_cfg(const std::string& rest) {
  HubConfig c;
  for (const auto& kv : lt::split(rest)) {
    const size_t e = kv.find('=');
    const std::string k = kv.substr(0, e), v = kv.substr(e + 1);
    if (k == "member_kbps") c.member_kbps = static_cast<uint32_t>(std::stoul(v));
    else if (k == "member_pps") c.member_pps = std::strtod(v.c_str(), nullptr);
    else if (k == "max_speakers") c.max_speakers = static_cast<uint8_t>(std::stoul(v));
    else if (k == "room_kbps") c.room_kbps = static_cast<uint32_t>(std::stoul(v));
    else if (k == "global_kbps") c.global_kbps = static_cast<uint32_t>(std::stoul(v));
    else if (k == "max_sessions") c.max_sessions = std::stoul(v);
    else if (k == "session_timeout_us") c.session_timeout_us = std::stoull(v);
    else if (k == "speaker_hold_us") c.speaker_hold_us = std::stoull(v);
    else if (k == "hello_burst") c.hello_burst = std::strtod(v.c_str(), nullptr);
    else if (k == "hello_per_s") c.hello_per_s = std::strtod(v.c_str(), nullptr);
    else if (k == "hello_future_ms") c.hello_future_ms = std::stoull(v);   // SEC5-REV-1 (written only when not 0)
    else CHECK_MSG(false, "unknown cfg key " + k);
  }
  return c;
}

struct TranscriptResult {
  int ops = 0, outs = 0, mism = 0;
};

// Replays one voice_<name>.txt through a fresh C++ VoiceHub.
TranscriptResult replay_voice(const std::string& file, uint64_t key = TEST_HELLO_KEY) {
  TranscriptResult r;
  const auto lines = lt::vector_lines(file);
  std::unique_ptr<VoiceHub> hub;
  bool ended = false;
  for (size_t i = 0; i < lines.size() && r.mism < 6; ++i) {
    const std::string& l = lines[i];
    const auto sp = l.find(' ');
    const std::string op = l.substr(0, sp);
    const std::string rest = sp == std::string::npos ? "" : l.substr(sp + 1);
    if (op == "scenario") continue;
    if (op == "end") {
      ended = true;
      continue;
    }
    if (op == "cfg") {
      hub = std::make_unique<VoiceHub>(parse_cfg(rest), key);
      continue;
    }
    if (!hub) {
      CHECK_MSG(false, file + ": an operation before cfg");
      ++r.mism;
      break;
    }
    const auto a = lt::split(rest);
    if (op == "D") {
      const uint64_t now = lt::u64(a[0]);
      if (a[1] == "room") {
        std::vector<std::pair<uint8_t, std::string>> m;
        if (a.size() > 3 && a[3] != "-") {
          for (const auto& e : lt::split(a[3], ',')) {
            const size_t c = e.find(':');
            const auto t = lt::unhex(e.substr(c + 1));
            m.emplace_back(static_cast<uint8_t>(std::stoul(e.substr(0, c))), std::string(t.begin(), t.end()));
          }
        }
        hub->on_cmd(now, VoiceCmd::room(a[2], m));
      } else {
        hub->on_cmd(now, VoiceCmd::close(a[2]));
      }
    } else if (op == "I") {
      const uint64_t now = lt::u64(a[0]);
      const auto src = ipport(a[1]);
      const auto d = lt::unhex(a.size() > 2 ? a[2] : "-");
      hub->on_datagram(now, src.first, src.second, d.data(), d.size());
    } else if (op == "P") {
      hub->poll(lt::u64(a[0]));
    } else {
      CHECK_MSG(false, file + ": unknown op " + op);
      ++r.mism;
      continue;
    }
    ++r.ops;
    // the outputs, in order, then the counters
    std::vector<std::string> got;
    for (const auto& o : hub->take_out()) got.push_back("o " + ip4_str(o.ip) + ":" + std::to_string(o.port) + " " + hexs(o.bytes.data(), o.bytes.size()));
    std::vector<std::string> want;
    while (i + 1 < lines.size() && lines[i + 1].compare(0, 2, "o ") == 0) want.push_back(lines[++i]);
    r.outs += static_cast<int>(want.size());
    if (got != want) {
      ++r.mism;
      std::string g, w;
      for (const auto& x : got) g += "\n      " + x.substr(0, 160);
      for (const auto& x : want) w += "\n      " + x.substr(0, 160);
      CHECK_MSG(false, file + " line " + std::to_string(i) + " after `" + l.substr(0, 120) + "`: outputs differ\n    want:" + w +
                           "\n    got:" + g);
    }
    if (i + 1 >= lines.size() || lines[i + 1].compare(0, 2, "K ") != 0) {
      CHECK_MSG(false, file + ": no K line after `" + l.substr(0, 80) + "`");
      ++r.mism;
      continue;
    }
    const std::string kw = lines[++i];
    const std::string kg = k_line(*hub);
    if (kg != kw) {
      ++r.mism;
      CHECK_MSG(false, file + " line " + std::to_string(i) + " after `" + l.substr(0, 120) + "`:\n    want: " + kw + "\n    got:  " + kg);
    }
  }
  CHECK_MSG(ended, file + ": no end line");
  return r;
}

}  // namespace

TEST(voice, rust_hub_transcripts_byte_for_byte) {
  const char* files[] = {"voice_normal.txt", "voice_forged.txt", "voice_unknown.txt",   "voice_replay.txt", "voice_path.txt", "voice_lan_clock.txt", "voice_oversize.txt",
                         "voice_rate.txt",   "voice_caps_room.txt", "voice_caps_global.txt", "voice_leave.txt"};
  int ops = 0, outs = 0;
  for (const char* f : files) {
    const auto r = replay_voice(f);
    CHECK_MSG(r.mism == 0, std::string(f) + ": " + std::to_string(r.mism) + " mismatch(es)");
    CHECK_MSG(r.ops > 10, std::string(f) + ": too few operations");
    ops += r.ops;
    outs += r.outs;
  }
  std::printf("  voice transcripts: %zu files, %d operations, %d datagrams out, all identical\n", sizeof files / sizeof *files, ops,
              outs);
}

// The HELLO table's slot hash differs from Rust's by design (D7); with any key the transcripts whose sources never
// share a slot are the same. Two more keys: the rate scenario (the only one where a shared slot would show) passes
// unless two of its six sources collide, which the generator's three Rust instances also exclude for their keys.
TEST(voice, transcripts_do_not_depend_on_the_hello_key) {
  for (uint64_t key : {1ull, 0xDEADBEEFCAFEF00Dull}) {
    const auto r = replay_voice("voice_rate.txt", key);
    CHECK_EQ(r.mism, 0);
  }
}

// ---- the lobby's voice directory (lobby.rs voice_sync) against vectors/voice_dir.txt

namespace {
struct DirReplay {
  std::unique_ptr<StubRelay> relay;
  std::unique_ptr<Lobby> lobby;
  std::vector<std::string> tokens;
  std::vector<std::string> vkeys;   // SEC-3: $V<k> voice keys (first seen first, as lobby_vec.rs)
  std::vector<VoiceCmd> cmds;
  uint64_t now = 1000;
  size_t log_seen = 0;

  void reset(const std::string& local, bool party) {
    relay = std::make_unique<StubRelay>();
    relay->set_party_supported(party);
    LobbyConfig c;
    c.local_ip = local;
    c.party = party;
    lobby = std::make_unique<Lobby>(c, relay.get());
    lobby->set_voice([this](VoiceCmd v) { cmds.push_back(std::move(v)); });
    tokens.clear();
    vkeys.clear();
    log_seen = 0;
  }
  std::string subst_in(std::string s) const {
    for (size_t k = tokens.size(); k-- > 0;) {
      const std::string ph = "$T" + std::to_string(k);
      for (size_t p = s.find(ph); p != std::string::npos; p = s.find(ph, p + tokens[k].size())) s.replace(p, ph.size(), tokens[k]);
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
    const std::string vk = "\"voice_key\":\"";   // SEC-3
    if (size_t q = s.find(vk); q != std::string::npos) {
      const size_t a = q + vk.size();
      const size_t e = s.find('"', a);
      const std::string v = s.substr(a, e - a);
      size_t k = std::find(vkeys.begin(), vkeys.end(), v) - vkeys.begin();
      if (k == vkeys.size()) vkeys.push_back(v);
      s = s.substr(0, a) + "$V" + std::to_string(k) + s.substr(e);
    }
    const std::string tk = "\"ticket\":\"b2t1.";
    for (size_t q = s.find(tk); q != std::string::npos; q = s.find(tk)) {
      const size_t a = q + std::strlen("\"ticket\":\"");
      const size_t e = s.find('"', a);
      s = s.substr(0, a) + "$K" + s.substr(e);
    }
    return s;
  }
  std::string relay_log() {
    std::string s;
    for (; log_seen < relay->log.size(); ++log_seen) s += (s.empty() ? "" : " | ") + relay->log[log_seen];
    return s;
  }
  std::vector<std::string> voice_lines() {
    std::vector<std::string> out;
    for (const auto& c : cmds) {
      if (c.kind == VoiceCmd::Kind::CloseRoom) {
        out.push_back("voice close " + c.room_id);
        continue;
      }
      std::string m;
      for (const auto& e : c.members) {
        // SEC-3: the directory carries voice keys ($V<k>, first seen first), never tokens
        size_t k = std::find(vkeys.begin(), vkeys.end(), e.second) - vkeys.begin();
        if (k == vkeys.size()) vkeys.push_back(e.second);
        m += (m.empty() ? "" : ",") + std::to_string(e.first) + ":$V" + std::to_string(k);
      }
      out.push_back("voice room " + c.room_id + " " + (m.empty() ? "-" : m));
    }
    cmds.clear();
    std::sort(out.begin(), out.end());
    return out;
  }
};
}  // namespace

TEST(voice, lobby_directory_matches_lobby_rs) {
  DirReplay rp;
  const auto lines = lt::vector_lines("voice_dir.txt");
  int reqs = 0, vcmds = 0, mism = 0;
  auto check_tail = [&](size_t& i) {
    // the relay line (if any), then the voice lines (sorted)
    const std::string rl = rp.relay_log();
    if (i + 1 < lines.size() && lines[i + 1].compare(0, 6, "relay ") == 0) {
      if (rl != lines[i + 1].substr(6)) {
        ++mism;
        CHECK_MSG(false, "voice_dir relay log at line " + std::to_string(i + 1));
      }
      ++i;
    } else if (!rl.empty()) {
      ++mism;
      CHECK_MSG(false, "voice_dir: unexpected relay log at line " + std::to_string(i) + ": " + rl);
    }
    std::vector<std::string> want;
    while (i + 1 < lines.size() && lines[i + 1].compare(0, 6, "voice ") == 0) want.push_back(lines[++i]);
    const auto got = rp.voice_lines();
    vcmds += static_cast<int>(want.size());
    if (got != want) {
      ++mism;
      std::string g, w;
      for (const auto& x : got) g += "\n      " + x;
      for (const auto& x : want) w += "\n      " + x;
      CHECK_MSG(false, "voice_dir directory after line " + std::to_string(i) + "\n    want:" + w + "\n    got:" + g);
    }
  };
  for (size_t i = 0; i < lines.size() && mism < 6; ++i) {
    const std::string& l = lines[i];
    const auto sp = l.find(' ');
    const std::string op = l.substr(0, sp);
    const std::string rest = sp == std::string::npos ? "" : l.substr(sp + 1);
    if (op == "cfg") {
      auto a = lt::split(rest);
      rp.reset(a[0], a[1] == "1");
      std::vector<std::string> want;
      while (i + 1 < lines.size() && lines[i + 1].compare(0, 6, "voice ") == 0) want.push_back(lines[++i]);
      CHECK(rp.voice_lines() == want);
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
      rp.now += 1;
      LobbyRequest req;
      const std::string line = parse_lobby_request(body, &req) ? lobby_response_line(rp.lobby->handle(rp.now, req, peer))
                                                                : lobby_response_line(lobby_error("Gecersiz istek."));
      const std::string got = rp.subst_out(line);
      ++reqs;
      if (i + 1 >= lines.size() || lines[i + 1].compare(0, 5, "resp ") != 0 || lines[i + 1].substr(5) != got) {
        ++mism;
        CHECK_MSG(false, "voice_dir response at line " + std::to_string(i) + "\n    got: " + got.substr(0, 300));
      }
      ++i;
      check_tail(i);
    } else if (op == "ev") {
      auto a = lt::split(rest);
      RelayEvent ev;
      if (a[0] == "empty") {
        ev.kind = RelayEvent::Kind::RoomEmpty;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
      } else {
        ev.kind = RelayEvent::Kind::MemberState;
        ev.room = static_cast<uint32_t>(std::stoul(a[1]));
        ev.slot = static_cast<uint8_t>(std::stoul(a[2]));
        ev.state = a[3];
        ev.rtt_ms = static_cast<uint32_t>(std::stoul(a[4]));
      }
      rp.now += 1;
      rp.lobby->on_relay_event(rp.now, ev);
      check_tail(i);
    } else {
      CHECK_MSG(false, "voice_dir: unknown op " + op);
      ++mism;
    }
  }
  CHECK(reqs > 500);
  CHECK(vcmds > 100);
  CHECK_EQ(mism, 0);
  std::printf("  voice_dir: %d requests, %d directory commands, identical\n", reqs, vcmds);
}

// ---- decoders on the B2V/1 golden vectors (the C++ client's and Rust's shared file)

TEST(voice, hub_decoders_on_the_golden_vectors) {
  std::map<std::string, std::string> g;
  {
    const std::string text = lt::read_file(lt::golden_dir() + "/../b2v1_vectors.txt");
    size_t p = 0;
    while (p < text.size()) {
      size_t e = text.find('\n', p);
      if (e == std::string::npos) e = text.size();
      const std::string l = text.substr(p, e - p);
      p = e + 1;
      const size_t eq = l.find(" = ");
      if (!l.empty() && l[0] != '#' && eq != std::string::npos) g[l.substr(0, eq)] = l.substr(eq + 3);
    }
  }
  CHECK(g.count("hello") && g.count("ping"));
  const auto hello = lt::unhex(g["hello"]);
  const auto h = bv::parse_header(hello.data(), hello.size());
  CHECK(h && h->kind == bv::kind::Hello && h->session_id == 0x1122334455667788ull);
  const auto hb = decode_hello(hello.data() + 16, hello.size() - 16 - bv::kTagLen);   // a HELLO is clear (all AAD)
  CHECK(hb && hb->room_id == "ODA-7" && hb->slot == 3 && hb->client_time_ms == 1761000000123ull && hb->proto == bv::kProto);
  // the hub's keys are the golden ones: the golden HELLO authenticates, the golden WELCOME's key is s2c
  const auto k = bv::derive_keys(g["token"], g["room"], 3, 0x1122334455667788ull);
  auto ping = lt::unhex(g["ping"]);
  CHECK(bv::open(ping.data(), ping.size(), k.c2s));   // SEC-3 (B2V/2): the PING body is sealed
  const auto pb = decode_ping(ping.data() + 16, ping.size() - 16 - bv::kTagLen);
  CHECK(pb && pb->first == 77 && pb->second);
  CHECK(bv::verify(hello.data(), hello.size(), k.c2s));
  const auto w = lt::unhex(g["welcome"]);
  CHECK(bv::verify(w.data(), w.size(), k.s2c));
  // a hub whose room ODA-7 seats the golden token at slot 3 opens the golden session and answers with WELCOME
  VoiceHub hub(HubConfig{}, TEST_HELLO_KEY);
  hub.on_cmd(1, VoiceCmd::room("ODA-7", {{3, g["token"]}}));
  hub.on_datagram(10, *ip4_parse("192.168.1.9"), 40000, hello.data(), hello.size());
  const auto out = hub.take_out();
  CHECK_EQ(out.size(), size_t(1));
  CHECK(out.size() == 1 && bv::verify(out[0].bytes.data(), out[0].bytes.size(), k.s2c) && out[0].bytes[3] == bv::kind::Welcome);
  // malformed bodies (edges of each length check)
  const uint8_t empty[1] = {0};
  CHECK(!decode_hello(empty, 0));
  CHECK(!decode_hello(empty, 1));
  std::vector<uint8_t> b = {5, 'O', 'D', 'A', '-', '7', 3, 0, 1, 2, 3, 4, 5, 6, 7, 8, 1, 0, 0, 0};
  CHECK(decode_hello(b.data(), b.size()));
  CHECK(!decode_hello(b.data(), b.size() - 1));
  b.push_back(0);
  CHECK(!decode_hello(b.data(), b.size()));
  const uint8_t p8[8] = {1, 0, 0, 0, 1, 0, 0, 0};
  CHECK(decode_ping(p8, 8) && !decode_ping(p8, 7) && !decode_ping(p8, 0));
}

// ---- the IO shell

// SEC5-REV-1 (hub.rs sec5_rev1_lan_hub_accepts_any_client_time, sec1_12_far_future_hello_time_is_refused): the
// future-time bound is off in LAN mode (a host's own clock is often wrong) and 15 minutes on a dedicated config.
TEST(voice, hello_future_bound_is_dedicated_only) {
  const uint64_t now_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                    std::chrono::system_clock::now().time_since_epoch())
                                                    .count());
  auto try_hello = [&](uint64_t future_ms, uint64_t client_ms) {
    HubConfig c;
    c.hello_future_ms = future_ms;
    VoiceHub hub(c, TEST_HELLO_KEY);
    hub.on_cmd(1, VoiceCmd::room("ODA-1", {{0, "tok00"}}));
    bv::Hello h;
    h.room_id = "ODA-1";
    h.slot = 0;
    h.client_time_ms = client_ms;
    const auto k = bv::derive_keys("tok00", "ODA-1", 0, 77);
    const auto d = bv::seal(bv::kind::Hello, 77, 1, h.encode(), k.c2s);
    hub.on_datagram(10, *ip4_parse("10.0.0.1"), 40000, d.data(), d.size());
    const auto out = hub.take_out();
    CHECK_EQ(out.size(), size_t(1));
    return out.size() == 1 && out[0].bytes[3] == bv::kind::Welcome;
  };
  // LAN (0): an hour ahead, an hour behind the host clock, a day ahead: all accepted
  CHECK(try_hello(0, now_ms + 3600000));
  CHECK(try_hello(0, now_ms - 3600000));
  CHECK(try_hello(0, now_ms + 86400000));
  // dedicated (15 min): 14 minutes ahead accepted, 16 minutes refused
  CHECK(try_hello(900000, now_ms + 14 * 60000));
  CHECK(!try_hello(900000, now_ms + 16 * 60000));
}

TEST(voice, shell_queue_is_bounded_and_oversize_is_counted) {
  VoiceShellConfig c;
  c.queue_cap = 4;
  VoiceShell sh(c);  // no thread started: the test drains with run_once_for_test
  const uint8_t d[30] = {0xB2, 0x56};
  int ok = 0;
  for (int k = 0; k < 10; ++k) ok += sh.push(*ip4_parse("10.0.0.1"), 40000, d, sizeof d) ? 1 : 0;
  CHECK_EQ(ok, 4);
  std::vector<uint8_t> big(641, 0xB2);
  CHECK(!sh.push(*ip4_parse("10.0.0.1"), 40000, big.data(), big.size()));
  sh.run_once_for_test(1000);
  const auto s = sh.snapshot();
  CHECK_EQ(s.counters.drop_queue_full, uint64_t(6));
  CHECK_EQ(s.counters.rx_dgrams, uint64_t(5));  // 4 queued + the oversize one
  CHECK_EQ(s.counters.drop_bad, uint64_t(5));   // all malformed
  CHECK_EQ(s.counters.rx_bytes, uint64_t(4 * 30 + 641));
  CHECK_EQ(s.proc_dgrams, uint64_t(4));
  // the ring is free again
  for (int k = 0; k < 4; ++k) CHECK(sh.push(*ip4_parse("10.0.0.1"), 40000, d, sizeof d));
  CHECK(sh.snapshot().json().find("\"drop_queue_full\": 6") != std::string::npos);
}

TEST(voice, shell_sendto_budget_drops_over_it) {
  VoiceShellConfig c;
  c.send_per_s = 10.0;
  c.send_burst = 3.0;
  VoiceShell sh(c);
  // a room of 8 seats; 8 HELLOs ask for 8 WELCOMEs at one instant: 3 fit the burst, 5 are over the budget
  std::vector<std::pair<uint8_t, std::string>> m;
  for (uint8_t s = 0; s < 8; ++s) m.emplace_back(s, "tok" + std::to_string(s));
  sh.command(VoiceCmd::room("ODA-001", m));
  for (uint8_t s = 0; s < 8; ++s) {
    bv::Hello h;
    h.room_id = "ODA-001";
    h.slot = s;
    h.client_time_ms = 1;
    const auto k = bv::derive_keys("tok" + std::to_string(s), "ODA-001", s, 100 + s);
    const auto d = bv::seal(bv::kind::Hello, 100 + s, 1, h.encode(), k.c2s);
    CHECK(sh.push(*ip4_parse("10.0.0." + std::to_string(s + 1)), 40000, d.data(), d.size()));
  }
  sh.run_once_for_test(1000);
  const auto snap = sh.snapshot();
  CHECK_EQ(snap.counters.sessions_created, uint64_t(8));
  CHECK_EQ(snap.counters.tx_dgrams, uint64_t(8));
  CHECK_EQ(snap.drop_send_budget, uint64_t(5));
  CHECK_EQ(snap.send_errors, uint64_t(3));  // no socket handed over: the 3 within budget fail to send
  CHECK(snap.json().find("\"drop_send_budget\": 5") != std::string::npos);
}

TEST(voice, switch_host_proposal_is_tighter_than_the_desktop) {
  const VoiceShellConfig d, s = VoiceShellConfig::switch_host();
  CHECK_EQ(d.queue_cap, size_t(1024));
  CHECK_EQ(d.send_per_s, 0.0);
  CHECK_EQ(d.hub.max_sessions, size_t(1024));
  CHECK_EQ(d.hub.global_kbps, uint32_t(32768));
  CHECK(s.queue_cap < d.queue_cap && s.hub.max_sessions < d.hub.max_sessions && s.send_per_s >= 1400.0);
  // member, speaker and room caps stay blt2-server's
  CHECK_EQ(s.hub.member_kbps, d.hub.member_kbps);
  // [3.6 H-095] switch_host() defaults to kDefaultVoiceTalkers (7); the low-level VoiceShellConfig() hub keeps hub.rs's 4
  CHECK_EQ(int(s.hub.max_speakers), kDefaultVoiceTalkers);
  CHECK_EQ(int(d.hub.max_speakers), 4);
  CHECK_EQ(s.hub.room_kbps, room_kbps_for_speakers(uint8_t(kDefaultVoiceTalkers)));
  CHECK_EQ(s.hub.global_kbps, s.hub.room_kbps);
  // v3.1 VOICE8: 4 talkers are exactly the sizes above; 7 scale the room cap, the queue and the sendto budget
  const VoiceShellConfig s4 = VoiceShellConfig::switch_host(4), s7 = VoiceShellConfig::switch_host(7);
  CHECK_EQ(s4.hub.max_speakers, uint8_t(4));
  CHECK_EQ(s4.hub.room_kbps, uint32_t(2048));
  CHECK_EQ(s4.queue_cap, size_t(256));
  CHECK_EQ(s4.send_per_s, 1600.0);
  CHECK_EQ(s4.send_burst, 320.0);
  CHECK_EQ(s7.hub.max_speakers, uint8_t(7));
  CHECK_EQ(s7.hub.room_kbps, uint32_t(3584));
  CHECK_EQ(s7.hub.global_kbps, s7.hub.room_kbps);
  CHECK_EQ(s7.queue_cap, size_t(448));
  CHECK(s7.send_per_s >= 7.0 * 7.0 * 50.0);
  CHECK_EQ(VoiceShellConfig::switch_host(1).send_per_s, 1600.0);  // never below the 3.0 budget
}

// v3.1 VOICE8 (hub.rs room_kbps_for_speakers): the room cap that goes with a talker cap
TEST(voice, room_kbps_for_speakers_matches_the_rust_hub) {
  CHECK_EQ(room_kbps_for_speakers(1), uint32_t(2048));
  CHECK_EQ(room_kbps_for_speakers(4), uint32_t(2048));
  CHECK_EQ(room_kbps_for_speakers(5), uint32_t(2560));
  CHECK_EQ(room_kbps_for_speakers(7), uint32_t(3584));
  CHECK_EQ(room_kbps_for_speakers(8), uint32_t(4096));
}

// ---- end to end through a Server on loopback

#if !defined(_WIN32)
namespace {

uint16_t VP(int k) {
  static const int base = [] {
    const char* e = std::getenv("LANSRV_TEST_PORT_BASE");
    const int v = e ? std::atoi(e) : 0;
    return v > 0 && v < 65500 ? v : 28430;
  }();
  return static_cast<uint16_t>(base + 10 + k);
}

// SEC-2: through the B2L/3 channel (tests/chan_exchange.h)
std::string lobby_line(uint16_t port, const std::string& req) { return lansrv_test::chan_exchange(port, req); }

// SEC-3 (SEC1-02): each seat's voice key (its JoinedRoom's room.voice_key) by its lobby token: B2V/2 keys come from it
std::map<std::string, std::string>& voice_keys() {
  static std::map<std::string, std::string> m;
  return m;
}
std::string voice_key_of(const std::string& token) {
  auto it = voice_keys().find(token);
  return it == voice_keys().end() ? token : it->second;
}

std::string field(const std::string& j, const std::string& key) {
  const std::string k = "\"" + key + "\":";
  size_t p = j.find(k);
  if (p == std::string::npos) return "";
  p += k.size();
  if (j[p] == '"') {
    const size_t e = j.find('"', p + 1);
    return j.substr(p + 1, e - p - 1);
  }
  size_t e = p;
  while (e < j.size() && j[e] != ',' && j[e] != '}') ++e;
  return j.substr(p, e - p);
}

// A voice peer: the B2V/1 client side from app20/voice/wire.h (as app20/voice's engine uses it).
struct Peer {
  std::string room;
  uint8_t slot;
  uint64_t sid;
  bv::Keys keys;
  uint32_t tx = 0;
  bv::ReplayWindow rx;
  int sock = -1;
  uint16_t srv;
  Peer(uint16_t port, const std::string& r, uint8_t s, const std::string& token, uint64_t id)
      : room(r), slot(s), sid(id), keys(bv::derive_keys(voice_key_of(token), r, s, id)), srv(port) {
    sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    timeval tv{0, 20000};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7F000001);
    ::bind(sock, reinterpret_cast<sockaddr*>(&a), sizeof a);
  }
  ~Peer() { ::close(sock); }
  void send(uint8_t kind, const std::vector<uint8_t>& body) {
    const auto d = bv::seal(kind, sid, ++tx, body, keys.c2s);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(srv);
    a.sin_addr.s_addr = htonl(0x7F000001);
    ::sendto(sock, d.data(), d.size(), 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
  }
  void hello() {
    bv::Hello h;
    h.room_id = room;
    h.slot = slot;
    h.client_time_ms = 1761000000000ull;
    send(bv::kind::Hello, h.encode());
  }
  void frame(uint32_t seq, uint8_t flags, uint8_t fill) {
    bv::Frame f;
    f.frame_seq = seq;
    f.flags = flags;
    f.level = 50;
    f.opus.assign(40, fill);
    send(bv::kind::Frame, f.encode());
  }
  // (kind, body) of the authenticated datagrams of this session received within ms
  std::vector<std::pair<uint8_t, std::vector<uint8_t>>> events(int ms) {
    std::vector<std::pair<uint8_t, std::vector<uint8_t>>> out;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    uint8_t b[2048];
    while (std::chrono::steady_clock::now() < end) {
      const ssize_t n = ::recv(sock, b, sizeof b, 0);
      if (n <= 0) continue;
      const auto h = bv::parse_header(b, static_cast<size_t>(n));
      if (!h || h->session_id != sid || !rx.check(h->seq) || !bv::open(b, static_cast<size_t>(n), keys.s2c)) continue;
      rx.commit(h->seq);
      out.emplace_back(h->kind, std::vector<uint8_t>(b + 16, b + n - bv::kTagLen));
    }
    return out;
  }
  bool join() {
    for (int k = 0; k < 10; ++k) {
      hello();
      for (const auto& e : events(150))
        if (e.first == bv::kind::Welcome) return true;
    }
    return false;
  }
};

size_t frames_from(const std::vector<std::pair<uint8_t, std::vector<uint8_t>>>& ev, uint8_t slot) {
  size_t n = 0;
  for (const auto& e : ev)
    if (e.first == bv::kind::FrameFwd && bv::decode_fwd(e.second.data(), e.second.size()) && e.second[0] == slot) ++n;
  return n;
}

struct Running {
  Server* srv;
  std::atomic<bool> stop{false};
  std::thread th;
  explicit Running(Server* s) : srv(s), th([this] { srv->run(stop); }) {}
  ~Running() {
    stop = true;
    th.join();
  }
};

ServerOptions vopts(uint16_t port, bool voice) {
  ServerOptions o;
  o.bind_ip = "127.0.0.1";
  o.port = port;
  o.advertise_ip = "127.0.0.1";
  o.advertise_given = true;
  o.lobby_cfg.local_ip = "127.0.0.1";
  if (voice) o.voice = VoiceShellConfig{};
  return o;
}

// host + n-1 joiners: (room id, [(slot, token)])
std::pair<std::string, std::vector<std::pair<uint8_t, std::string>>> make_room(uint16_t port, int n) {
  const std::string c = lobby_line(port, "{\"CreateRoom\":{\"room_name\":\"v\",\"player_name\":\"Host\",\"client_ip_override\":null}}");
  const std::string room = field(c, "room_id");
  std::vector<std::pair<uint8_t, std::string>> seats{{static_cast<uint8_t>(std::stoi(field(c, "assigned_slot"))), field(c, "player_token")}};
  voice_keys()[field(c, "player_token")] = field(c, "voice_key");
  for (int i = 1; i < n; ++i) {
    const std::string j = lobby_line(port, "{\"JoinRoom\":{\"room_id\":\"" + room + "\",\"player_name\":\"P" + std::to_string(i) +
                                               "\",\"client_ip_override\":null}}");
    seats.emplace_back(static_cast<uint8_t>(std::stoi(field(j, "assigned_slot"))), field(j, "player_token"));
    voice_keys()[field(j, "player_token")] = field(j, "voice_key");
  }
  return {room, seats};
}

}  // namespace

// V3_VOICE's two_members_talk_both_ways and four_members_and_leave, through blt2-lansrv's Server and lobby.
TEST(voice, server_two_and_four_members_and_a_leave) {
  Server srv(vopts(VP(0), true), std::make_unique<StubRelay>());
  std::string err;
  CHECK(srv.open(&err));
  auto run = std::make_unique<Running>(&srv);
  {
    auto rs = make_room(VP(0), 2);
    Peer a(VP(0), rs.first, rs.second[0].first, rs.second[0].second, 11);
    Peer b(VP(0), rs.first, rs.second[1].first, rs.second[1].second, 12);
    CHECK(a.join() && b.join());
    for (uint32_t i = 1; i <= 10; ++i) a.frame(i, i == 1 ? bv::frame_flag::Start : 0, static_cast<uint8_t>(i));
    CHECK_EQ(frames_from(b.events(300), rs.second[0].first), size_t(10));
    for (uint32_t i = 1; i <= 5; ++i) b.frame(i, i == 1 ? bv::frame_flag::Start : 0, 1);
    CHECK_EQ(frames_from(a.events(300), rs.second[1].first), size_t(5));
    a.send(bv::kind::Ping, bv::ping_body(9, false));
    bool pong = false;
    for (const auto& e : a.events(200)) {
      const auto p = bv::decode_pong(e.second.data(), e.second.size());
      pong = pong || (e.first == bv::kind::Pong && p && p->nonce == 9 && p->members == 0x03);
    }
    CHECK(pong);
  }
  {
    auto rs = make_room(VP(0), 4);
    std::vector<std::unique_ptr<Peer>> ps;
    for (int i = 0; i < 4; ++i) ps.push_back(std::make_unique<Peer>(VP(0), rs.first, rs.second[i].first, rs.second[i].second, 100 + i));
    for (auto& p : ps) CHECK(p->join());
    for (uint32_t i = 1; i <= 20; ++i) ps[2]->frame(i, i == 1 ? bv::frame_flag::Start : 0, 7);
    for (int i = 0; i < 4; ++i) CHECK_EQ(frames_from(ps[i]->events(200), rs.second[2].first), size_t(i == 2 ? 0 : 20));
    // seat 3 leaves in the lobby: BYE REMOVED, and it hears nothing more
    lobby_line(VP(0), "{\"LeaveRoom\":{\"room_id\":\"" + rs.first + "\",\"slot\":" + std::to_string(rs.second[3].first) +
                          ",\"player_token\":\"" + rs.second[3].second + "\"}}");
    bool removed = false;
    for (const auto& e : ps[3]->events(500))
      removed = removed || (e.first == bv::kind::Bye && bv::decode_code(e.second.data(), e.second.size()) == bv::bye::Removed);
    CHECK(removed);
    for (uint32_t i = 21; i <= 25; ++i) ps[2]->frame(i, 0, 7);
    CHECK_EQ(frames_from(ps[0]->events(200), rs.second[2].first), size_t(5));
    CHECK_EQ(frames_from(ps[3]->events(200), rs.second[2].first), size_t(0));
  }
  run.reset();  // the server thread stops: its stats are read below without a race
  const auto vs = srv.voice_snapshot();
  CHECK(vs && vs->counters.sessions_created >= 6 && vs->counters.frames_fwd >= 10 + 5 + 60 + 5);
  CHECK_EQ(srv.stats().voice_dropped, uint64_t(0));
}

TEST(voice, server_voice_off_answers_nothing) {
  Server srv(vopts(VP(1), false), std::make_unique<StubRelay>());
  std::string err;
  CHECK(srv.open(&err));
  auto run = std::make_unique<Running>(&srv);
  auto rs = make_room(VP(1), 2);
  Peer a(VP(1), rs.first, rs.second[0].first, rs.second[0].second, 21);
  for (int k = 0; k < 5; ++k) a.hello();
  a.frame(1, bv::frame_flag::Start, 1);
  CHECK(a.events(600).empty());
  run.reset();
  CHECK(!srv.voice_snapshot());
  CHECK(srv.stats().voice_dropped >= 6);
}

// A suspension >= t_drop recreates the server's sockets (Wi-Fi may have changed): the voice thread gets the new
// socket, the hub's sessions live on, and the next frames are forwarded through the new socket.
TEST(voice, server_sockets_recreated_voice_goes_on) {
  Server srv(vopts(VP(2), true), std::make_unique<StubRelay>());
  std::string err;
  CHECK(srv.open(&err));
  std::pair<std::string, std::vector<std::pair<uint8_t, std::string>>> rs;
  std::unique_ptr<Peer> a, b;
  {
    Running run(&srv);
    rs = make_room(VP(2), 2);
    a = std::make_unique<Peer>(VP(2), rs.first, rs.second[0].first, rs.second[0].second, 31);
    b = std::make_unique<Peer>(VP(2), rs.first, rs.second[1].first, rs.second[1].second, 32);
    CHECK(a->join() && b->join());
    a->frame(1, bv::frame_flag::Start, 1);
    CHECK_EQ(frames_from(b->events(200), rs.second[0].first), size_t(1));
  }
  srv.inject_gap(6000000);  // >= t_drop: sockets recreated (the room has no host migration: it stays)
  srv.step(1);
  CHECK_EQ(srv.stats().socket_recreations, uint64_t(1));
  CHECK_EQ(srv.lobby().room_count(), size_t(1));
  auto run = std::make_unique<Running>(&srv);
  for (uint32_t i = 2; i <= 6; ++i) a->frame(i, 0, 2);
  CHECK_EQ(frames_from(b->events(300), rs.second[0].first), size_t(5));
  run.reset();
  const auto vs = srv.voice_snapshot();
  CHECK(vs && vs->counters.sessions_created == 2 && vs->send_errors == 0);
}
#endif
