// app20/session/session_stub.cpp -- a fake EngineSession for tests and the cloud (owner: track A).
//
// Selected with the CMake option BLT2_SESSION_STUB=ON (default ON in the cloud, OFF on the owner's Mac once the
// real session lands). It implements session/session_api.h without an emulator and without any game data:
//
//  * frame():      two animated, procedurally generated 256x192 test patterns (gradient bands, a frame counter, the
//                  12 DS key bits as lamps, a touch cross). Never a game frame. Pixels are 0xAARRGGBB, the layout of
//                  SDL_PIXELFORMAT_ARGB8888 that wp2 uploads.
//  * audio:        silence, queued on an SDL audio device when one opens (not headless, not muted).
//  * main_ram():   a 4 MiB fake ARM9 main RAM that holds the structures of docs/U3_RAM.md 5a (bomber table, objects,
//                  player count, alive array, WLWork own slot) for 8 moving bombers; ram_view::read below is the 5a read
//                  with the verifier's corrections, so the host exercises the real call path.
//  * events:       Booting -> InGame after ~2 s (BLT2_STUB_BOOT_MS); Rejected / GameQuit / Ended / Crashed on request.
//  * room sessions (RoomHost / RoomClient with a ticket): a real wmnet client (wp2/net_src, referenced in place,
//                  unchanged) connects to the relay with the lobby's ticket, exactly as the real session's layer A would.
//                  The relay therefore sees the station: per-member RTT and "connected" reach the lobby, a station that
//                  vanishes (kill, or the `drop` request) turns "gone" (K1 "koptu" in the other apps), REJECT 4 comes
//                  from the relay for another build (BLT2_STUB_BUILD), and the room is free again when every station
//                  left. No WM traffic is generated (no beacon, no association): the stub never "plays".
//  * stats():      present fps measured from after_present(); emu ms SYNTHETIC (~3.2 ms, plausible for a JIT room);
//                  L = 3 in rooms once the link is up (synthetic); own RTT = the wmnet client's smoothed RTT.
//
// Stub-only control (not part of the seam): blt2::session::stub::command(session, verb, arg) -> JSON, used by the
// host's debug port (`stub <verb>`) and by the input-routing tests:
//   keys      the key mask the "game" sees + counters (Tab/F11 events that reached the session must stay 0)
//   drop      K1: stop the relay link WITHOUT a BYE (the relay times the station out -> "gone" for the others)
//   reject N  a SessionEvent::Rejected with reason N (without a relay)
//   quit | end | crash   GameQuit | PhaseChanged(Ended) | PhaseChanged(Crashed)
//   ram on|off           force the fake RAM snapshot invalid (Results/menus)
//   ok on | ok press <slot> | ok off   task E (V21-OK): the round-end waiting screen for read_ok_wait: `on` marks every
//                        human seat Waiting (COMs None) and starts its clock, `press` marks one seat Pressed, `off` ends it
//   ok countdown <s> [hold] | ok countdown off   [v3 T1] F1 (ruling 69): UiOkWait::countdown_s while the screen is on;
//                        <s> seconds, counting down in wall time to 0 and staying there ("hold": frozen, as in a stall);
//                        only while `ok on` holds (`ok on` starts without one); `off`, `ok on` and `ok off` set it back
//                        to -1 (no countdown, as the real session outside an armed F1 deadline)
//   decide on | decide off   [SONAN2] the round-decided word (0x02139DD0: 959 from the decision, 0 before) of the fake RAM;
//                        ram_view::read turns it into UiRamSnapshot::decided (the Son An survivors' clips end there)
//   guard on [host] | guard off   [v22-s1] V22-BGUARD: the screen where B leaves the room (client Join / host Recruiting).
//                        On it the local B (key or pad) is held back and read_leave_guard asks; answer_leave_guard(true)
//                        "passes" it (counted, the screen then ends as the game's would), false drops it
//   teams <t0,..,t7> | teams off   [v22-s1] V22-TEAMS: the team bytes of the fake RAM (0..3 = Takım 1..4, 4 = none) for
//                        the seats < the player count; ram_view::read decodes them with session/v22_ram.cpp
//   karne on [key] | karne off   [v3.1 KARNE] the Maç Karnesi for read_karne: `on` raises the card with fixed demo numbers
//                        for the seats < the player count (`key` adds the key-mode rows), `off` ends it
//   localkeys on | localkeys off   [v3.1 BAHIS2] read_local_keys: `on` reports one local player (n = 1) whose keys are the
//                        held keyboard / pad mask (idle while blocked), `off` (the default) n = 0 as every non-room session
// set_volume(0..100) is recorded and reported as "volume" by `keys` (the stub plays silence, there is nothing to scale).
#include <SDL.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "session/audio_gain.h"   // [3.5 VIDEO-SES] volume_to_q15 for the stub's two tone buses
#include "session/session_api.h"
#include "session/v22_ram.h"   // [v22-s1] read_teams for ram_view::read below

#if BLT2_STUB_WMNET
#include "wm_net.h"
#endif

