// app20/tests/replay_ui/main.cpp -- the replay UI harness (task H): "Tekrarlar" and the playback bar on SDL's dummy video
// driver with the software renderer, like tests/ui_host. The DS picture is two generated 256x192 test patterns (never a
// game frame); every replay row and player name is a fixture string.
//
//   replay_ui --headless --all-shots DIR          every fixture at 1280x720, 1920x1080, 960x720 in TR and EN -> DIR/*.png
//   replay_ui --headless --pad-tests               the built-in d-pad/A/B scripts: each control emits its ReplayAction
//                                                  (both run one child process per case: ui::init is once per process)
//   replay_ui [--headless] --fixture NAME [--size WxH] [--lang tr|en] [--pad "down,a,expect_action replay_play r0"]
//             [--shot FILE] [--frames N]           one fixture (a window without --headless; Ctrl/Cmd+Q quits)
//   replay_ui --list                               fixture names
//
// Pad script steps (comma separated): up down left right a b [xN] | wait N | expect_action KIND [ARG] (ARG: a substring of
// the path, or the value) | expect_none (nothing since the last expect) | never KIND (not emitted at all so far).
// Every emitted action is printed as "[action] KIND path=... value=...".
#include <SDL.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_sdlrenderer2.h"
#include "imgui.h"
#include "png_writer.h"
#include "ui/replay/replay_ui.h"
#include "ui/ui.h"

#ifndef BLT2_ASSETS_DIR
#define BLT2_ASSETS_DIR "assets"
#endif

