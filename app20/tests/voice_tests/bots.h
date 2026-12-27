// app20/tests/voice_tests/bots.h -- [v3.1 VOICE8] voice bots: up to 7 virtual talkers in a LAN / test room, so one Mac
// and one Switch can hear 7 people talk at once (docs/v31/w1_VOICE8.md). Included by main.cpp (no CMake change:
// app20/CMakeLists.txt is a room identity input); `voice_tests bots ...` is the command line, run_seven() the e2e check.
//
// Each bot takes a free seat of the room through the lobby (JoinRoom: a seated player with its own lobby token, as an
// app; PollRoom every 2 s keeps the seat), opens a B2V/1 voice session for that seat (HELLO with keys from the token, as
// voice/engine.cpp) and streams 20 ms Opus frames of synthetic speech (tests/voice_tests/synth.h: a glottal pulse train
// through moving formants, syllables and pauses; generated here, no recording, no file): each bot its own pitch and
// level, Opus 24 kbps / complexity 5 as the apps, pre-encoded once (a 12 s loop per bot) so the bots cost almost nothing
// while they run. Push-to-talk held all the time, or talk spurts (--talk S --pause S). What the server forwards to the
// bots is counted (who is heard), never decoded or played. Ctrl-C (SIGINT / SIGTERM) ends: BYE, then LeaveRoom.
//
// The bots are lobby seats that never start the game: start the match only after checking on the console (step list
// in docs/v31/w1_VOICE8.md) that the in-game lobby goes on without them.
#pragma once

#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "app/app_api.h"
#include "app/net_sock.h"
#include "synth.h"
#include "voice/codec.h"
#include "voice/engine.h"
#include "voice/wire.h"

namespace blt2::voice::bots {

namespace net = blt2::app::net;

struct BotsConfig {
  std::string server = "127.0.0.1:26790";   // the room's lobby "host:port"; voice goes to the same port over UDP
  std::string room;                         // room id or room name; empty: the one room with a free seat
  int n = 7;                                // bots wanted (1..7; as many as there are free seats)
  double wait_s = 120;                      // wait this long for a room to appear
  double talk_s = 0, pause_s = 0;           // talk spurts of talk_s, then pause_s of silence; 0: talk all the time
  double loud_db = -20, step_db = 3;        // bot i talks at loud_db - i * step_db (RMS of its active parts)
  std::vector<double> level_db;             // tests: the level of each bot (wins over loud_db / step_db)
  std::vector<double> start_s;              // tests: when each bot starts talking (default: all at once)
  int bitrate = 24000, complexity = 5;
  bool log = true;
};

class Bots {
 public:
  explicit Bots(BotsConfig c) : cfg_(std::move(c)) { net::init(); }
  ~Bots() { stop(); }
  Bots(const Bots&) = delete;
  Bots& operator=(const Bots&) = delete;