namespace blt2::session {

namespace {

using clk = std::chrono::steady_clock;

constexpr int kW = 256, kH = 192;
constexpr double kDsHz = 59.8261;               // DS frame rate (33513982 / 560190)
constexpr uint32_t kRamSize = 4u << 20;          // ARM9 main RAM, mask 0x3FFFFF
constexpr uint32_t kTable = 0x02137584;          // bomber object table (U3_RAM 5a)
constexpr uint32_t kCount = 0x021375F4;          // player count
constexpr uint32_t kAlive = 0x021375FA;          // alive array (NOT used for death, verifier)
constexpr uint32_t kRoundEndTimer = 0x02139DD0;   // [SONAN2] u16, 959 from the round's decision (as ram_view.cpp)
constexpr uint32_t kWlWorkPtr = 0x0210DCFC;      // WLWork pointer; +0x12E = own aid
constexpr uint32_t kObjBase = 0x0227D900;        // where the stub puts its objects (never cached by ram_view)
constexpr uint32_t kWlWork = 0x02300000;

double env_num(const char* k, double def) {
  const char* v = std::getenv(k);
  return (v != nullptr && *v != '\0') ? std::atof(v) : def;
}

void set_env(const char* k, const std::string& v) {
#if defined(_WIN32)
  _putenv_s(k, v.c_str());
#else
  setenv(k, v.c_str(), 1);
#endif
}

// The DS key bits of wp2/src/sdl_io.cpp sdl_key_bit / sdl_controller_bit.
enum : uint16_t {
  kA = 1u << 0, kB = 1u << 1, kSelect = 1u << 2, kStart = 1u << 3, kRight = 1u << 4, kLeft = 1u << 5,
  kUp = 1u << 6, kDown = 1u << 7, kR = 1u << 8, kL = 1u << 9, kX = 1u << 10, kY = 1u << 11,
};

struct KeyEntry {
  const char* action;
  SDL_Scancode sc;
  uint16_t bit;
};

// sdl_key_bit's table and its NDS_KEYMAP override ("A=Z,B=X,..."), parsed per session (cfg.keymap).
std::vector<KeyEntry> keymap_from(const std::string& keymap) {
  std::vector<KeyEntry> m = {
      {"A", SDL_SCANCODE_Z, kA},          {"B", SDL_SCANCODE_X, kB},     {"SELECT", SDL_SCANCODE_BACKSPACE, kSelect},
      {"START", SDL_SCANCODE_RETURN, kStart}, {"RIGHT", SDL_SCANCODE_RIGHT, kRight}, {"LEFT", SDL_SCANCODE_LEFT, kLeft},
      {"UP", SDL_SCANCODE_UP, kUp},       {"DOWN", SDL_SCANCODE_DOWN, kDown}, {"R", SDL_SCANCODE_W, kR},
      {"L", SDL_SCANCODE_Q, kL},          {"X", SDL_SCANCODE_S, kX},     {"Y", SDL_SCANCODE_A, kY},
  };
  size_t pos = 0;
  while (pos < keymap.size()) {
    size_t comma = keymap.find(',', pos);
    if (comma == std::string::npos) comma = keymap.size();
    const std::string pair = keymap.substr(pos, comma - pos);
    const size_t eq = pair.find('=');
    if (eq != std::string::npos) {
      const SDL_Scancode sc = SDL_GetScancodeFromName(pair.substr(eq + 1).c_str());
      for (auto& e : m) {
        if (sc != SDL_SCANCODE_UNKNOWN && pair.compare(0, eq, e.action) == 0 && std::strlen(e.action) == eq) e.sc = sc;
      }
    }
    pos = comma + 1;
  }
  return m;
}

uint16_t controller_bit(uint8_t button) {
  switch (button) {
    case SDL_CONTROLLER_BUTTON_A: return kA;
    case SDL_CONTROLLER_BUTTON_B: return kB;
    case SDL_CONTROLLER_BUTTON_BACK: return kSelect;
    case SDL_CONTROLLER_BUTTON_START: return kStart;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return kRight;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return kLeft;
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return kUp;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return kDown;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return kR;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return kL;
    case SDL_CONTROLLER_BUTTON_X: return kX;
    case SDL_CONTROLLER_BUTTON_Y: return kY;
    default: return 0;
  }
}

// 3x5 digits for the frame counter (bit 14 = top-left)
constexpr uint16_t kDigits[10] = {0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF};

const char* kind_name(SessionKind k) {
  switch (k) {
    case SessionKind::Single: return "single";
    case SessionKind::Party: return "party";
    case SessionKind::RoomHost: return "room_host";
    case SessionKind::RoomClient: return "room_client";
    case SessionKind::Replay: return "replay";
  }
  return "?";
}

class StubSession final : public EngineSession {
 public:
  explicit StubSession(const SessionConfig& cfg) : cfg_(cfg), keymap_(keymap_from(cfg.keymap)) {
    top_.assign(size_t(kW) * kH, 0xFF000000u);
    bottom_.assign(size_t(kW) * kH, 0xFF000000u);
    ram_.assign(kRamSize, 0);
    created_ = clk::now();
    next_frame_ = created_;
    boot_s_ = env_num("BLT2_STUB_BOOT_MS", 2000) / 1000.0;
    paced_ = std::getenv("BLT2_STUB_UNPACED") == nullptr;
    const bool room = cfg.kind == SessionKind::RoomHost || cfg.kind == SessionKind::RoomClient;
    own_slot_ = room ? std::clamp(cfg.slot, 0, 7) : 0;
    n_players_ = cfg.kind == SessionKind::Party ? std::clamp(cfg.party_players, 2, 8) : (cfg.kind == SessionKind::Single ? 4 : 8);
    for (int s = 0; s < 8; ++s) {
      // rooms: the stations up to the own slot (at least 2) are humans, the rest COMs (as run B: 4 humans + 4 COMs)
      human_[size_t(s)] = cfg.kind == SessionKind::Party || s == own_slot_ || (room && s <= std::max(own_slot_, 1));
    }
    std::fprintf(stderr, "[stub] session created: kind=%s slot=%d players=%d name=%s walk=%d\n", kind_name(cfg.kind), own_slot_,
                 n_players_, cfg.player_name.c_str(), int(cfg.auto_battle_walk));
    if (cfg.kind == SessionKind::Replay && cfg.replay_source) {   // [v22-replay] the synthetic picture plays the recorded sets
      replay_ = cfg.replay_source;
      boot_s_ = 0;
      std::vector<ReplayBlob> blobs;
      replay_->load_seed(0, &blobs);
      if (!replay_->seeds().empty()) {
        rp_last_ = {replay_->seeds()[0].ds_epoch, replay_->seeds()[0].next_n - 1u};
        rp_f0_ = replay_->seeds()[0].frame;
      }
      const ReplayControls c0 = replay_->controls();
      rp_next_seen_ = c0.next_round;
      rp_jump_seen_ = c0.jump;   // [3.7 P-KLIP] the start value (as replay.cpp play_plan: a jump is a change of the counter)
    }
    av_ = cfg.kind == SessionKind::Replay ? cfg.av_sink : nullptr;   // [h265]
    if (!av_) open_audio();   // [h265] the export has no sound device
  }

  // [v22-replay] the stub's playback: `speed` recorded sets per step, "Sonraki tur" = the next seed, the end when none is left
  void replay_step() {
    const ReplayControls ctl = replay_->controls();
    auto later = [&](uint32_t e, uint32_t n) { return e != rp_last_.first ? e > rp_last_.first : n > rp_last_.second; };
    if (ctl.next_round != rp_next_seen_) {
      rp_next_seen_ = ctl.next_round;
      const auto& seeds = replay_->seeds();
      for (size_t k = 0; k < seeds.size() && !rp_.ended; ++k) {
        if (!later(seeds[k].ds_epoch, seeds[k].next_n - 1u)) continue;
        std::vector<ReplayBlob> blobs;
        replay_->load_seed(k, &blobs);
        rp_last_ = {seeds[k].ds_epoch, seeds[k].next_n - 1u};
        break;
      }
    }
    if (ctl.jump != rp_jump_seen_) {   // [3.7 P-KLIP] the «Öne çıkan anlar» jump: seed 0 again, the sets before the target skipped
      rp_jump_seen_ = ctl.jump;
      const auto& seeds = replay_->seeds();
      if (!seeds.empty()) {
        std::vector<ReplayBlob> blobs;
        replay_->load_seed(0, &blobs);
        rp_last_ = {seeds[0].ds_epoch, seeds[0].next_n - 1u};
        rp_frame_ = seeds[0].frame;
        rp_.ended = false;
        const std::pair<uint32_t, uint32_t> t{ctl.jump_e, ctl.jump_n};
        while (rp_last_ < t) {   // (epoch, n) order; lands on the target (or the file's end)
          ReplaySet st;
          if (!replay_->next(&st)) {
            rp_.ended = true;
            break;
          }
          rp_last_ = {st.ds_epoch, st.n};
          rp_frame_ = st.frame;
        }
        ++rp_.loads;
      }
    }
    if (!ctl.paused && !rp_.ended) {
      const int n = ctl.speed >= 4 ? 4 : (ctl.speed >= 2 ? 2 : 1);
      for (int i = 0; i < n; ++i) {
        ReplaySet st;
        if (!replay_->next(&st)) {
          rp_.ended = true;
          break;
        }
        rp_last_ = {st.ds_epoch, st.n};
        rp_frame_ = st.frame;
        ++rp_.sets;
      }
    }
    rp_.started = true;
    rp_.round = 0;
    for (const ReplayMark& m : replay_->marks())
      if (m.kind == ReplayMarkKind::RoundStart && !later(m.ds_epoch, m.n)) ++rp_.round;
    rp_.t_ms = rp_frame_ > rp_f0_ ? uint32_t(double(rp_frame_ - rp_f0_) * 1000.0 / 59.8261) : 0;
    rp_.can_next_round = false;
    for (const ReplaySeedPoint& sp : replay_->seeds()) rp_.can_next_round = rp_.can_next_round || later(sp.ds_epoch, sp.next_n - 1u);
    rp_.can_next_round = rp_.can_next_round && !rp_.ended;
    rp_.key_valid = true;   // [3.7 P-KLIP] the last set played (the clip window's moment, the clip job's gate)
    rp_.key_e = rp_last_.first;
    rp_.key_n = rp_last_.second;
    replay_->report(rp_);
  }