namespace {

using namespace blt2;

// ── fixtures ──

struct Fixture {
  std::string name;
  bool bar = false;
  UiReplayList list;
  UiReplayPlayer pl;
  std::string pre;   // pad steps run before the shot (e.g. open the delete confirm)
};

UiReplayEntry entry(int i, const std::string& room, const std::string& kind, int players, uint32_t dur_ms, int rounds) {
  static const char* const names[8] = {"Ayşe", "Mert", "Can", "Zeynep", "Oğuz", "İpek", "Barış", "Şule"};
  UiReplayEntry e;
  e.path = "/replays/r" + std::to_string(i) + ".blt2rep";
  e.file_name = "r" + std::to_string(i) + ".blt2rep";
  e.created_unix = 1792615200 - int64_t(i) * 3700;
  char when[32];
  std::snprintf(when, sizeof when, "%d Eki %02d:%02d", 21 - i / 7, (23 - i % 24 + 24) % 24, (40 + i * 7) % 60);
  e.when = when;
  e.room_name = room;
  e.room_kind = kind;
  for (int s = 0; s < players; ++s) e.players.push_back(UiReplaySeat{s, names[s]});
  e.duration_ms = dur_ms;
  e.rounds = uint16_t(rounds);
  e.size_bytes = 3200000;
  return e;
}

std::vector<Fixture> fixtures() {
  std::vector<Fixture> v;
  Fixture empty;
  empty.name = "board_empty";
  v.push_back(empty);

  Fixture three;
  three.name = "board_3";
  three.list.entries.push_back(entry(0, "Cuma akşamı", "lan", 4, 754000, 3));
  three.list.entries.push_back(entry(1, "Ayşe'nin Odası · Çılgın Bombacılar Ligi Şampiyonası", "internet", 8, 1312000, 5));
  three.list.entries.back().pinned = true;
  three.list.entries.push_back(entry(2, "Parti Modu", "party", 3, 0, 0));
  three.list.entries.back().partial = true;
  v.push_back(three);

  Fixture confirm = three;
  confirm.name = "board_confirm";
  confirm.pre = "right x2,a,wait 3";
  v.push_back(confirm);

  Fixture thirty;
  thirty.name = "board_30";
  for (int i = 0; i < 30; ++i) {
    thirty.list.entries.push_back(entry(i, "Oda " + std::to_string(i + 1), i % 3 == 0 ? "internet" : "lan", 2 + i % 7, 300000 + uint32_t(i) * 23000, 1 + i % 5));
    thirty.list.entries.back().pinned = i % 4 == 1;
  }
  thirty.list.focus_path = thirty.list.entries[24].path;
  v.push_back(thirty);

  Fixture badges;
  badges.name = "board_badges";
  badges.list.recording_on = false;
  badges.list.keep_auto = 8;
  badges.list.entries.push_back(entry(0, "Eski sürüm odası", "internet", 6, 900000, 4));
  badges.list.entries.back().compat = UiReplayCompat::OtherVersion;
  badges.list.entries.push_back(entry(1, "Başka BIOS", "lan", 2, 400000, 2));
  badges.list.entries.back().compat = UiReplayCompat::OtherBios;
  badges.list.entries.back().pinned = true;
  badges.list.entries.push_back(entry(2, "Çöken maç", "lan", 5, 0, 0));
  badges.list.entries.back().partial = true;
  badges.list.entries.push_back(entry(3, "Bozuk dosya", "lan", 0, 0, 0));
  badges.list.entries.back().compat = UiReplayCompat::Damaged;
  badges.list.entries.back().partial = true;
  badges.list.entries.push_back(entry(4, "Yarım ve eski", "internet", 4, 0, 0));
  badges.list.entries.back().compat = UiReplayCompat::OtherVersion;
  badges.list.entries.back().partial = true;
  v.push_back(badges);

  // [REPLAY-IDX] the damaged row's Oynat opened the card: "Bu tekrar bozuk, oynatılamıyor." / "Silinsin mi?" [Sil] [Kalsın]
  Fixture broken = badges;
  broken.name = "board_broken";
  broken.pre = "down x3,left,a,wait 3";
  v.push_back(broken);

  UiReplayPlayer pl;
  pl.room_name = "Ayşe'nin Odası";
  pl.when = "21 Eki 23:40";
  pl.round = 2, pl.rounds = 5, pl.t_ms = 192000, pl.total_ms = 754000, pl.can_next_round = true;
  Fixture paused;
  paused.name = "bar_paused";
  paused.bar = true;
  paused.pl = pl;
  paused.pl.paused = true;
  v.push_back(paused);
  Fixture fast = paused;
  fast.name = "bar_4x";
  fast.pl.paused = false;
  fast.pl.speed = 4;
  v.push_back(fast);
  Fixture seek = paused;
  seek.name = "bar_seeking";
  seek.pl.paused = false;
  seek.pl.seeking = true;
  seek.pl.round = 3;
  v.push_back(seek);
  Fixture last = paused;
  last.name = "bar_last";
  last.pl.paused = false;
  last.pl.round = 5, last.pl.t_ms = 700000, last.pl.can_next_round = false;
  v.push_back(last);
  return v;
}

const Fixture* find_fixture(const std::vector<Fixture>& all, const std::string& n) {
  for (const Fixture& f : all) {
    if (f.name == n) return &f;
  }
  return nullptr;
}

UiFrameInput base_input(Lang lang) {
  UiFrameInput in;
  in.settings.language = lang;
  in.settings.player_name = "Ayşe";
  in.state = AppState::Home;
  // the players panel of a replay: names from the header, no network (single-like: no ping column)
  static const char* const names[8] = {"Ayşe", "Mert", "Can", "Zeynep", "Oğuz", "İpek", "Barış", "Şule"};
  in.match.kind = MatchKind::Single;
  for (int s = 0; s < 8; ++s) {
    UiMember& m = in.match.roster[size_t(s)];
    m.present = s < 6;
    m.slot = s;
    m.name = names[s];
  }
  in.match.ram.valid = true;
  in.match.ram.n_players = 6;
  in.match.ram.own_slot = 2;
  for (int s = 0; s < 6; ++s) {
    UiRamSlot& r = in.match.ram.slot[size_t(s)];
    r.valid = true;
    r.x = int16_t(40 + 36 * s);
    r.y = int16_t(s < 4 ? 90 + 20 * s : 260 + 30 * (s - 4));
    r.kind = s == 5 ? RamKind::Cpu : RamKind::Human;
    r.hud_row = int8_t(s >= 4 ? 1 : 0);
    r.hud_col = int8_t(s % 4);
  }
  in.match.ram.slot[3].alive = false;
  in.match.ram.slot[3].dying = true;
  in.settings.name_tags_on = true;
  return in;
}

// ── the placeholder DS picture (generated test patterns, as tests/ui_host) ──

SDL_Texture* make_screen(SDL_Renderer* r, bool bottom) {
  SDL_Texture* t = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 256, 192);
  if (t == nullptr) return nullptr;
  std::vector<uint32_t> px(256 * 192);
  for (int y = 0; y < 192; ++y) {
    for (int x = 0; x < 256; ++x) {
      const int v = 40 + y * 100 / 192;
      uint32_t c = bottom ? ((((x / 16) + (y / 16)) % 2 == 0) ? 0xFF2E6B3Au : 0xFF285C33u)
                          : (0xFF000000u | (uint32_t(v / 3) << 16) | (uint32_t(v / 2) << 8) | uint32_t(v));
      if (!bottom && y < 16) c = 0xFF202848u;
      if ((x % 16 == 0) || (y % 16 == 0)) c = 0xFF000000u | ((c >> 1) & 0x7F7F7F);
      if (x == 0 || x == 255 || y == 0 || y == 191) c = 0xFFFFFFFFu;
      px[size_t(y) * 256 + size_t(x)] = c;
    }
  }
  SDL_UpdateTexture(t, nullptr, px.data(), 256 * 4);
  return t;
}