  // lobby: find the room, take up to cfg.n free seats. False with *err when there is no room or no free seat.
  bool join(std::string* err) {
    lobby_ = app::make_tcp_lobby_client();
    const auto t_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(int64_t(cfg_.wait_s * 1000));
    std::string id;
    for (bool said = false;;) {
      app::ClientRequest lr;
      lr.kind = app::ClientRequest::Kind::ListRooms;
      auto r = lobby_->request(cfg_.server, 0, lr, 1);
      if (r.ok && r.response.kind == app::ServerResponse::Kind::RoomList) {
        std::vector<const app::RoomSummary*> open;
        for (const auto& s : r.response.rooms) {
          if (!cfg_.room.empty() && s.room_id != cfg_.room && s.room_name != cfg_.room) continue;
          if (!s.in_game && s.player_count < s.max_players) open.push_back(&s);
        }
        if (!open.empty()) {
          id = open[0]->room_id;
          if (cfg_.log) {
            std::fprintf(stderr, "[voice-bots] room '%s' (%s): %d of %d seats taken%s\n", open[0]->room_name.c_str(), id.c_str(),
                         open[0]->player_count, open[0]->max_players,
                         open.size() > 1 ? " (more than one room is open: the first; --room NAME picks one)" : "");
          }
          break;
        }
      }
      if (std::chrono::steady_clock::now() >= t_end) {
        *err = r.ok ? "no open room with a free seat on " + cfg_.server : "the lobby at " + cfg_.server + " does not answer";
        return false;
      }
      if (!said && cfg_.log) {
        std::fprintf(stderr, "[voice-bots] waiting for a room on %s (create it in the app; up to %.0f s)\n", cfg_.server.c_str(),
                     cfg_.wait_s);
        said = true;
      }
      std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    room_id_ = id;
    const int want = std::clamp(cfg_.n, 1, 7);
    for (int i = 0; i < want; ++i) {
      app::ClientRequest j;
      j.kind = app::ClientRequest::Kind::JoinRoom;
      j.room_id = id;
      j.player_name = "Bot" + std::to_string(i + 1);
      auto r = lobby_->request(cfg_.server, 0, j, 1);
      if (!r.ok || r.response.kind != app::ServerResponse::Kind::JoinedRoom || !r.response.player_token) {
        if (cfg_.log) {
          std::fprintf(stderr, "[voice-bots] seat %d of %d refused (%s): the room is full or closed\n", i + 1, want,
                       r.ok ? r.response.message.c_str() : r.error.message.c_str());
        }
        break;
      }
      auto b = std::make_unique<Bot>();
      b->index = int(bots_.size());
      b->slot = r.response.assigned_slot;
      b->token = *r.response.player_token;
      b->voice_key = r.response.room.voice_key.value_or(std::string());   // SEC-3
      b->name = j.player_name;
      bots_.push_back(std::move(b));
    }
    if (bots_.empty()) {
      *err = "no free seat in room " + id;
      return false;
    }
    return true;
  }

  // tests: seats taken elsewhere (lobby_room)
  void use_seats(const std::string& room_id, const std::vector<std::pair<int, std::string>>& seats) {
    lobby_ = app::make_tcp_lobby_client();
    room_id_ = room_id;
    for (const auto& s : seats) {
      auto b = std::make_unique<Bot>();
      b->index = int(bots_.size());
      b->slot = s.first;
      b->token = s.second;
      b->name = "Bot" + std::to_string(b->index + 1);
      bots_.push_back(std::move(b));
    }
  }

  // the voice and lobby threads
  bool start(std::string* err) {
    const size_t colon = cfg_.server.rfind(':');
    uint32_t ip = 0;
    std::string why;
    const std::string host = colon == std::string::npos ? cfg_.server : cfg_.server.substr(0, colon);
    const int port = colon == std::string::npos ? 0 : std::atoi(cfg_.server.c_str() + colon + 1);
    if (port <= 0 || port > 65535 || !net::resolve_host_v4(host, ip, &why)) {
      *err = "bad server address " + cfg_.server + " " + why;
      return false;
    }
    srv_.ip = ip;
    srv_.port = uint16_t(port);
    std::mt19937_64 rng(std::random_device{}() ^ uint64_t(Engine::now_us()));
    for (auto& b : bots_) {
      net::IoErr e;
      b->sock = net::udp_socket(false, &e);
      if (b->sock == net::kBadSock) {
        *err = "no UDP socket";
        return false;
      }
      b->session_id = rng() | 1;
      b->keys = derive_keys(b->voice_key.empty() ? b->token : b->voice_key, room_id_, uint8_t(b->slot), b->session_id);
      prepare_audio(*b);
    }
    t0_us_ = Engine::now_us();
    voice_ = std::thread([this] { voice_loop(); });
    poll_ = std::thread([this] { poll_loop(); });
    return true;
  }

  void stop() {
    if (stopped_.exchange(true)) return;
    stop_.store(true);
    if (voice_.joinable()) voice_.join();
    if (poll_.joinable()) poll_.join();
    for (auto& b : bots_) {
      if (b->sock != net::kBadSock) {
        if (b->live) send(*b, kind::Bye, code_body(bye::Quit));
        net::close_sock(b->sock);
        b->sock = net::kBadSock;
      }
      if (lobby_ && !b->token.empty()) {
        app::ClientRequest l;
        l.kind = app::ClientRequest::Kind::LeaveRoom;
        l.room_id = room_id_;
        l.slot = b->slot;
        l.player_token = b->token;
        (void)lobby_->request(cfg_.server, 0, l, 1);
      }
    }
    if (cfg_.log && !bots_.empty()) std::fprintf(stderr, "[voice-bots] %s\n", status_line().c_str());
  }

  const std::string& room_id() const { return room_id_; }
  size_t count() const { return bots_.size(); }
  int slot(size_t i) const { return bots_[i]->slot; }
  int live() const {
    int n = 0;
    for (const auto& b : bots_) n += b->live.load() ? 1 : 0;
    return n;
  }
  uint64_t sent(size_t i) const { return bots_[i]->sent.load(); }
  // the slots a bot heard (frames forwarded to it) in the last status window
  std::string status_line() const {
    std::string s;
    uint64_t sent = 0, heard = 0;
    uint8_t heard_slots = 0, members = 0;
    for (const auto& b : bots_) {
      sent += b->sent.load();
      heard += b->heard.load();
      heard_slots = uint8_t(heard_slots | b->heard_slots.load());
      members = uint8_t(members | b->members.load());
    }
    char buf[320];
    std::snprintf(buf, sizeof buf, "%d of %zu bots live in room %s, seats", live(), bots_.size(), room_id_.c_str());
    s = buf;
    for (const auto& b : bots_) s += " " + std::to_string(b->slot) + (b->live.load() ? "" : "(off)");
    std::snprintf(buf, sizeof buf, "; sent %llu frames, the bots heard %llu frames from seats 0x%02X; voice members 0x%02X",
                  (unsigned long long)sent, (unsigned long long)heard, heard_slots, members);
    return s + buf;
  }

 private:
  struct Bot {
    int index = 0, slot = 0;
    std::string token, name;
    std::string voice_key;   // SEC-3: the seat's voice key from its JoinedRoom (B2V/2's IKM)
    net::sock_t sock = net::kBadSock;
    uint64_t session_id = 0;
    Keys keys;
    uint32_t tx_seq = 0;
    ReplayWindow rx;
    std::atomic<bool> live{false};
    uint64_t next_hello_us = 0, last_ping_us = 0;
    int hellos = 0;
    std::vector<std::vector<uint8_t>> opus;   // the pre-encoded loop
    std::vector<uint8_t> level;               // the level byte of each frame (as the engine's: (dBFS + 60) / 60)
    uint32_t frame_seq = 0;
    bool talking = false;
    std::atomic<uint64_t> sent{0}, heard{0};
    std::atomic<uint8_t> heard_slots{0}, members{0};
  };

  void prepare_audio(Bot& b) {
    const double db = b.index < int(cfg_.level_db.size()) ? cfg_.level_db[size_t(b.index)] : cfg_.loud_db - cfg_.step_db * b.index;
    // pitches 95..215 Hz, a seed per bot: seven different voices
    const std::vector<float> pcm = testsynth::talker(12.0, 95.0 + 20.0 * b.index, 0xB075u + uint32_t(b.index) * 977u, db);
    auto enc = Encoder::create(cfg_.bitrate, std::clamp(cfg_.complexity, 0, 10));
    std::array<int16_t, kFrameSamples> fr{};
    std::vector<uint8_t> pkt(kMaxOpus);
    for (size_t off = 0; enc && off + kFrameSamples <= pcm.size(); off += kFrameSamples) {
      double acc = 0;
      for (int i = 0; i < kFrameSamples; ++i) {
        const float v = std::clamp(pcm[off + size_t(i)], -1.0f, 1.0f);
        fr[size_t(i)] = int16_t(std::lround(v * 32767.0f));
        acc += double(v) * v;
      }
      const double rms_db = 10.0 * std::log10(std::max(acc / kFrameSamples, 1e-18));
      const int len = enc->encode(fr.data(), pkt.data(), int(pkt.size()));
      if (len <= 0) continue;
      b.opus.emplace_back(pkt.begin(), pkt.begin() + len);
      b.level.push_back(uint8_t(std::lround(std::clamp((rms_db + 60.0) / 60.0, 0.0, 1.0) * 255.0)));
    }
  }

  void send(Bot& b, uint8_t k, const std::vector<uint8_t>& body) {
    b.tx_seq = b.tx_seq + 1 == 0 ? 1 : b.tx_seq + 1;
    const std::vector<uint8_t> d = seal(k, b.session_id, b.tx_seq, body, b.keys.c2s);
    net::IoErr e;
    net::udp_send(b.sock, srv_, std::string(d.begin(), d.end()), &e);
  }

  bool talking_at(const Bot& b, double t_s) const {
    const double start = b.index < int(cfg_.start_s.size()) ? cfg_.start_s[size_t(b.index)] : 0.0;
    if (t_s < start) return false;
    if (cfg_.talk_s <= 0) return true;
    const double period = cfg_.talk_s + std::max(cfg_.pause_s, 0.0);
    const double phase = std::fmod(t_s - start + period * double(b.index) / double(std::max<size_t>(bots_.size(), 1)), period);
    return phase < cfg_.talk_s;
  }

  void voice_loop() {
    char rbuf[2048];
    auto next = std::chrono::steady_clock::now();
    uint64_t next_status_us = t0_us_ + 5'000'000;
    while (!stop_.load()) {
      next += std::chrono::milliseconds(kFrameMs);
      std::this_thread::sleep_until(next);
      const uint64_t now = Engine::now_us();
      const double t_s = double(now - t0_us_) / 1e6;
      for (auto& bp : bots_) {
        Bot& b = *bp;
        ++b.frame_seq;
        if (!b.live.load()) {
          if (b.hellos < 40 && now >= b.next_hello_us) {   // as the engine: again until WELCOME (every 500 ms here)
            Hello h;
            h.room_id = room_id_;
            h.slot = uint8_t(b.slot);
            h.client_time_ms = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::system_clock::now().time_since_epoch()).count());
            send(b, kind::Hello, h.encode());
            ++b.hellos;
            b.next_hello_us = now + 500'000;
          }
          continue;
        }
        const bool talk = talking_at(b, t_s) && !b.opus.empty();
        if (talk) {
          const size_t i = size_t(b.frame_seq) % b.opus.size();
          Frame f;
          f.frame_seq = b.frame_seq;
          f.flags = b.talking ? 0 : frame_flag::Start;
          f.level = b.level[i];
          f.t_send_us = uint32_t(Engine::now_us());
          f.opus = b.opus[i];
          send(b, kind::Frame, f.encode());
          b.sent.fetch_add(1);
          b.talking = true;
        } else if (b.talking) {
          Frame f;
          f.frame_seq = b.frame_seq;
          f.flags = frame_flag::End;
          f.t_send_us = uint32_t(Engine::now_us());
          send(b, kind::Frame, f.encode());
          b.talking = false;
        }
        if (now - b.last_ping_us >= 2'000'000) {
          b.last_ping_us = now;
          send(b, kind::Ping, ping_body(uint32_t(b.frame_seq), b.talking));
        }
      }
      for (auto& bp : bots_) {   // drain: count what the server forwards, decode nothing
        Bot& b = *bp;
        for (int k = 0; k < 256; ++k) {
          net::V4 from;
          net::IoErr e;
          const int n = net::udp_recv(b.sock, rbuf, sizeof rbuf, &from, 0, &e);
          if (n < 0) break;
          uint8_t* d = reinterpret_cast<uint8_t*>(rbuf);
          const auto h = parse_header(d, size_t(n));
          if (!h || h->session_id != b.session_id || !b.rx.check(h->seq) || !open(d, size_t(n), b.keys.s2c)) continue;
          b.rx.commit(h->seq);
          const uint8_t* body = d + kHdrLen;
          const size_t bl = size_t(n) - kHdrLen - kTagLen;
          if (h->kind == kind::Welcome) {
            if (auto w = Welcome::decode(body, bl)) {
              if (!b.live.load() && cfg_.log) {
                std::fprintf(stderr, "[voice-bots] %s live on seat %d (the server lets %u talk at once, room cap %u kbps)\n",
                             b.name.c_str(), b.slot, unsigned(w->max_speakers), unsigned(w->room_kbps));
              }
              b.members.store(w->members);
              b.live.store(true);
            }
          } else if (h->kind == kind::Pong) {
            if (auto p = decode_pong(body, bl)) b.members.store(p->members);
          } else if (h->kind == kind::FrameFwd) {
            if (auto fw = decode_fwd(body, bl)) {
              b.heard.fetch_add(1);
              b.heard_slots.store(uint8_t(b.heard_slots.load() | (1u << (fw->first & 7))));
            }
          } else if (h->kind == kind::Bye || h->kind == kind::Reject) {
            if (b.live.load() && cfg_.log) std::fprintf(stderr, "[voice-bots] %s: the server ended its voice session\n", b.name.c_str());
            b.live.store(false);
            b.hellos = 0;
          }
        }
      }
      if (cfg_.log && now >= next_status_us) {
        next_status_us = now + 5'000'000;
        std::fprintf(stderr, "[voice-bots] %s\n", status_line().c_str());
      }
    }
  }