  ~StubSession() override {
#if BLT2_STUB_WMNET
    if (net_) net_->stop(true);   // BYE: the relay frees the seat at once (the real session leaves the same way)
#endif
    if (audio_ != 0) SDL_CloseAudioDevice(audio_);
    if (audio_init_) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    std::fprintf(stderr, "[stub] session destroyed after %llu frames\n", (unsigned long long)stats_.frames);
  }

  bool start_net(std::string* error) {
    if (cfg_.kind != SessionKind::RoomHost && cfg_.kind != SessionKind::RoomClient) return true;
    if (cfg_.relay_addr.empty() || cfg_.ticket.empty()) {
      *error = "room session without relay address or ticket";
      return false;
    }
#if BLT2_STUB_WMNET
    // the real session's path: SessionConfig -> NDS_WMNET_* -> wmnet::Config::from_env (session_api.h)
    set_env("NDS_WMNET_SERVER", cfg_.relay_addr);
    set_env("NDS_WMNET_TICKET", cfg_.ticket);
    set_env("NDS_WMNET_SLOT", std::to_string(own_slot_));
    set_env("NDS_WMNET_NAME", cfg_.player_name.empty() ? "stub" : cfg_.player_name);
    if (std::getenv("NDS_WMNET_LOG") == nullptr) set_env("NDS_WMNET_LOG", "0");
    wmnet::Config c;
    bool configured = false;
    std::string err;
    if (!wmnet::Config::from_env(&c, &configured, &err) || !configured) {
      *error = "wmnet config: " + (err.empty() ? std::string("not configured") : err);
      return false;
    }
    unsigned m[6] = {0, 9, 0xBF, 0, 0, 1};
    if (std::sscanf(cfg_.identity_mac.c_str(), "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) {
      m[5] = unsigned(own_slot_ + 1);
    }
    for (int i = 0; i < 6; ++i) c.mac[size_t(i)] = uint8_t(m[i]);
    // a stub build hash: every stub station matches every other; BLT2_STUB_BUILD=x makes this one a "different build"
    const char* b = std::getenv("BLT2_STUB_BUILD");
    uint64_t h = 1469598103934665603ull;
    for (const char* p = (b != nullptr && *b) ? b : "u3-stub-2.0"; *p; ++p) h = (h ^ uint8_t(*p)) * 1099511628211ull;
    for (int i = 0; i < 8; ++i) c.build_hash[size_t(i)] = uint8_t(h >> (8 * i));
    net_ = std::make_unique<wmnet::Client>();
    if (!net_->start(c, &err)) {
      *error = "wmnet start: " + err;
      net_.reset();
      return false;
    }
    stats_.relay_state = "connecting";
    return true;
#else
    stats_.relay_state = "connected";   // no wmnet in this build: the room is pretended
    return true;
#endif
  }

  // ------------------------------------------------------------------------------------------------ EngineSession
  void step() override {
    const auto t0 = clk::now();
    poll_net();
    const double age = std::chrono::duration<double>(t0 - created_).count();
    if (phase_ == SessionPhase::Booting && age >= boot_s_ && (stats_.frames >= 30 || replay_)) set_phase(SessionPhase::InGame);
    const uint64_t sets_before = rp_.sets;   // [h265]
    if (replay_) replay_step();   // [v22-replay]
    if (!paused_) {
      ++stats_.frames;
      move_bombers();
    }
    draw_top();
    draw_bottom();
    write_ram();
    const double ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
    (void)ms;   // real cost is ~0.1 ms; the reported figure is synthetic (see the file header)
    const double f = double(stats_.frames);
    stats_.emu_ms_avg = float(3.2 + 0.25 * std::sin(f * 0.013));
    stats_.emu_ms_p99 = float(4.1 + 0.2 * std::sin(f * 0.007));
    stats_.match_timer_ratio = 1.0;
    if (av_ && replay_ && rp_.sets > sets_before) {   // [h265] one synthetic frame + a tone per consumed set
      std::array<int16_t, 2048> tone{};   // 1024 pairs: a frame is 547
      av_audio_acc_ += double(kExportAudioHz) / kDsFrameHz;
      const uint32_t n = uint32_t(av_audio_acc_);
      av_audio_acc_ -= double(n);
      // [3.5 VIDEO-SES] two buses like the real SPU split: the 440 Hz "music" tone and a 1000 Hz "effects" tone, each scaled by its
      // slider (set_mix_volumes, the game volume's curve); 100 / 100 = both at full level
      const double gm = double(blt2::session::volume_to_q15(music_)) / double(blt2::session::kGainUnity), ge = double(blt2::session::volume_to_q15(effects_)) / double(blt2::session::kGainUnity);
      for (uint32_t i = 0; i < n && i < tone.size() / 2; ++i) {
        const int16_t v = int16_t(8000.0 * gm * std::sin(av_phase_) + 3000.0 * ge * std::sin(av_phase2_));
        av_phase_ += 2.0 * 3.14159265358979 * 440.0 / double(kExportAudioHz);
        av_phase2_ += 2.0 * 3.14159265358979 * 1000.0 / double(kExportAudioHz);
        tone[2 * i] = v;
        tone[2 * i + 1] = v;
      }
      av_->audio(tone.data(), std::min<uint32_t>(n, uint32_t(tone.size() / 2)));
      av_->video(top_.data(), bottom_.data());   // audio first, as the real session does (the writer's interleave needs it)
    }
  }

  void after_present() override {
    if (av_) return;   // [h265] the export is unpaced and has no device
    const auto now = clk::now();
    present_times_.push_back(now);
    while (!present_times_.empty() && now - present_times_.front() > std::chrono::seconds(1)) present_times_.pop_front();
    const double span = present_times_.size() > 1 ? std::chrono::duration<double>(present_times_.back() - present_times_.front()).count() : 0;
    stats_.present_fps = span > 0 ? float(double(present_times_.size() - 1) / span) : 0.0f;
    feed_audio();
    if (!paced_) return;
    // the session paces itself (vsync is off in a session): one DS frame per 1/59.83 s
    next_frame_ += std::chrono::duration_cast<clk::duration>(std::chrono::duration<double>(1.0 / kDsHz));
    if (next_frame_ < now - std::chrono::milliseconds(50)) next_frame_ = now;   // fell behind (window drag): no catch-up burst
    std::this_thread::sleep_until(next_frame_);
  }

  FrameView frame() const override {
    FrameView v;
    v.top = top_.data();
    v.bottom = bottom_.data();
    return v;
  }
  const SessionStats& stats() const override { return stats_; }
  SessionPhase phase() const override { return phase_; }
  std::vector<SessionEvent> take_events() override {
    std::vector<SessionEvent> out;
    out.swap(events_);
    return out;
  }

  bool handle_sdl_event(const SDL_Event& e) override {
    ++events_seen_;
    switch (e.type) {
      case SDL_KEYDOWN:
      case SDL_KEYUP: {
        if (e.key.keysym.scancode == SDL_SCANCODE_TAB) ++tab_seen_;
        if (e.key.keysym.scancode == SDL_SCANCODE_F11) ++f11_seen_;
        if (blocked_) return true;
        if (e.type == SDL_KEYDOWN && e.key.repeat) return true;
        uint16_t bit = 0;
        for (const auto& k : keymap_) {
          if (k.sc == e.key.keysym.scancode) bit |= k.bit;
        }
        if (bit == 0) return false;
        if (e.type == SDL_KEYDOWN && guard_takes(bit)) return true;   // [v22-s1] V22-BGUARD
        if (e.type == SDL_KEYDOWN) {
          kb_ |= bit;
          ++presses_;
        } else {
          kb_ &= uint16_t(~bit);
        }
        return true;
      }
      case SDL_CONTROLLERBUTTONDOWN:
      case SDL_CONTROLLERBUTTONUP: {
        if (blocked_) return true;
        const uint16_t bit = controller_bit(e.cbutton.button);
        if (bit == 0) return false;
        if (e.type == SDL_CONTROLLERBUTTONDOWN && guard_takes(bit)) return true;   // [v22-s1] V22-BGUARD
        if (e.type == SDL_CONTROLLERBUTTONDOWN) {
          pad_ |= bit;
          ++presses_;
        } else {
          pad_ &= uint16_t(~bit);
        }
        return true;
      }
      // mouse coordinates arrive in the stacked 256x384 canvas (host contract): the lower screen is y 192..383
      case SDL_MOUSEBUTTONDOWN:
        if (blocked_ || e.button.button != SDL_BUTTON_LEFT) return true;
        if (e.button.y >= kH && e.button.y < 2 * kH && e.button.x >= 0 && e.button.x < kW) {
          touch_ = true;
          tx_ = e.button.x;
          ty_ = e.button.y - kH;
          ++touches_;
        }
        return true;
      case SDL_MOUSEMOTION:
        if (touch_ && !blocked_) {
          tx_ = std::clamp(e.motion.x, 0, kW - 1);
          ty_ = std::clamp(e.motion.y - kH, 0, kH - 1);
        }
        return touch_;
      case SDL_MOUSEBUTTONUP:
        if (e.button.button == SDL_BUTTON_LEFT) touch_ = false;
        return true;
      default:
        return false;
    }
  }

  void set_input_blocked(bool blocked) override {
    if (replay_) blocked = true;   // [v22-replay] a replay takes no game input
    blocked_ = blocked;
    if (blocked) kb_ = pad_ = 0, touch_ = false;   // the game receives all-released keys
  }
  void set_paused(bool paused) override { paused_ = paused; }
  void set_sound_on(bool on) override { sound_on_ = on; }
  void set_volume(int percent) override { volume_ = std::clamp(percent, 0, 100); }   // task E
  void set_mix_volumes(int m, int e) override { music_ = std::clamp(m, 0, 100); effects_ = std::clamp(e, 0, 100); }   // [SES-AYRI-1]
  // [v22-s1] V22-BGUARD, driven by the `guard` verb (the real session reads the screen from RAM)
  bool read_leave_guard(UiLeaveGuard& out) const override {
    out = UiLeaveGuard{};
    out.screen = guard_screen_;
    out.host = guard_host_;
    out.asking = guard_asking_;
    return out.asking;
  }
  void answer_leave_guard(bool leave) override {
    if (!guard_asking_) return;
    guard_asking_ = false;
    if (leave && guard_screen_) {
      ++guard_passes_;
      guard_screen_ = false;   // the game would leave the room (client) or close it (host) on that B
    } else {
      ++guard_drops_;
    }
  }
  bool read_ok_wait(UiOkWait& out) const override {   // task E: driven by the `ok` verbs
    out = UiOkWait{};
    if (!ok_active_) return false;
    out.active = true;
    out.seconds = float(std::chrono::duration<double>(clk::now() - ok_since_).count());
    out.mark = ok_mark_;
    if (ok_cd_from_ >= 0) {   // [v3 T1] F1: only after `ok countdown <s>`; -1 otherwise
      const double run = ok_cd_hold_ ? 0.0 : std::chrono::duration<double>(clk::now() - ok_cd_since_).count();
      out.countdown_s = float(std::max(0.0, ok_cd_from_ - run));
    }
    return true;
  }

  bool read_karne(UiKarne& out) const override {   // [v3.1 KARNE] driven by the `karne` verb: fixed demo numbers
    out = UiKarne{};
    if (!karne_on_) return false;
    out.show = true;
    out.live = true;
    out.game = 1;
    out.rounds = 5;
    out.n_players = n_players_;
    out.key_mode = karne_key_;
    for (int s = 0; s < n_players_ && s < kMaxPlayers; ++s) {
      UiKarneSeat& q = out.seat[size_t(s)];
      q.present = true;
      q.items = uint16_t(12 + 7 * ((s * 5) % 4));
      q.kills = uint16_t((s * 3) % 5);
      q.streak = uint16_t(1 + (s * 2) % 3);
      q.kick_kills = uint16_t(s == 1 ? 3 : (s == 4 ? 1 : 0));
      q.throw_kills = uint16_t(s == 2 ? 2 : 0);
      q.combo_kills = uint16_t(q.kick_kills + q.throw_kills);
      q.steps = uint32_t(400 + 90 * ((s * 7) % 5));
      if (karne_key_) {
        q.key_frames = uint32_t(300 + 1700 * ((s * 3) % 4));
        q.goals = uint16_t(s == 3 ? 2 : (s == 0 ? 1 : 0));
        q.key_steals = uint16_t(s == 2 ? 3 : (s == 5 ? 1 : 0));
        q.key_expert = uint16_t(s == 2 ? 2 : (s == 5 ? 1 : 0));   // [ANAHTAR-KARNE]
      }
    }
    return true;
  }

  bool read_local_keys(UiLocalKeys& out) const override {   // [v3.1 BAHIS2] driven by the `localkeys` verb (default: n = 0)
    out = UiLocalKeys{};
    if (!local_keys_on_) return false;
    out.n = 1;
    if (!blocked_) out.keys[0] = uint16_t((kb_ | pad_) & 0x0FFF);
    return true;
  }

  const uint8_t* main_ram() const override { return ram_.data(); }
  uint32_t main_ram_size() const override { return kRamSize; }

  // ------------------------------------------------------------------------------------------------ stub control
  std::string command(const std::string& verb, const std::string& arg) {
    char buf[640];   // [SES-AYRI-1] + music / effects
    if (verb == "keys") {
      std::snprintf(buf, sizeof buf,
                    "{\"ok\":true,\"mask\":%u,\"kb\":%u,\"pad\":%u,\"touch\":%s,\"tx\":%d,\"ty\":%d,\"blocked\":%s,\"paused\":%s,"
                    "\"sound\":%s,\"presses\":%llu,\"touches\":%llu,\"events_seen\":%llu,\"tab_seen\":%llu,\"f11_seen\":%llu,"
                    "\"frames\":%llu,\"phase\":%d,\"relay\":\"%s\",\"rtt_ms\":%d,\"volume\":%d,\"guard_asks\":%llu,"
                    "\"guard_passes\":%llu,\"guard_drops\":%llu,\"music\":%d,\"effects\":%d}",
                    unsigned(kb_ | pad_), unsigned(kb_), unsigned(pad_), touch_ ? "true" : "false", tx_, ty_, blocked_ ? "true" : "false",
                    paused_ ? "true" : "false", sound_on_ ? "true" : "false", (unsigned long long)presses_, (unsigned long long)touches_,
                    (unsigned long long)events_seen_, (unsigned long long)tab_seen_, (unsigned long long)f11_seen_,
                    (unsigned long long)stats_.frames, int(phase_), stats_.relay_state.c_str(), stats_.own_rtt_ms, volume_,
                    (unsigned long long)guard_asks_, (unsigned long long)guard_passes_, (unsigned long long)guard_drops_, music_, effects_);
      return buf;
    }
    if (verb == "drop") {
#if BLT2_STUB_WMNET
      if (net_) net_->stop(false);   // no BYE: the relay sees silence and reports the station gone after T_drop
      net_.reset();
#endif
      dropped_ = true;
      stats_.relay_state = "gone";
      stats_.own_rtt_ms = -1;
      return "{\"ok\":true,\"dropped\":true}";
    }
    if (verb == "reject") {
      const int reason = arg.empty() ? 4 : std::atoi(arg.c_str());
      stats_.relay_reject_reason = reason;
      SessionEvent e;
      e.kind = SessionEventKind::Rejected;
      e.reason = reason;
      events_.push_back(e);
      return "{\"ok\":true}";
    }
    if (verb == "quit") {
      SessionEvent e;
      e.kind = SessionEventKind::GameQuit;
      events_.push_back(e);
      return "{\"ok\":true}";
    }
    if (verb == "end" || verb == "crash") {
      set_phase(verb == "end" ? SessionPhase::Ended : SessionPhase::Crashed, verb == "crash" ? "stub: crash on request" : "");
      return "{\"ok\":true}";
    }
    if (verb == "ram") {
      ram_forced_off_ = arg == "off";
      return "{\"ok\":true}";
    }
    if (verb == "localkeys") {   // [v3.1 BAHIS2] `localkeys on` | `localkeys off`
      local_keys_on_ = arg.compare(0, 2, "on") == 0;
      return "{\"ok\":true}";
    }
    if (verb == "karne") {   // [v3.1 KARNE] `karne on [key]` | `karne off`
      karne_on_ = arg.compare(0, 2, "on") == 0;
      karne_key_ = karne_on_ && arg.find("key") != std::string::npos;
      return "{\"ok\":true}";
    }
    if (verb == "ok") {   // task E: `ok on` | `ok press <slot>` | `ok off` (the arg is "on", "off" or "press <slot>")
      if (arg == "on") {
        ok_active_ = true;
        ok_since_ = clk::now();
        for (int s = 0; s < kMaxPlayers; ++s) ok_mark_[size_t(s)] = (s < n_players_ && human_[size_t(s)]) ? OkMark::Waiting : OkMark::None;
        ok_cd_from_ = -1;   // [v3 T1] F1: a new waiting screen starts without a countdown
        return "{\"ok\":true}";
      }
      if (arg == "off") {
        ok_active_ = false;
        ok_mark_ = {};
        ok_cd_from_ = -1;
        return "{\"ok\":true}";
      }
      if (arg.compare(0, 9, "countdown") == 0) {   // [v3 T1] F1: `ok countdown <s> [hold]` | `ok countdown off`
        const std::string a = arg.substr(9);
        if (a.find("off") != std::string::npos) {
          ok_cd_from_ = -1;
          return "{\"ok\":true}";
        }
        if (!ok_active_) return "{\"ok\":false,\"error\":\"no waiting screen (ok on first)\"}";   // `ok on` would clear it
        char* end = nullptr;
        const double from = std::strtod(a.c_str(), &end);
        if (end == a.c_str() || !(from >= 0.0) || from > 999.0) return "{\"ok\":false,\"error\":\"ok countdown <0..999> [hold] | ok countdown off\"}";
        ok_cd_from_ = from;
        ok_cd_since_ = clk::now();
        ok_cd_hold_ = a.find("hold") != std::string::npos;
        return "{\"ok\":true}";
      }
      if (arg.compare(0, 5, "press") == 0) {
        const int s = std::atoi(arg.c_str() + 5);
        if (!ok_active_ || s < 0 || s >= kMaxPlayers || ok_mark_[size_t(s)] == OkMark::None) return "{\"ok\":false,\"error\":\"no waiting seat\"}";
        ok_mark_[size_t(s)] = OkMark::Pressed;
        return "{\"ok\":true}";
      }
      return "{\"ok\":false,\"error\":\"ok on | ok press <slot> | ok off | ok countdown <s> [hold] | ok countdown off\"}";
    }
    if (verb == "guard") {   // [v22-s1] `guard on [host]` | `guard off`
      if (arg.compare(0, 2, "on") == 0) {
        guard_screen_ = true;
        guard_host_ = arg.find("host") != std::string::npos;
        return "{\"ok\":true}";
      }
      if (arg == "off") {
        guard_screen_ = false;
        guard_asking_ = false;   // the screen went by itself: the held B is dropped
        return "{\"ok\":true}";
      }
      return "{\"ok\":false,\"error\":\"guard on [host] | guard off\"}";
    }
    if (verb == "decide") {   // [SONAN2] `decide on` | `decide off`
      decided_ = arg == "on";
      return "{\"ok\":true}";
    }
    if (verb == "teams") {   // [v22-s1] `teams 2,0,3,1,2,0,3,1` | `teams off`
      teams_.fill(4);
      teams_set_ = arg != "off";
      if (teams_set_) {
        size_t pos = 0;
        for (int s = 0; s < kMaxPlayers && pos <= arg.size(); ++s) {
          const size_t comma = std::min(arg.find(',', pos), arg.size());
          const std::string tok = arg.substr(pos, comma - pos);
          if (!tok.empty()) teams_[size_t(s)] = uint8_t(std::clamp(std::atoi(tok.c_str()), 0, 4));
          pos = comma + 1;
        }
      }
      return "{\"ok\":true}";
    }
    return "{\"ok\":false,\"error\":\"unknown stub verb\"}";
  }

 private:
  // [v22-s1] a B press on the guarded screen: held back, the card asks (the real session does this in publish_input)
  bool guard_takes(uint16_t bit) {
    if (!(bit & kB) || !guard_screen_ || blocked_) return false;
    if (!guard_asking_) ++guard_asks_;
    guard_asking_ = true;
    return true;
  }

  void set_phase(SessionPhase p, const std::string& text = {}) {
    if (p == phase_) return;
    phase_ = p;
    SessionEvent e;
    e.kind = SessionEventKind::PhaseChanged;
    e.phase = p;
    e.text = text;
    events_.push_back(e);
    std::fprintf(stderr, "[stub] phase %d\n", int(p));
  }

  void poll_net() {
#if BLT2_STUB_WMNET
    if (!net_) return;
    net_->frame();
    wmnet::Event ev;
    while (net_->poll_event(&ev)) {
      switch (ev.kind) {
        case wmnet::EventKind::Welcome: stats_.relay_state = "connected"; break;
        case wmnet::EventKind::Stalled: stats_.relay_state = "stalled"; break;
        case wmnet::EventKind::Resumed: stats_.relay_state = "connected"; break;
        case wmnet::EventKind::Disconnected:
        case wmnet::EventKind::Bye: stats_.relay_state = "gone"; break;
        case wmnet::EventKind::Rejected: {
          stats_.relay_state = "rejected";
          stats_.relay_reject_reason = int(ev.value);
          SessionEvent e;
          e.kind = SessionEventKind::Rejected;
          e.reason = int(ev.value);
          events_.push_back(e);
          std::fprintf(stderr, "[stub] relay REJECTED this runner (reason %u)\n", ev.value);
          break;
        }
        default: break;
      }
    }
    const uint64_t srtt = net_->srtt_us();
    stats_.own_rtt_ms = srtt > 0 ? std::max(1, int((srtt + 500) / 1000)) : -1;
    if (stats_.relay_state == "connected" && phase_ == SessionPhase::InGame) stats_.input_delay_L = 3;
#endif
  }

  // ---- the eight bombers: own slot by the keys, the others on Lissajous paths; one COM dies and respawns per 10 s
  void move_bombers() {
    const double t = double(stats_.frames) / kDsHz;
    const uint16_t mask = kb_ | pad_;
    for (int s = 0; s < 8; ++s) {
      Bomber& b = bomber_[size_t(s)];
      if (!b.placed) {
        b.x = 40.0 + 58.0 * (s % 4);
        b.y = 70.0 + 150.0 * (s / 4) + 40.0;
        b.placed = true;
      }
      if (s == own_slot_) {
        b.x += ((mask & kRight) ? 1.5 : 0) - ((mask & kLeft) ? 1.5 : 0);
        b.y += ((mask & kDown) ? 1.5 : 0) - ((mask & kUp) ? 1.5 : 0);
      } else {
        b.x = 128.0 + 92.0 * std::sin(t * (0.31 + 0.07 * s) + s);
        b.y = 200.0 + 140.0 * std::sin(t * (0.23 + 0.05 * s) + 2.0 * s);
      }
      b.x = std::clamp(b.x, 16.0, 240.0);
      b.y = std::clamp(b.y, 40.0, 370.0);
    }
    const uint64_t cycle = stats_.frames % 600;   // 10 s
    victim_ = int((stats_.frames / 600) % 8);
    if (victim_ == own_slot_ || victim_ >= n_players_) victim_ = -1;
    victim_state_ = cycle < 300 ? 0 : (cycle < 340 ? 1 : (cycle < 540 ? 2 : 0));   // 0 alive, 1 dying, 2 gone
  }

  // ---- fake RAM in the U3_RAM 5a layout
  void w8(uint32_t a, uint8_t v) { ram_[a & (kRamSize - 1)] = v; }
  void w16(uint32_t a, uint16_t v) { w8(a, uint8_t(v)), w8(a + 1, uint8_t(v >> 8)); }
  void w32(uint32_t a, uint32_t v) { w16(a, uint16_t(v)), w16(a + 2, uint16_t(v >> 16)); }

  void write_ram() {
    write_settings();   // [v22-s1]
    const bool battle = phase_ == SessionPhase::InGame && !ram_forced_off_ && (stats_.frames % 2700) < 2580;   // a 2 s "Results" every 45 s
    if (!battle) {
      // what a menu / Results screen looks like: the range holds other code, the count is out of range
      w8(kCount, 0x38);
      for (int s = 0; s < 8; ++s) w32(kTable + 4u * uint32_t(s), 0xE3540000u + uint32_t(s));
      return;
    }
    w8(kCount, uint8_t(n_players_));
    for (int s = 0; s < 8; ++s) {
      const uint32_t p = kObjBase + 0x200u * uint32_t(s);
      w32(kTable + 4u * uint32_t(s), s < n_players_ ? p : 0);
      const Bomber& b = bomber_[size_t(s)];
      const bool dying = s == victim_ && victim_state_ == 1;
      const bool gone = s == victim_ && victim_state_ == 2;
      w16(p + 0x04, uint16_t(int16_t(std::lround(b.x)) - 8));
      w16(p + 0x06, uint16_t(int16_t(std::lround(b.y)) - 24));
      w8(p + 0x0C, gone ? 0 : 1);
      w8(p + 0x58, 1);
      w8(p + 0x59, 1);
      w8(p + 0x5B, uint8_t(s + 1));
      w16(p + 0x1C8, uint16_t(s));
      w8(p + 0x1CA, (dying || gone) ? 6 : 1);
      w8(p + 0x1CC, human_[size_t(s)] ? 1 : 2);
      w8(kAlive + uint32_t(s), (dying || gone) ? 0 : 1);
    }
    w32(kWlWorkPtr, kWlWork);
    w8(kWlWork + 0x12E, uint8_t(own_slot_));
    w16(kRoundEndTimer, decided_ ? 959 : 0);   // [SONAN2]
  }

  // [v22-s1] the battle settings block of U3_RAM_V22 5.1 (player kind and team per slot), on every screen
  void write_settings() {
    for (int s = 0; s < 8; ++s) {
      const bool present = teams_set_ && s < n_players_;
      w8(v22::kSlotKinds + uint32_t(s), present ? (human_[size_t(s)] ? 1 : 4) : 0);
      w8(v22::kSlotTeams + uint32_t(s), present ? teams_[size_t(s)] : 4);
    }
  }

  // ---- the two test patterns
  void put(std::vector<uint32_t>& px, int x, int y, uint32_t c) {
    if (x >= 0 && x < kW && y >= 0 && y < kH) px[size_t(y) * kW + size_t(x)] = c;
  }
  void fill(std::vector<uint32_t>& px, int x0, int y0, int w, int h, uint32_t c) {
    for (int y = y0; y < y0 + h; ++y)
      for (int x = x0; x < x0 + w; ++x) put(px, x, y, c);
  }
  void number(std::vector<uint32_t>& px, int x, int y, uint64_t v, uint32_t c) {
    char s[24];
    std::snprintf(s, sizeof s, "%06llu", (unsigned long long)(v % 1000000));
    for (int i = 0; s[i]; ++i) {
      const uint16_t g = kDigits[s[i] - '0'];
      for (int r = 0; r < 5; ++r)
        for (int q = 0; q < 3; ++q)
          if (g & (1u << (14 - (r * 3 + q)))) fill(px, x + i * 8 + q * 2, y + r * 2, 2, 2, c);
    }
  }

  void draw_top() {
    const int f = int(stats_.frames);
    for (int y = 0; y < kH; ++y) {
      for (int x = 0; x < kW; ++x) {
        const int band = ((x + y + f) / 24) & 1;
        const uint32_t v = uint32_t(40 + y * 90 / kH);
        uint32_t c = 0xFF000000u | ((v / 3) << 16) | ((v / 2 + (band ? 18u : 0u)) << 8) | v;
        if (y < 16) c = 0xFF202848u;   // where the game's HUD band would be
        if ((x % 32) == 0 || (y % 32) == 0) c = 0xFF000000u | ((c >> 1) & 0x7F7F7Fu);
        top_[size_t(y) * kW + size_t(x)] = c;
      }
    }
    fill(top_, 4, 4, 24, 6, 0xFF3DB5FFu);   // "TEST" corner mark (orientation)
    number(top_, 176, 3, stats_.frames, 0xFFFFFFFFu);
    // the 12 key bits the "game" currently sees, as lamps (A B SEL START R L U D R L X Y)
    const uint16_t mask = kb_ | pad_;
    for (int i = 0; i < 12; ++i) fill(top_, 40 + i * 10, 4, 8, 8, (mask & (1u << i)) ? 0xFFFFD23Fu : 0xFF3A3F5Au);
    if (paused_) fill(top_, 120, 80, 16, 32, 0xFFFFFFFFu);
    draw_bombers(top_, 0);
  }

  void draw_bottom() {
    const int f = int(stats_.frames);
    for (int y = 0; y < kH; ++y) {
      for (int x = 0; x < kW; ++x) {
        const bool cell = (((x + f / 2) / 16) + (y / 16)) % 2 == 0;
        uint32_t c = cell ? 0xFF2E6B3Au : 0xFF285C33u;
        if (x == 0 || x == kW - 1 || y == 0 || y == kH - 1) c = 0xFFFFFFFFu;
        bottom_[size_t(y) * kW + size_t(x)] = c;
      }
    }
    fill(bottom_, 4, 4, 24, 6, 0xFFFFD23Fu);
    if (touch_) {
      fill(bottom_, tx_ - 6, ty_, 13, 1, 0xFFFFFFFFu);
      fill(bottom_, tx_, ty_ - 6, 1, 13, 0xFFFFFFFFu);
    }
    draw_bombers(bottom_, kH);
  }

  void draw_bombers(std::vector<uint32_t>& px, int y_off) {
    static const uint32_t cols[8] = {0xFFF4F6FB, 0xFF2B2F3A, 0xFFE5484D, 0xFF3B82F6, 0xFF34C759, 0xFFFFC72C, 0xFFF472B6, 0xFF22D3EE};
    if (phase_ != SessionPhase::InGame) return;
    for (int s = 0; s < n_players_; ++s) {
      if (s == victim_ && victim_state_ == 2) continue;
      const Bomber& b = bomber_[size_t(s)];
      const int x = int(b.x) - 6, y = int(b.y) - 14 - y_off;
      uint32_t c = cols[s];
      if (s == victim_ && victim_state_ == 1) c = 0xFF808080u;
      fill(px, x, y, 12, 14, c);
      fill(px, x + 3, y + 3, 6, 3, 0xFF101010u);
    }
  }

  // ---- silence on an SDL audio device (the real session queues the SPU output here)
  void open_audio() {
    if (cfg_.headless || cfg_.audio_mute) return;
    if (SDL_WasInit(SDL_INIT_AUDIO) == 0) {
      if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return;
      audio_init_ = true;
    }
    SDL_AudioSpec want{}, got{};
    want.freq = 32768;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    audio_ = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);
    if (audio_ != 0) SDL_PauseAudioDevice(audio_, 0);
  }
  void feed_audio() {
    if (audio_ == 0) return;
    const Uint32 queued = SDL_GetQueuedAudioSize(audio_) / 4;
    if (audio_started_ && queued == 0) ++stats_.audio_underruns;
    if (queued < 4096) {
      static const std::vector<int16_t> silence(2 * 1100, 0);   // ~2 DS frames of stereo frames at 32768 Hz
      SDL_QueueAudio(audio_, silence.data(), Uint32(silence.size() * sizeof(int16_t)));
      audio_started_ = true;
    }
  }