// ── the pad script ──

struct Step {
  enum Kind { Press, Wait, Expect, ExpectNone, Never } kind = Wait;
  ImGuiKey key = ImGuiKey_None;
  int count = 1;
  std::string a, b;
};

bool parse(const std::string& src, std::vector<Step>& out, std::string* err) {
  std::stringstream ss(src);
  std::string item;
  while (std::getline(ss, item, ',')) {
    std::istringstream ls(item);
    std::string cmd, a, b;
    ls >> cmd >> a >> b;
    if (cmd.empty()) continue;
    Step st;
    static const struct {
      const char* n;
      ImGuiKey k;
    } keys[] = {{"up", ImGuiKey_GamepadDpadUp}, {"down", ImGuiKey_GamepadDpadDown}, {"left", ImGuiKey_GamepadDpadLeft},
                {"right", ImGuiKey_GamepadDpadRight}, {"a", ImGuiKey_GamepadFaceDown}, {"b", ImGuiKey_GamepadFaceRight}};
    bool key = false;
    for (const auto& k : keys) {
      if (cmd == k.n) {
        st.kind = Step::Press, st.key = k.k, key = true;
        if (!a.empty() && a[0] == 'x') st.count = std::max(1, std::atoi(a.c_str() + 1));
      }
    }
    if (!key) {
      if (cmd == "wait") st.kind = Step::Wait, st.count = std::max(1, std::atoi(a.c_str()));
      else if (cmd == "expect_action") st.kind = Step::Expect, st.a = a, st.b = b;
      else if (cmd == "expect_none") st.kind = Step::ExpectNone;
      else if (cmd == "never") st.kind = Step::Never, st.a = a;
      else {
        *err = "unknown pad step '" + cmd + "' (d-pad/A/B only)";
        return false;
      }
    }
    out.push_back(st);
  }
  return true;
}

bool matches(const ReplayAction& x, const std::string& kind, const std::string& arg) {
  if (kind != to_string(x.kind)) return false;
  if (arg.empty()) return true;
  return x.path.find(arg) != std::string::npos || std::to_string(x.value) == arg;
}

// ── one run: a window, the UI and the fixture's frames (one per process: ui::init is once per process) ──

// frames before the first scripted press: the board's default focus is applied over the first frames (child windows,
// nav cursor), as a person cannot press within the first 100 ms either
constexpr int kSettle = 6;

struct RunResult {
  bool ok = true;
  std::string error;
  std::vector<ReplayAction> actions;
};

