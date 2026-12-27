// app20/tests/session_soak/soak.cpp -- the R1 gate host (U3_PLAN 5, box U3-1 A gate 2; U3 A1).
//
// A headless test host for EngineSession: no window, the frame loop of U3_PLAN 2 without the UI pass
// (step -> after_present), driven by tests/session_soak/run_soak.py.
//
//   session_soak --rom ROM --out DIR --kinds single,room,party,room --sessions N [--hashes 600]
//                [--relay 127.0.0.1:P --room R --secret S] [--save SAV]
//
// For every session: create -> run until the first `--hashes` DS frames are hashed (and, for rooms, until the
// relay link is up; for party, until the in-process peer ran) -> destroy. One line per session on stdout (JSON):
// kind, identity, engine, frames, relay state, thread count and resident size after the destroy, timings.
// The hashes go to DIR/hashes_<i>_<kind>.txt. `--sessions 1` in a fresh process is the reference.
#include "session/session_api.h"

#define SDL_MAIN_HANDLED
#include <SDL.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef __APPLE__
#include <mach/mach.h>
#endif

using namespace blt2::session;

static int thread_count() {
#ifdef __APPLE__
  thread_act_array_t th = nullptr;
  mach_msg_type_number_t n = 0;
  if (task_threads(mach_task_self(), &th, &n) != KERN_SUCCESS) return -1;
  for (mach_msg_type_number_t i = 0; i < n; ++i) mach_port_deallocate(mach_task_self(), th[i]);
  vm_deallocate(mach_task_self(), vm_address_t(th), vm_size_t(n * sizeof(thread_t)));
  return int(n);
#else
  return -1;
#endif
}
static long long rss_bytes() {
#ifdef __APPLE__
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t cnt = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, task_info_t(&info), &cnt) != KERN_SUCCESS) return -1;
  return (long long)info.resident_size;
#else
  return -1;
#endif
}