  struct Bomber {
    double x = 0, y = 0;
    bool placed = false;
  };

  SessionConfig cfg_;
  std::shared_ptr<AvSink> av_;                         // [h265] video export
  double av_audio_acc_ = 0, av_phase_ = 0, av_phase2_ = 0;
  std::shared_ptr<ReplaySource> replay_;               // [v22-replay] SessionKind::Replay
  ReplayProgress rp_;
  std::pair<uint32_t, uint32_t> rp_last_{0, 0};        // (ds_epoch, n) of the last set played
  uint32_t rp_frame_ = 0, rp_f0_ = 0, rp_next_seen_ = 0;
  uint32_t rp_jump_seen_ = 0;   // [3.7 P-KLIP]
  std::vector<KeyEntry> keymap_;
  std::vector<uint32_t> top_, bottom_;
  std::vector<uint8_t> ram_;
  SessionStats stats_;
  SessionPhase phase_ = SessionPhase::Booting;
  std::vector<SessionEvent> events_;
  clk::time_point created_, next_frame_;
  std::deque<clk::time_point> present_times_;
  double boot_s_ = 2.0;
  bool paced_ = true;
  int own_slot_ = 0, n_players_ = 4;
  std::array<bool, 8> human_{};
  std::array<Bomber, 8> bomber_{};
  int victim_ = -1, victim_state_ = 0;
  uint16_t kb_ = 0, pad_ = 0;
  bool touch_ = false;
  int tx_ = 0, ty_ = 0;
  bool blocked_ = false, paused_ = false, sound_on_ = true, dropped_ = false, ram_forced_off_ = false;
  int volume_ = 100;                                   // task E
  int music_ = 100, effects_ = 100;                    // [SES-AYRI-1] reported as "music" / "effects" by `keys`
  bool ok_active_ = false;                             // task E: the `ok` verbs
  bool local_keys_on_ = false;                         // [v3.1 BAHIS2] the `localkeys` verb
  bool karne_on_ = false, karne_key_ = false;          // [v3.1 KARNE] the `karne` verb
  clk::time_point ok_since_;
  std::array<OkMark, kMaxPlayers> ok_mark_{};
  double ok_cd_from_ = -1;                             // [v3 T1] F1: `ok countdown <s>` (-1 = none, the default)
  clk::time_point ok_cd_since_;
  bool ok_cd_hold_ = false;
  bool guard_screen_ = false, guard_host_ = false, guard_asking_ = false;   // [v22-s1] the `guard` verb
  uint64_t guard_asks_ = 0, guard_passes_ = 0, guard_drops_ = 0;
  std::array<uint8_t, kMaxPlayers> teams_{{4, 4, 4, 4, 4, 4, 4, 4}};        // [v22-s1] the `teams` verb
  bool teams_set_ = false;
  bool decided_ = false;                                                       // [SONAN2] the `decide` verb
  uint64_t presses_ = 0, touches_ = 0, events_seen_ = 0, tab_seen_ = 0, f11_seen_ = 0;
  SDL_AudioDeviceID audio_ = 0;
  bool audio_init_ = false, audio_started_ = false;
#if BLT2_STUB_WMNET
  std::unique_ptr<wmnet::Client> net_;
#endif
};

}  // namespace

std::unique_ptr<EngineSession> EngineSession::create(const SessionConfig& cfg, std::string* error) {
  if (const char* f = std::getenv("BLT2_STUB_CREATE_FAIL"); f != nullptr && *f == '1') {
    if (error) *error = "stub: create failed on request (BLT2_STUB_CREATE_FAIL)";
    return nullptr;
  }
  auto s = std::make_unique<StubSession>(cfg);
  std::string err;
  if (!s->start_net(&err)) {
    if (error) *error = "stub: " + err;
    return nullptr;
  }
  return s;
}

bool replay_playback_supported() { return true; }
// [SEY-8] the stub has no emulator, so it cannot rebuild a match: no spectator link
std::shared_ptr<SpectatorLink> spectator_link_start(const SpectatorConfig&, std::string* error) {
  if (error) *error = "stub build: no spectator session";
  return nullptr;
}
std::string watch_identity_of(const std::string&) { return std::string(); }   // [v22-replay] the stub plays the recorded sets on its picture
// [3.6 DURUM-UYGULAMA] the stub has no core: no state transfer
std::shared_ptr<SpectatorLink> seed_link_start(const SpectatorConfig&, std::string* error) {
  if (error) *error = "stub build: no state transfer";
  return nullptr;
}
void durum_set_app_part(const std::string&) {}
void durum_set_ok_hold(bool) {}
bool RoundPointTake::next(RoundPoint*) { return false; }   // [3.7 P-ANLAR]
void bomb_turbo_allow(int) {}   // [3.6 TURBO-BOMBA]
bool durum_take_loaded(std::string*, uint32_t*) { return false; }
// [REPLAY-SIMID] the stub has no simulation identity: its replays keep the room-identity rule
bool sim_identity_for(const std::string&, std::string*, std::string*, std::string*) { return false; }

namespace stub {
// Stub-only control, declared by its callers (host/desktop, tests) under BLT2_SESSION_STUB. Not part of the seam.
std::string command(EngineSession* s, const std::string& verb, const std::string& arg) {
  auto* st = dynamic_cast<StubSession*>(s);
  if (st == nullptr) return "{\"ok\":false,\"error\":\"no stub session\"}";
  return st->command(verb, arg);
}
}  // namespace stub

// ───────────────────────────────────────────── ram_view (U3_RAM 5a) ──────────────────────────────────────────────
// The read of docs/U3_RAM.md 5a with the verifier's two corrections (death from the object, kind only for slot < n
// with a valid pointer). Written against the stub's fake RAM; the real session may take it over unchanged.
namespace ram_view {

bool read(const uint8_t* ram, uint32_t ram_size, bool rom_known, UiRamSnapshot& out) {
  out = UiRamSnapshot{};
  if (ram == nullptr || ram_size < kRamSize || !rom_known) return false;
  v22::read_teams(ram, ram_size, out.teams);   // [v22-s1] V22-TEAMS, every screen (as session/ram_view.cpp)
  auto u8 = [&](uint32_t a) { return ram[a & (kRamSize - 1)]; };
  auto u16 = [&](uint32_t a) { return uint16_t(u8(a) | (u8(a + 1) << 8)); };
  auto u32 = [&](uint32_t a) { return uint32_t(u16(a)) | (uint32_t(u16(a + 2)) << 16); };
  const int n = u8(kCount);
  if (n < 2 || n > kMaxPlayers) return false;
  for (int s = 0; s < n; ++s) {
    const uint32_t p = u32(kTable + 4u * uint32_t(s));
    if (p < 0x02200000u || p >= 0x02400000u || (p & 3u) != 0) return false;
    if (u8(p + 0x58) != 1 || u8(p + 0x59) != 1 || u8(p + 0x5B) != s + 1 || u16(p + 0x1C8) != s) return false;
    UiRamSlot& r = out.slot[size_t(s)];
    r.valid = true;
    r.x = int16_t(int16_t(u16(p + 0x04)) + 8);
    r.y = int16_t(int16_t(u16(p + 0x06)) + 24);
    r.dying = u8(p + 0x1CA) == 6;
    r.alive = !r.dying;
    r.visible = u8(p + 0x0C) != 0;
    r.kind = u8(p + 0x1CC) == 2 ? RamKind::Cpu : RamKind::Human;
    r.hud_row = int8_t(s / 4);
    r.hud_col = int8_t(s % 4);
  }
  const uint32_t wl = u32(kWlWorkPtr);
  out.own_slot = (wl >= 0x02000000u && wl < 0x02400000u) ? std::min<int>(u8(wl + 0x12E), kMaxPlayers - 1) : 0;
  out.n_players = n;
  const uint16_t end_timer = u16(kRoundEndTimer);   // [SONAN2]
  out.decided = end_timer != 0 && end_timer <= 959;
  out.valid = true;
  return true;
}

bool read_exit(const uint8_t*, uint32_t, bool, ExitField& out) {   // [3.7 P-OZET3] the stub's rounds have no exit
  out = ExitField{};
  return false;
}

// [3.7 X-GIRIS; Q-TELEFON2] the stub's matches have no Recruiting screen: the host's START never waits (host/common/start_gate.h). Without this the
// stub build did not link any more
bool read_recruit(const uint8_t*, uint32_t, bool, Recruit& out) {
  out = Recruit{};
  return false;
}

}  // namespace ram_view

}  // namespace blt2::session