RunResult run(const Fixture& fx, int w, int h, Lang lang, const std::string& script, const std::string& shot, bool headless, int min_frames,
              bool quiet) {
  RunResult res;
  std::vector<Step> steps;
  if (!parse(fx.pre.empty() ? script : fx.pre + (script.empty() ? "" : "," + script), steps, &res.error)) {
    res.ok = false;
    return res;
  }
  Uint32 wflags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | (headless ? SDL_WINDOW_HIDDEN : 0);
  SDL_Window* window = SDL_CreateWindow("replay_ui (Bomberman Land Touch! 2 app20, task H)", SDL_WINDOWPOS_CENTERED,
                                        SDL_WINDOWPOS_CENTERED, w, h, wflags);
  SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, -1, headless ? SDL_RENDERER_SOFTWARE : SDL_RENDERER_ACCELERATED) : nullptr;
  if (window != nullptr && renderer == nullptr) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
  if (renderer == nullptr) {
    res.ok = false;
    res.error = std::string("SDL window/renderer: ") + SDL_GetError();
    if (window) SDL_DestroyWindow(window);
    return res;
  }
  ui::InitInfo info;
  info.assets_dir = BLT2_ASSETS_DIR;
  std::string err;
  if (!ui::init(info, &err) && !quiet) std::fprintf(stderr, "replay_ui: ui::init: %s (continuing)\n", err.c_str());
  ui::replay::reset_state();
  ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
  ImGui_ImplSDLRenderer2_Init(renderer);
  SDL_Texture* top = make_screen(renderer, false);
  SDL_Texture* bottom = make_screen(renderer, true);

  const bool interactive = !headless && script.empty() && shot.empty();
  size_t step = 0;
  int step_frame = 0, frame = 0;
  ImGuiKey held = ImGuiKey_None;
  size_t expect_from = 0;
  bool done = false;
  while (!done) {
    const bool scripting = frame > kSettle;   // this frame takes part in the script (press and step count alike)
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      ImGui_ImplSDL2_ProcessEvent(&e);
      if (e.type == SDL_QUIT) done = true;
      if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_q && (e.key.keysym.mod & (KMOD_CTRL | KMOD_GUI))) done = true;
    }
    int fb_w = 0, fb_h = 0;
    SDL_GetRendererOutputSize(renderer, &fb_w, &fb_h);
    UiFrameInput in = base_input(lang);
    in.timing.time_s = interactive ? double(SDL_GetTicks()) / 1000.0 : 2.0;
    in.timing.frame = uint64_t(frame);
    in.window.fb_w = fb_w, in.window.fb_h = fb_h, in.window.dpi_scale = 1.0f;
    in.match.ds_rect = default_ds_rect(fb_w, fb_h);
    in.input.last_device = InputDevice::Pad;
    ImGui_ImplSDLRenderer2_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(fb_w), float(fb_h));
    io.DisplayFramebufferScale = ImVec2(1, 1);
    if (!interactive) {
      io.DeltaTime = 1.0f / 60.0f;
      io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);   // no mouse: nothing hovers in shots and scripts
    }
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    if (held != ImGuiKey_None) {
      io.AddKeyEvent(held, false);
      held = ImGuiKey_None;
    } else if (scripting && step < steps.size() && steps[step].kind == Step::Press && step_frame % 4 == 0) {
      held = steps[step].key;
      io.AddKeyEvent(held, true);
    }
    ImGui::NewFrame();
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    std::vector<ReplayAction> acts;
    if (fx.bar) {
      const UiRect& d = in.match.ds_rect;
      const SDL_Rect a{d.x, d.y, d.w, d.h / 2}, b{d.x, d.y + d.h / 2, d.w, d.h - d.h / 2};
      SDL_RenderCopy(renderer, top, nullptr, &a);
      SDL_RenderCopy(renderer, bottom, nullptr, &b);
      ui::replay::draw_replay_bar_frame(in, fx.pl, acts);
    } else {
      ui::replay::draw_replays_frame(in, fx.list, acts);
    }
    ImGui::Render();
    ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
    ++frame;
    for (const ReplayAction& a : acts) {
      if (!quiet) std::printf("[action] %s path=%s value=%d\n", to_string(a.kind), a.path.c_str(), a.value);
      res.actions.push_back(a);
    }
    const bool steps_done = step >= steps.size();
    if (!interactive && steps_done && frame >= min_frames) {
      if (!shot.empty()) {
        std::vector<uint8_t> pixels(size_t(fb_w) * size_t(fb_h) * 4);
        if (SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_RGBA32, pixels.data(), fb_w * 4) != 0 ||
            !tools::write_png_rgba(shot.c_str(), fb_w, fb_h, pixels.data())) {
          res.ok = false;
          res.error = "screenshot failed: " + shot;
        } else if (!quiet) {
          std::printf("[shot] %s %dx%d\n", shot.c_str(), fb_w, fb_h);
        }
      }
      done = true;
    }
    SDL_RenderPresent(renderer);
    if (scripting && !steps_done) {
      Step& st = steps[step];
      ++step_frame;
      bool adv = false;
      switch (st.kind) {
        case Step::Press: adv = step_frame >= 4 * st.count; break;
        case Step::Wait: adv = step_frame >= st.count; break;
        case Step::Expect: {
          bool seen = false;
          for (size_t i = expect_from; i < res.actions.size(); ++i) seen = seen || matches(res.actions[i], st.a, st.b);
          if (!seen) {
            res.ok = false;
            res.error = "expected " + st.a + (st.b.empty() ? "" : " " + st.b);
            done = true;
          }
          expect_from = res.actions.size();
          adv = true;
          break;
        }
        case Step::ExpectNone:
          if (res.actions.size() != expect_from) {
            res.ok = false;
            res.error = std::string("expected no action, got ") + to_string(res.actions[expect_from].kind);
            done = true;
          }
          adv = true;
          break;
        case Step::Never:
          for (const ReplayAction& a : res.actions) {
            if (st.a == to_string(a.kind)) {
              res.ok = false;
              res.error = "emitted " + st.a;
              done = true;
            }
          }
          adv = true;
          break;
      }
      if (adv) {
        ++step;
        step_frame = 0;
      }
    }
    if (frame > 2000) {
      res.ok = false;
      res.error = "script did not finish";
      done = true;
    }
  }
  SDL_DestroyTexture(top);
  SDL_DestroyTexture(bottom);
  ImGui_ImplSDLRenderer2_Shutdown();
  ImGui_ImplSDL2_Shutdown();
  ui::shutdown();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  return res;
}