int main(int argc, char** argv) {
  std::string rom, out = ".", kinds = "single,room,party,room", relay, room, secret, save;
  int sessions = 20, hashes = 600;
  bool audio = false;   // --audio: the real audio device (muted) instead of frame-timer pacing
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--rom") rom = next();
    else if (a == "--out") out = next();
    else if (a == "--kinds") kinds = next();
    else if (a == "--sessions") sessions = std::atoi(next().c_str());
    else if (a == "--hashes") hashes = std::atoi(next().c_str());
    else if (a == "--relay") relay = next();
    else if (a == "--room") room = next();
    else if (a == "--secret") secret = next();
    else if (a == "--save") save = next();
    else if (a == "--audio") audio = true;
    else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
  }
  std::vector<std::string> ks;
  for (size_t p = 0; p <= kinds.size();) {
    size_t c = kinds.find(',', p);
    if (c == std::string::npos) c = kinds.size();
    ks.push_back(kinds.substr(p, c - p));
    p = c + 1;
  }
  setvbuf(stdout, nullptr, _IOLBF, 0);
  sdl_hints_before_init();
  SDL_SetMainReady();
  if (SDL_Init(SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0) { std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }
  std::printf("{\"event\":\"start\",\"threads\":%d,\"rss\":%lld}\n", thread_count(), rss_bytes());
  int failures = 0;
  if (kinds == "api") {
    // EngineSession API checks on a single-player session: pause stops the frames and resumes them; input block,
    // sound toggle and the debug handler answer; phase Booting -> InGame; frame/RAM views; one session per process
    SessionConfig cfg;
    cfg.rom_path = rom;
    cfg.audio_device = false;
    std::string err;
    auto s = EngineSession::create(cfg, &err);
    auto chk = [&](bool c, const char* what) {
      std::printf("{\"check\":\"%s\",\"ok\":%s}\n", what, c ? "true" : "false");
      if (!c) ++failures;
    };
    chk(s != nullptr, "create");
    if (!s) return 1;
    std::string err2;
    chk(EngineSession::create(cfg, &err2) == nullptr && !err2.empty(), "second create refused");
    chk(session_alive(), "session_alive");
    for (int k = 0; k < 120; ++k) { s->step(); s->after_present(); }
    chk(s->phase() == SessionPhase::InGame, "phase InGame");
    auto ev = s->take_events();
    chk(!ev.empty() && ev[0].kind == SessionEventKind::PhaseChanged, "PhaseChanged event");
    const uint64_t f0 = s->stats().frames;
    s->set_paused(true);
    for (int k = 0; k < 60; ++k) { s->step(); s->after_present(); }
    chk(s->stats().frames == f0, "pause: no frames");
    s->set_paused(false);
    for (int k = 0; k < 60; ++k) { s->step(); s->after_present(); }
    chk(s->stats().frames == f0 + 60, "resume: frames again");
    s->set_input_blocked(true);
    s->step(); s->after_present();
    s->set_input_blocked(false);
    s->set_sound_on(false);
    s->set_sound_on(true);
    chk(s->debug_command("{\"cmd\":\"ping\"}") == "{\"ok\":true}", "debug_command ping");
    chk(s->debug_command("{\"cmd\":\"frontend_stats\"}").find("\"frames\":") != std::string::npos, "debug frontend_stats");
    const FrameView fv = s->frame();
    // SW-2D S2: a BLT2_RENDERER=gl session hands out the renderer's output texture instead of CPU pixels
    chk(fv.width == 256 && fv.height == 192 &&
            (fv.kind == FrameView::Kind::GlTextureArray ? fv.gl_texture != 0 && !fv.top && !fv.bottom : fv.top && fv.bottom),
        "frame view");
    chk(s->main_ram() && s->main_ram_size() == 0x400000u, "main_ram 4 MiB");
    chk(s->rom_known(), "rom_known (EU YB2P)");
    blt2::UiRamSnapshot snap;
    chk(!s->read_ram(snap) && !snap.valid, "read_ram on the title screen: no tags");
    chk(s->stats().present_fps > 50.0f, "stats present_fps");
    auto key = [](SDL_Scancode sc, bool down) {
      SDL_Event e{};
      e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
      e.key.keysym.scancode = sc;
      return e;
    };
    chk(s->handle_sdl_event(key(SDL_SCANCODE_Z, true)) && s->handle_sdl_event(key(SDL_SCANCODE_Z, false)),
        "default keymap: Z is a DS key");
    chk(!s->handle_sdl_event(key(SDL_SCANCODE_K, true)), "default keymap: K is not");
    s.reset();
    chk(!session_alive(), "destroyed");
    // a Kontroller rebind applies to the next session in the same process (keymap re-read at create)
    cfg.keymap = "A=K";
    s = EngineSession::create(cfg, &err);
    chk(s != nullptr, "create with keymap A=K");
    if (s) {
      s->step(); s->after_present();
      chk(s->handle_sdl_event(key(SDL_SCANCODE_K, true)) && s->handle_sdl_event(key(SDL_SCANCODE_K, false)),
          "keymap A=K: K is a DS key in the next session");
      chk(!s->handle_sdl_event(key(SDL_SCANCODE_Z, true)), "keymap A=K: Z no longer");
      s.reset();
    }
    cfg.keymap.clear();
    s = EngineSession::create(cfg, &err);
    chk(s && s->handle_sdl_event(key(SDL_SCANCODE_Z, true)) && !s->handle_sdl_event(key(SDL_SCANCODE_K, true)),
        "keymap back to the default in the session after");
    s.reset();
    std::printf("{\"event\":\"end\",\"failures\":%d}\n", failures);
    SDL_Quit();
    return failures ? 1 : 0;
  }
  for (int i = 0; i < sessions; ++i) {
    const std::string kind = ks[size_t(i) % ks.size()];
    SessionConfig cfg;
    cfg.rom_path = rom;
    cfg.save_path = save;               // empty = no save (read-only); the soak never writes a save
    cfg.player_name = "Soak";
    cfg.audio_device = audio;           // default: frame-timer pacing (BLT2_AUDIO=none), as the headless flows
    cfg.audio_mute = true;              // --audio: CoreAudio consumes the queue, plays silence
    cfg.frame_hashes = hashes;
    if (kind == "single") cfg.kind = SessionKind::Single;
    else if (kind == "party") { cfg.kind = SessionKind::Party; cfg.party_players = 4; }
    else if (kind == "room" || kind == "room_interp") {
      // room = EngineChoice::Auto (JIT on this lockstep-class member, ruling 38); room_interp = the Gelişmiş
      // interpreter option: the soak then switches JIT <-> interpreter between sessions (R1)
      if (kind == "room_interp") cfg.engine = EngineChoice::Interp;
      cfg.kind = SessionKind::RoomHost;
      cfg.role = "parent";
      cfg.relay_addr = relay;
      cfg.slot = 0;
      cfg.extra_env = {{"NDS_WMNET_ROOM", room}, {"NDS_WMNET_DEV_SECRET", secret}};
    } else { std::fprintf(stderr, "unknown kind %s\n", kind.c_str()); return 2; }
    const auto t0 = std::chrono::steady_clock::now();
    std::string err;
    auto s = EngineSession::create(cfg, &err);
    if (!s) {
      std::printf("{\"i\":%d,\"kind\":\"%s\",\"error\":\"%s\"}\n", i, kind.c_str(), err.c_str());
      ++failures;
      continue;
    }
    const std::string id = s->identity();
    const bool jit = s->jit();
    int peak_threads = thread_count();
    std::string relay_state;
    bool linked = false;
    uint64_t steps = 0;
    for (;;) {
      s->step();
      s->after_present();
      ++steps;
      for (const auto& e : s->take_events())
        if (e.kind == SessionEventKind::Error || e.kind == SessionEventKind::Rejected)
          std::fprintf(stderr, "[soak] session %d event %d reason %d %s\n", i, int(e.kind), e.reason, e.text.c_str());
      const bool hashed = int(s->frame_hashes().size()) >= hashes;
      const uint64_t nf = s->frame_hashes().size();
      (void)nf;
      if (steps % 30 == 0) peak_threads = std::max(peak_threads, thread_count());
      if (cfg.kind == SessionKind::RoomHost) {
        relay_state = s->stats().relay_state;
        if (relay_state == "connected") linked = true;
        if (hashed && linked && s->stats().frames > 200) break;
      } else if (kind == "party") {
        if (hashed && s->phase() == SessionPhase::InGame && s->stats().frames > 200) break;
      } else if (hashed) {
        break;
      }
      if (s->phase() == SessionPhase::Ended || steps > 6000) break;
    }
    const auto t1 = std::chrono::steady_clock::now();
    // hashes before the destroy
    {
      const std::string path = out + "/hashes_" + std::to_string(i) + "_" + kind + ".txt";
      if (FILE* f = std::fopen(path.c_str(), "w")) {
        for (uint64_t h : s->frame_hashes()) std::fprintf(f, "%016llx\n", (unsigned long long)h);
        std::fclose(f);
      }
    }
    const size_t nh = s->frame_hashes().size();
    const uint64_t frames = s->stats().frames;
    const uint32_t underruns = s->stats().audio_underruns;
    const float fps = s->stats().present_fps;
    s.reset();   // destroy
    const auto t2 = std::chrono::steady_clock::now();
    const int threads_after = thread_count();
    const long long rss = rss_bytes();
    const bool ok = int(nh) >= hashes && (cfg.kind != SessionKind::RoomHost || linked);
    if (!ok) ++failures;
    std::printf("{\"i\":%d,\"kind\":\"%s\",\"ok\":%s,\"identity\":\"%s\",\"engine\":\"%s\",\"hashes\":%zu,"
                "\"loop_frames\":%llu,\"relay_linked\":%s,\"peak_threads\":%d,\"threads_after\":%d,\"rss_after\":%lld,"
                "\"run_s\":%.2f,\"destroy_ms\":%.1f,\"underruns\":%u,\"fps_last_s\":%.2f}\n",
                i, kind.c_str(), ok ? "true" : "false", id.c_str(), jit ? "jit" : "interp", nh,
                (unsigned long long)frames, linked ? "true" : "false", peak_threads, threads_after, rss,
                std::chrono::duration<double>(t1 - t0).count(),
                std::chrono::duration<double, std::milli>(t2 - t1).count(), underruns, fps);
  }
  std::printf("{\"event\":\"end\",\"threads\":%d,\"rss\":%lld,\"failures\":%d}\n", thread_count(), rss_bytes(), failures);
  SDL_Quit();
  return failures ? 1 : 0;
}