  // PollRoom every 2 s per seat: a seat that stops polling is dropped by the lobby (the app polls the same way)
  void poll_loop() {
    while (!stop_.load()) {
      for (auto& b : bots_) {
        if (stop_.load()) break;
        app::ClientRequest p;
        p.kind = app::ClientRequest::Kind::PollRoom;
        p.room_id = room_id_;
        p.slot = b->slot;
        p.player_token = b->token;
        auto r = lobby_->request(cfg_.server, 0, p, 0);
        if (r.ok && r.response.kind == app::ServerResponse::Kind::Error && cfg_.log) {
          std::fprintf(stderr, "[voice-bots] %s: the lobby says '%s'\n", b->name.c_str(), r.response.message.c_str());
        }
      }
      for (int i = 0; i < 20 && !stop_.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  BotsConfig cfg_;
  std::unique_ptr<app::LobbyClient> lobby_;
  std::string room_id_;
  std::vector<std::unique_ptr<Bot>> bots_;
  net::V4 srv_;
  uint64_t t0_us_ = 0;
  std::atomic<bool> stop_{false}, stopped_{false};
  std::thread voice_, poll_;
};

inline std::atomic<bool>& cli_stop() {
  static std::atomic<bool> s{false};
  return s;
}
inline void bots_on_signal(int) { cli_stop().store(true); }

inline void bots_usage() {
  std::fprintf(stderr,
               "usage: voice_tests bots [--server HOST:PORT (127.0.0.1:26790)] [--room ID|NAME] [--n 1..7 (7)] [--secs S (0: until "
               "Ctrl-C)]\n"
               "       [--talk S --pause S (spurts; default: talk all the time)] [--loud-db DB (-20)] [--step-db DB (3)]\n"
               "       [--wait S (120)] [--bitrate BPS (24000)] [--complexity 0..10 (5)]\n"
               "  Up to 7 virtual talkers take the free seats of a LAN / test room (lobby JoinRoom) and stream synthetic\n"
               "  speech (Opus 24 kbps) as if push-to-talk were held. A server lets 4 talk at once unless it runs with\n"
               "  --voice-talkers 7 (blt2-server / blt2-lansrv; since ruling 153 the 3.1 desktop LAN room and a 3.1 Switch host do).\n");
}

// `voice_tests bots ...`
inline int run_bots_cli(int argc, char** argv) {
  BotsConfig c;
  double secs = 0;
  for (int i = 2; i < argc; ++i) {
    const std::string a = argv[i];
    auto val = [&]() -> std::string {
      if (i + 1 >= argc) {
        bots_usage();
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--server") c.server = val();
    else if (a == "--room") c.room = val();
    else if (a == "--n") c.n = std::atoi(val().c_str());
    else if (a == "--secs") secs = std::atof(val().c_str());
    else if (a == "--talk") c.talk_s = std::atof(val().c_str());
    else if (a == "--pause") c.pause_s = std::atof(val().c_str());
    else if (a == "--loud-db") c.loud_db = std::atof(val().c_str());
    else if (a == "--step-db") c.step_db = std::atof(val().c_str());
    else if (a == "--wait") c.wait_s = std::atof(val().c_str());
    else if (a == "--bitrate") c.bitrate = std::atoi(val().c_str());
    else if (a == "--complexity") c.complexity = std::atoi(val().c_str());
    else {
      bots_usage();
      return 2;
    }
  }
  if (c.server.find(':') == std::string::npos) c.server += ":26790";
  std::signal(SIGINT, bots_on_signal);
  std::signal(SIGTERM, bots_on_signal);
  Bots bots(c);
  std::string err;
  if (!bots.join(&err) || !bots.start(&err)) {
    std::fprintf(stderr, "[voice-bots] %s\n", err.c_str());
    return 1;
  }
  std::fprintf(stderr, "[voice-bots] %zu bots in room %s; Ctrl-C ends (they leave the room)\n", bots.count(), bots.room_id().c_str());
  const auto t_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(int64_t(secs * 1000));
  while (!cli_stop().load() && (secs <= 0 || std::chrono::steady_clock::now() < t_end)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  bots.stop();
  return 0;
}

}  // namespace blt2::voice::bots