struct PadTest {
  const char* fixture;
  const char* script;
  int w = 1280, h = 720;
};

// Each control of both screens, by pad only.
const PadTest kPadTests[] = {
    {"board_3", "a,expect_action replay_play r0"},
    {"board_3", "right,a,expect_action replay_pin r0"},
    {"board_3", "down,right,a,expect_action replay_unpin r1"},
    {"board_3", "right x2,a,expect_none,a,expect_none,a,left,a,expect_action replay_delete r0"},
    {"board_3", "right x2,a,b,expect_none,b,expect_action replay_back,never replay_delete"},
    {"board_3", "b,expect_action replay_back"},
    {"board_3", "down x2,a,expect_action replay_play r2"},
    {"board_30", "down x5,a,expect_action replay_play r29"},
    {"board_30", "up x3,right,a,expect_action replay_unpin r21"},
    // rows 0 (other version) and 3 (damaged): Oynat is greyed, the focus starts on Kaydet; [REPLAY-IDX] a damaged row's
    // Oynat is reachable (left) and opens the broken card
    {"board_badges", "a,expect_action replay_pin r0,left,a,expect_action replay_pin r0,never replay_play"},
    {"board_badges", "down x3,a,expect_action replay_pin r3,never replay_play"},
    // [REPLAY-IDX] a damaged row's Oynat opens the broken card (never a play); "Kalsın" has the focus: A, B keep the file;
    // left + A = "Sil" deletes it; after "Kalsın" the focus is back on that row's Oynat (A opens the card again)
    {"board_badges", "down x3,left,a,expect_none,a,expect_none,never replay_play,never replay_delete"},
    {"board_badges", "down x3,left,a,b,expect_none,never replay_back,never replay_delete"},
    {"board_badges", "down x3,left,a,left,a,expect_action replay_delete r3,never replay_play"},
    {"board_badges", "down x3,left,a,a,a,left,a,expect_action replay_delete r3"},
    {"board_badges", "down,a,expect_action replay_unpin r1,down,left,a,expect_action replay_play r2"},
    {"board_empty", "a,expect_action replay_back"},
    {"bar_paused", "a,expect_action replay_toggle_pause"},
    {"bar_paused", "down,left x2,right x2,a,expect_action replay_set_speed 4"},
    {"bar_4x", "down,left x2,a,expect_action replay_set_speed 1"},
    {"bar_paused", "down x2,a,expect_action replay_next_round"},
    {"bar_paused", "down x3,a,expect_action replay_exit"},
    {"bar_paused", "b,expect_action replay_exit"},
    {"bar_seeking", "a,expect_action replay_exit,never replay_toggle_pause,never replay_set_speed"},
    {"bar_last", "down x2,a,never replay_next_round,down,a,expect_action replay_exit"},
    {"bar_paused", "a,expect_action replay_toggle_pause", 640, 720},   // no side room: the bar pill
    {"bar_paused", "right x5,a,expect_action replay_exit", 640, 720},
    {"bar_paused", "right x2,a,expect_action replay_set_speed 2", 640, 720},
};

}  // namespace

int main(int argc, char** argv) {
  bool headless = false, list = false, pad_tests = false, quiet = false, no_actions = false;
  std::string all_dir, fixture = "board_3", pad, shot;
  int w = 1280, h = 720, frames = 3;
  Lang lang = Lang::Tr;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
    if (a == "--headless") headless = true;
    else if (a == "--list") list = true;
    else if (a == "--pad-tests") pad_tests = true;
    else if (a == "--quiet") quiet = true;
    else if (a == "--no-actions") no_actions = true;   // fail if anything is emitted (shots take no input)
    else if (a == "--all-shots") all_dir = next();
    else if (a == "--fixture") fixture = next();
    else if (a == "--pad") pad = next();
    else if (a == "--shot") shot = next();
    else if (a == "--frames") frames = std::max(1, std::atoi(next().c_str()));
    else if (a == "--lang") lang = next() == "en" ? Lang::En : Lang::Tr;
    else if (a == "--size") {
      const std::string s = next();
      if (std::sscanf(s.c_str(), "%dx%d", &w, &h) != 2) {
        std::fprintf(stderr, "replay_ui: bad --size %s\n", s.c_str());
        return 2;
      }
    } else {
      std::fprintf(stderr, "replay_ui: unknown argument %s\n", a.c_str());
      return 2;
    }
  }
  const std::vector<Fixture> all = fixtures();
  if (list) {
    for (const Fixture& f : all) std::printf("%s\n", f.name.c_str());
    return 0;
  }
  if (headless && std::getenv("SDL_VIDEODRIVER") == nullptr) SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
    std::fprintf(stderr, "replay_ui: SDL_Init failed: %s\n", SDL_GetError());
    return 1;
  }
  int failed = 0;
  // --all-shots and --pad-tests run every case in a child process of its own: ui::init is once per process (the font
  // files stay with the atlas), and each case starts from a fresh UI as a board does when it is entered
  auto child = [&](const std::string& args) {
#if defined(_WIN32)
    // W3-3: std::system runs `cmd.exe /c <line>`, which strips the first and the last quote of a line that starts with a
    // quote; the whole line gets one more pair, as cmd.exe's own rules ask for
    const std::string cmd = "\"\"" + std::string(argv[0]) + "\" --headless " + args + "\"";
#else
    const std::string cmd = "\"" + std::string(argv[0]) + "\" --headless " + args;
#endif
    return std::system(cmd.c_str()) == 0;
  };
  if (!all_dir.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(all_dir), ec);
    const int sizes[3][2] = {{1280, 720}, {1920, 1080}, {960, 720}};
    int n = 0;
    for (const Fixture& f : all) {
      for (const auto& sz : sizes) {
        for (const char* l : {"tr", "en"}) {
          char path[512];
          std::snprintf(path, sizeof path, "%s/%s_%dx%d_%s.png", all_dir.c_str(), f.name.c_str(), sz[0], sz[1], l);
          char args[768];
          std::snprintf(args, sizeof args, "--quiet --no-actions --fixture %s --size %dx%d --lang %s --shot \"%s\"", f.name.c_str(), sz[0],
                        sz[1], l, path);
          ++n;
          if (!child(args)) {
            ++failed;
            std::fprintf(stderr, "replay_ui: %s failed\n", path);
          }
        }
      }
    }
    std::printf("[shots] %d written to %s, %d failed\n", n, all_dir.c_str(), failed);
  } else if (pad_tests) {
    int n = 0;
    for (const PadTest& t : kPadTests) {
      char args[768];
      std::snprintf(args, sizeof args, "--quiet --fixture %s --size %dx%d --pad \"%s\"", t.fixture, t.w, t.h, t.script);
      const bool ok = child(args);
      ++n;
      std::printf("[%s] %s %dx%d: %s\n", ok ? " ok " : "FAIL", t.fixture, t.w, t.h, t.script);
      std::fflush(stdout);
      if (!ok) ++failed;
    }
    std::printf("[pad] %d script(s), %d failed\n", n, failed);
  } else {
    const Fixture* f = find_fixture(all, fixture);
    if (f == nullptr) {
      std::fprintf(stderr, "replay_ui: unknown fixture %s (--list)\n", fixture.c_str());
      SDL_Quit();
      return 2;
    }
    const RunResult r = run(*f, w, h, lang, pad, shot, headless, frames, quiet);
    if (!r.ok) {
      std::fprintf(stderr, "replay_ui: %s %s: %s\n", fixture.c_str(), pad.c_str(), r.error.c_str());
      ++failed;
    } else if (no_actions && !r.actions.empty()) {
      std::fprintf(stderr, "replay_ui: %s emitted %s without input\n", fixture.c_str(), to_string(r.actions[0].kind));
      ++failed;
    } else if (!pad.empty() && !quiet) {
      std::printf("[pad] script passed\n");
    }
  }
  SDL_Quit();
  return failed == 0 ? 0 : 1;
}
