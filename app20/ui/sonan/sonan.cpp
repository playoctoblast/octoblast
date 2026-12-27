// app20/ui/sonan/sonan.cpp -- see sonan.h (Son An prototype, V3_SONRASI B12).
#include "ui/sonan/sonan.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "imgui_internal.h"   // RegisterUserTexture, ImTextureDataQueueUpload (ImGui 1.92's texture protocol)
#include "ui/overlay/overlay.h"
#include "ui/screens/mobile.h"
#include "ui/sonan/board_geom.h"
#include "ui/sonan/ring.h"
#include "ui/sonan/trophy.h"
#include "ui/ui.h"
#include "ui/widgets.h"

namespace blt2::ui {

void sonan_feed(const uint32_t* top, const uint32_t* bottom, uint64_t ds_frame) { sonan::feed(top, bottom, ds_frame); }

namespace sonan {

namespace {

constexpr double kMiB = 1.0 / (1024.0 * 1024.0);

struct Glue {
  bool init = false;
  bool on = false;       // not hard-off (BLT2_SONAN=0)
  bool logged = false;
  Recorder rec;
  // this frame's pixels (feed -> frame)
  const uint32_t* top = nullptr;
  const uint32_t* bottom = nullptr;
  uint64_t ds_frame = 0;
  bool fed = false;
  // the board
  bool showing = false;
  InputShield shield;    // [SONAN-DAR REV-DAR-A] the host's input routing: the narrow board's touch targets as last drawn
  bool hidden = false;   // [SONAN-DAR] narrow board: put away with its button (until the board closes)
  bool narrow_layout = false;   // [3.6 D-SAHIP-CEVAP DAR-2] the board on screen is the narrow one (the only one with a hide): the key / R3 act on it
  double t0 = 0;
  ImTextureData* tex = nullptr;
  int tile = 0;
  std::array<int, kMaxPlayers> shown{};   // the clip frame each atlas cell holds (-1 none)
  std::vector<uint32_t> scratch;
  uint64_t board_frames = 0, board_uploads = 0;
  double board_us_sum = 0, board_us_max = 0;
  // [3.6 D-SONAN, O-036] the round the clips are of, by the tracker's round key (karne.round_key while the battle ran): the trophy is the
  // winners mask the Ölüler Bahsi's judge closed that round with (trophy.h), never a guess of this device
  bool have_key = false;
  uint16_t round_key = 0;
  uint32_t tracker = 0;       // UiKarne::tracker the key belongs to (a new match forgets it)
  int logged_trophy = -1;     // the trophy mask the log last said (-1: nothing yet this board)
  // [3.6 D-SAHIP-CEVAP K9] who killed each seat in the round the board shows (UiKarne::death_killer, only while its round key is this board's):
  // -1 none / no player cause, the seat itself = its own bomb. `kill_mode`: 0 no death tile has a killer to show (nothing changes), 1 a second line
  // under the label (a tile >= kLineMinTile wide), 2 the killer in the red badge (a narrower tile). Both are set once per board frame.
  std::array<int8_t, kMaxPlayers> killer{{-1, -1, -1, -1, -1, -1, -1, -1}};
  int kill_mode = 0;
  std::string logged_killers;   // the "[sonan] killers [...]" line last said (the multi-station gate compares it)
};

constexpr float kLineMinTile = 110.0f;   // [3.6 D-SAHIP-CEVAP K9] a tile narrower than this has no room for the killer line: the badge carries it
constexpr float kLineH = 18.0f;          // the killer line's row under the label at scale 1

Glue& g() {
  static Glue x;
  return x;
}

// BLT2_SONAN=0 / off: the hard off (the only value that matters: the feature is on without the variable)
bool env_off(const char* name) {
  const char* v = std::getenv(name);
  return v != nullptr && (std::strcmp(v, "0") == 0 || std::strcmp(v, "off") == 0);
}

void ensure_init() {
  Glue& G = g();
  if (G.init) return;
  G.init = true;
  // [SONAN-35, ruling 161] on by default in every mode; the player's switch (Ayarlar "Son An", UiSettings::son_an) and, for
  // tests, BLT2_SONAN=0 / off (a hard off: nothing is allocated and nothing is recorded) turn it off
  G.on = !env_off("BLT2_SONAN");
  if (!G.on) return;
  const Knobs k = knobs_from_env();
  G.rec.configure(k);
  G.tile = k.tile;
  G.shown.fill(-1);
  G.scratch.assign(size_t(k.tile) * size_t(k.tile), 0u);
}

// the first time the switch is on and the layout takes the board: the budget line
void log_budget() {
  Glue& G = g();
  if (G.logged) return;
  G.logged = true;
  const Knobs& k = G.rec.knobs();
  const double per = double(k.cap()) * double(k.slot_bytes()) * kMiB;
  std::fprintf(stderr,
               "[sonan] on: tile %dx%d, %s, %.1f frames/s, %d frames per player (pre %d + post %d, alive %d incl. its last second); "
               "ring %.2f MiB per player, %.1f MiB for 8\n",
               k.tile, k.tile, to_string(k.fmt), k.fps(), k.cap(), k.pre(), k.post(), k.frames(k.alive_ms), per, per * 8);
}

// The atlas: 4 x 2 cells of tile x tile RGBA, one ImGui user texture (both hosts' renderer backends upload it: the
// SDL_Renderer path and the GL present path alike, as the background painting).
ImTextureData* atlas() {
  Glue& G = g();
  if (G.tex != nullptr) return G.tex;
  G.tex = IM_NEW(ImTextureData)();
  G.tex->Create(ImTextureFormat_RGBA32, 4 * G.tile, 2 * G.tile);
  std::memset(G.tex->GetPixels(), 0, size_t(G.tex->Width) * size_t(G.tex->Height) * 4);
  G.tex->UseColors = true;
  ImGui::RegisterUserTexture(G.tex);   // WantCreate: uploaded on the next RenderDrawData
  G.shown.fill(-1);
  return G.tex;
}

bool can_upload(const ImTextureData* t) {
  return t->Status == ImTextureStatus_OK || t->Status == ImTextureStatus_WantUpdates || t->Status == ImTextureStatus_WantCreate;
}

void board_closed(const char* why) {
  Glue& G = g();
  if (!G.showing) return;
  G.showing = false;
  G.hidden = false;
  G.narrow_layout = false;
  G.logged_trophy = -1;
  G.logged_killers.clear();
  std::fprintf(stderr, "[sonan] board closed (%s): %llu frames drawn, %llu tile uploads, decode+copy avg %.0f us max %.0f us per frame\n",
               why, (unsigned long long)G.board_frames, (unsigned long long)G.board_uploads,
               G.board_frames ? G.board_us_sum / double(G.board_frames) : 0.0, G.board_us_max);
  // memory only: the last shown frames leave the atlas too (the GPU copy is cleared with it)
  if (G.tex != nullptr && G.tex->Pixels != nullptr) {
    std::memset(G.tex->GetPixels(), 0, size_t(G.tex->Width) * size_t(G.tex->Height) * 4);
    if (G.tex->Status == ImTextureStatus_OK || G.tex->Status == ImTextureStatus_WantUpdates)
      ImTextureDataQueueUpload(G.tex, 0, 0, G.tex->Width, G.tex->Height);
  }
  G.shown.fill(-1);
}

// The tile's label. Colours for now (the game's fixed bomber colours by slot; a team battle paints a team in its
// lowest slot's colour). HOOK (NAME-SEAT): once the room's slot <-> name mapping is right, return
// overlay::seat_name(c, slot, false) here for humans (rooms and parties) and keep the colour as the dot.
std::string tile_label(const Ctx& c, int slot, bool cpu) {
  static const char* const tr[8] = {"Beyaz", "Siyah", "Kırmızı", "Mavi", "Yeşil", "Sarı", "Pembe", "Turkuaz"};
  static const char* const en[8] = {"White", "Black", "Red", "Blue", "Green", "Yellow", "Pink", "Aqua"};
  const int cs = overlay::colour_slot(c, slot) & 7;
  std::string s = c.lang == Lang::En ? en[cs] : tr[cs];
  if (cpu) s += " \xC2\xB7 CPU";
  return s;
}

// [3.6 D-SAHIP-CEVAP, owner 9 Dec] the NAME of a seat, the way the players list shows it (overlay::seat_name: a room member's name, the Party's
// "P1 · name", the single player's own name; a leaver's latched card name). A COM seat is "CPU n". NAME-SEAT: when the app cannot map the seat to
// a name (seat_name's generic "P<n>" outside a Party: no roster entry, no latched name) the colour word of the old label is returned instead and
// *fallback is set (the tile says so in its test line); only that tile falls back. `cpu`: the recorder's COM flag (the RAM is gone at board time).
std::string slot_name(const Ctx& c, int slot, bool cpu, bool* fallback) {
  if (fallback != nullptr) *fallback = false;
  const UiMatch& m = c.in.match;
  const bool named = (m.kind == MatchKind::Room || m.kind == MatchKind::Replay) && m.roster[size_t(slot)].present;
  const bool party_joined = m.kind == MatchKind::Party && c.in.party.slots[size_t(slot)].joined;
  if (cpu && !named && !party_joined) return "CPU " + std::to_string(slot + 1);
  const std::string n = overlay::seat_name(c, slot, false);
  if (m.kind != MatchKind::Party && n == "P" + std::to_string(slot + 1)) {
    if (fallback != nullptr) *fallback = true;
    return tile_label(c, slot, cpu);
  }
  return n;
}

// the small turn-back arrow of "Öldü ↺" (no shipped face has U+21BA): an open circle with an arrow head, in a box of `h` around `c`
void paint_turn_back(const Painter& p, ImVec2 c, float h, ImU32 col) {
  const float r = h * 0.34f, w = std::max(1.5f, h * 0.13f);
  std::vector<ImVec2> arc;
  for (int i = 0; i <= 12; ++i) {   // from the top, counter-clockwise, 285 degrees
    const float a = -1.5708f - float(i) * (4.974f / 12.0f);
    arc.push_back(ImVec2(c.x + r * std::cos(a), c.y + r * std::sin(a)));
  }
  p.polyline(arc, w, col, false);
  const ImVec2 e = arc.back();   // the arrow head at the end, along the tangent
  const float a_end = -1.5708f - 4.974f;
  const ImVec2 t(std::sin(a_end), -std::cos(a_end));   // the travel direction (counter-clockwise)
  const ImVec2 n(-t.y, t.x);
  const float hl = h * 0.30f;
  p.convex({ImVec2(e.x + t.x * hl, e.y + t.y * hl), ImVec2(e.x + n.x * hl * 0.7f, e.y + n.y * hl * 0.7f), ImVec2(e.x - n.x * hl * 0.7f, e.y - n.y * hl * 0.7f)}, col);
}

// the killer of a death clip, or -1: none to show (alive, no player cause, no data for this round)
int killer_of(const Glue& G, const ClipInfo& ci) {
  if (!ci.died || ci.slot < 0 || ci.slot >= kMaxPlayers) return -1;
  return G.killer[size_t(ci.slot)];
}

// the seat's recorded clip is a COM (a killer seat with no clip is taken as a human)
bool clip_cpu_of(const Glue& G, int slot) {
  for (int i = 0; i < G.rec.clips(); ++i)
    if (G.rec.clip(i).slot == slot) return G.rec.clip(i).cpu;
  return false;
}

// [3.6 D-SONAN, O-036] the small trophy in the top right corner of a winner's tile: a gold cup with two handles on a dark round chip (strokes
// and fills only: no art asset). `img` is the tile's picture rectangle; the chip sits inside it so a narrow board's tiles keep it in view.
// [3.6 D-KUCUK H-333] `badge`: the tile's "Öldü" / "Hayatta" badge: on a picture too narrow for both side by side (under ~90 pt) the chip drops
// below the badge instead of touching it
bool paint_trophy(const Painter& p, const Rect& img, const Rect& badge) {
  const float chip = std::clamp(img.w() * 0.24f, 18.0f, 36.0f);
  ImVec2 cc(img.x1 - 3.0f - chip * 0.5f, img.y0 + 3.0f + chip * 0.5f);
  const bool low = cc.x - chip * 0.5f < badge.x1 + 3.0f;
  if (low) cc.y = std::max(cc.y, badge.y1 + 3.0f + chip * 0.5f);
  const float u = chip * 0.62f / 24.0f;   // the cup is drawn in a 24-unit box
  const ImU32 gold = col::kAccent, edge = col::kInk;
  p.circle_filled(cc, chip * 0.5f, with_alpha(col::kInk, 0.88f));
  p.circle_stroke(cc, chip * 0.5f - 0.75f, 1.5f, gold);
  auto P = [&](float x, float y) { return ImVec2(cc.x + x * u, cc.y + (y - 0.75f) * u); };
  for (const float sx : {-1.0f, 1.0f}) {   // the handles: a ring behind the cup, edged
    p.circle_stroke(P(sx * 8.4f, -4.4f), 3.9f * u, 3.6f * u, edge);
    p.circle_stroke(P(sx * 8.4f, -4.4f), 3.9f * u, 1.7f * u, gold);
  }
  const std::vector<ImVec2> cup = {P(-7.2f, -9.5f), P(7.2f, -9.5f), P(6.3f, -1.0f), P(3.6f, 3.6f), P(-3.6f, 3.6f), P(-6.3f, -1.0f)};
  p.convex(cup, gold);
  p.polyline(cup, 1.5f * u, edge, true);
  p.rect_filled(Rect{P(-1.9f, 3.4f).x, P(-1.9f, 3.4f).y, P(1.9f, 7.8f).x, P(1.9f, 7.8f).y}, 0, gold);   // the stem
  const Rect base{P(-5.4f, 7.2f).x, P(-5.4f, 7.2f).y, P(5.4f, 10.4f).x, P(5.4f, 10.4f).y};
  p.rect_filled(base.expand(1.0f * u), 1.5f * u, edge);
  p.rect_filled(base, 1.0f * u, gold);
  p.line(P(-3.6f, -7.2f), P(-3.2f, -2.4f), 1.3f * u, with_alpha(col::kText, 0.55f));   // a gleam on the cup
  return low;
}

// the clip frame shown at UI time t (all clips start together when the board opens and loop on their own length)
int frame_at(const Glue& G, const ClipInfo& ci, double t) {
  if (ci.frames <= 0) return 0;
  const double el = std::max(0.0, t - G.t0);
  const long long f = (long long)(el * G.rec.knobs().fps());
  return int(f % ci.frames);
}

// [SONAN-35 R4, SONAN-DAR REV-1] is the clip's player one of this device's? A Party match: every joined seat. A room match that carries
// this device's Party (party_room.active): the seat of every local player (overlay::bahis_locals: the owner's seat, then the guests'
// roster seats; the roster index is the HUD seat the ring's slot is). Otherwise the one seat the RAM calls own.
bool is_own_clip(const Ctx& c, const ClipInfo& ci, int own_slot) {
  if (c.in.match.kind == MatchKind::Party) return c.in.party.slots[size_t(ci.slot)].joined;
  if (c.in.match.kind == MatchKind::Room && c.in.party_room.active) {
    for (const overlay::BahisLocal& l : overlay::bahis_locals(c))
      if (l.seat == ci.slot) return true;
  }
  return ci.slot == own_slot;
}

// `k`: the scale of the tile's own text (1 = the wide board's; a narrow board's small tiles use less, board_geom.h)
void draw_tile(Ctx& c, const Rect& img, int ci_index, double t, float k = 1.0f, uint8_t trophies = 0) {
  Glue& G = g();
  const Painter& p = c.p;
  const ClipInfo& ci = G.rec.clip(ci_index);
  const int idx = frame_at(G, ci, t);
  // this device's player gets the focus frame (every seat of a local Party: is_own_clip)
  const bool own = is_own_clip(c, ci, G.rec.own_slot());
  const int cs = overlay::colour_slot(c, ci.slot);
  // image
  p.rect_filled(img.expand(3), 10, col::kInk);
  if (G.tex != nullptr) {
    const float aw = float(G.tex->Width), ah = float(G.tex->Height);
    const float u0 = float((ci_index % 4) * G.tile) / aw, v0 = float((ci_index / 4) * G.tile) / ah;
    ImTextureRef r;
    r._TexData = G.tex;
    p.image(r, img, ImVec2(u0, v0), ImVec2(u0 + float(G.tile) / aw, v0 + float(G.tile) / ah));
  }
  const bool dead_now = ci.died && idx >= ci.death_at;
  if (dead_now) p.rect_filled(img, 0, rgba(229, 72, 77, 46));   // the second after the death: a red tint
  // frame: this device's player gets the focus ring, the others a thin ring in their colour
  if (own) p.rect_stroke(img.expand(5), 12, 3.5f, col::kFocus);
  else p.rect_stroke(img.expand(3), 10, 2, with_alpha(player_border(cs), 0.85f));
  // badge: "Öldü" on a death clip (a bright red from the death frame on), "Hayatta" on a survivor's clip
  Rect badge_r = Rect::xywh(img.x0 + 6, img.y0 + 6, 0, 0);
  std::string badge_text;   // the test line's copy of what the badge says
  {
    const char* b = ci.died ? c.T("Öldü", "Out") : c.T("Hayatta", "Alive");
    const float bs = 12 * k;
    std::string btxt = b;
    bool turn_back = false;   // [3.6 D-SAHIP-CEVAP K9] a tile too narrow for the killer line: "Öldü ← <ad>", a self-kill "Öldü ↺", else just "Öldü"
    const int kl = killer_of(G, ci);
    if (G.kill_mode == 2 && kl >= 0) {
      const float room = img.w() - 12 - 14 * k;   // the badge may use the picture's width less its margins
      if (kl == ci.slot) {
        turn_back = p.measure(Face::Black, bs, btxt + " ").x + bs <= room;
      } else {
        const std::string head = btxt + " \xE2\x86\x90 ";   // "Öldü ← "
        const float left = room - p.measure(Face::Black, bs, head).x;
        if (left >= 3 * bs) btxt = head + p.fit(slot_name(c, kl, clip_cpu_of(G, kl), nullptr), Face::Black, bs, left);
      }
    }
    const float tail = turn_back ? p.measure(Face::Black, bs, " ").x + bs : 0.0f;
    const float bw = p.measure(Face::Black, bs, btxt).x + tail + 14 * k;
    const Rect br = Rect::xywh(img.x0 + 6, img.y0 + 6, bw, 20 * k);
    badge_r = br;
    p.rect_filled(br, 10, ci.died ? (dead_now ? rgba(150, 30, 40, 240) : rgba(64, 20, 30, 235)) : rgba(20, 53, 42, 235));
    const ImU32 bcol = ci.died ? (dead_now ? col::kText : col::kRedText) : col::kGreen;
    if (turn_back) {
      const float tw = p.measure(Face::Black, bs, btxt).x;
      p.text(ImVec2(br.x0 + 7 * k, br.cy()), Align::LeftCenter, Face::Black, bs, bcol, btxt);
      paint_turn_back(p, ImVec2(br.x0 + 7 * k + tw + p.measure(Face::Black, bs, " ").x + bs * 0.5f, br.cy()), bs, bcol);
    } else {
      p.text(ImVec2(br.cx(), br.cy()), Align::CenterCenter, Face::Black, bs, bcol, btxt);
    }
    badge_text = btxt + (turn_back ? " \xE2\x86\xBA" : "");
  }
  // the loop's progress along the bottom edge; a death clip marks the death
  const Rect bar = Rect::xywh(img.x0 + 6, img.y1 - 9, img.w() - 12, 4);
  p.rect_filled(bar, 2, with_alpha(col::kInk, 0.7f));
  const float prog = ci.frames > 1 ? float(idx) / float(ci.frames - 1) : 0.0f;
  p.rect_filled(Rect::xywh(bar.x0, bar.y0, bar.w() * prog, bar.h()), 2, with_alpha(col::kSoft, 0.9f));
  if (ci.died && ci.frames > 1) {
    const float dx = bar.x0 + bar.w() * float(ci.death_at) / float(ci.frames - 1);
    p.rect_filled(Rect::xywh(dx - 1.5f, bar.y0 - 3, 3, bar.h() + 6), 1, col::kRedText);
  }
  if (!ci.died && ci.end_at >= 0 && ci.frames > 1) {   // [SONAN-35] a survivor's clip marks the round-ending frame (the 1 s after it follows)
    const float ex = bar.x0 + bar.w() * float(ci.end_at) / float(ci.frames - 1);
    p.rect_filled(Rect::xywh(ex - 1.5f, bar.y0 - 3, 3, bar.h() + 6), 1, col::kGreen);
  }
  // label under the image: colour dot, colour (name hook), the OK mark of the round-end screen
  const float ly = img.y1 + 16 * k;
  const float dot = 7 * k, lab_x = 22 * k;
  p.circle_filled(ImVec2(img.x0 + 8, ly), dot, player_col(cs));
  p.circle_stroke(ImVec2(img.x0 + 8, ly), dot, 1.5f, cs == 1 ? rgb(135, 144, 181) : col::kInk);
  const OkMark mk = overlay::ok_mark(c, ci.slot);
  const float right = mk != OkMark::None ? 24.0f * k : 0.0f;
  // [3.6 D-SAHIP-CEVAP] every tile is told by the seat's NAME (the colour stays as the dot): a room member's name, the Party's "P1 · name", the
  // single player's own name, "CPU n" for a COM; a seat the app cannot map to a name keeps the colour word, that tile only (slot_name).
  // [3.6 D-SONAN, O-017] this device's own tile keeps its name in a pill in the focus colour
  bool name_fallback = false;
  const std::string name = slot_name(c, ci.slot, ci.cpu, &name_fallback);
  const float room = img.w() - lab_x - right;
  if (own && !name_fallback) {
    const std::string fitted = p.fit(name, Face::Black, 14 * k, std::max(16.0f, room - 12 * k));
    const float tw = p.measure(Face::Black, 14 * k, fitted).x;
    const Rect pill = Rect::xywh(img.x0 + lab_x - 5 * k, ly - 11 * k, std::min(room + 5 * k, tw + 12 * k), 22 * k);
    p.rect_filled(pill, 11 * k, with_alpha(col::kFocus, 0.20f));
    p.rect_stroke(pill, 11 * k, 1.5f, with_alpha(col::kFocus, 0.9f));
    p.text(ImVec2(pill.x0 + 6 * k, ly), Align::LeftCenter, Face::Black, 14 * k, col::kFocus, fitted);
  } else {
    p.text(ImVec2(img.x0 + lab_x, ly), Align::LeftCenter, Face::Black, 14 * k, own ? col::kFocus : col::kText, p.fit(name, Face::Black, 14 * k, room));
  }
  // [3.6 D-SAHIP-CEVAP K9] the killer, on a death tile wide enough: a second line under the label, the killer's colour dot then "Vuran: <ad>"
  // ("By <name>"); a self-kill says "Kendi bombası" ("Own bomb"); none when no player killed it (time out, a falling block)
  std::string killer_txt;   // the test line's copy
  const int kl = killer_of(G, ci);
  if (G.kill_mode == 1 && kl >= 0) {
    const float ly2 = ly + kLineH * k;
    const float ks = 12 * k;
    if (kl == ci.slot) {
      killer_txt = c.T("Kendi bombası", "Own bomb");
      p.text(ImVec2(img.x0 + lab_x, ly2), Align::LeftCenter, Face::Bold, ks, col::kRedText, p.fit(killer_txt, Face::Bold, ks, img.w() - lab_x - 4));
    } else {
      const std::string who = slot_name(c, kl, clip_cpu_of(G, kl), nullptr);
      const std::string pre = c.T("Vuran: ", "By ");
      const float left = img.w() - lab_x - 4 - p.measure(Face::Bold, ks, pre).x;
      const std::string nm = p.fit(who, Face::Bold, ks, std::max(12.0f, left));
      killer_txt = pre + nm;
      const int kcs = overlay::colour_slot(c, kl);
      p.circle_filled(ImVec2(img.x0 + 8, ly2), 5 * k, player_col(kcs));
      p.circle_stroke(ImVec2(img.x0 + 8, ly2), 5 * k, 1.2f, kcs == 1 ? rgb(135, 144, 181) : col::kInk);
      p.text(ImVec2(img.x0 + lab_x, ly2), Align::LeftCenter, Face::Bold, ks, col::kRedText, killer_txt);
    }
  }
  if (mk != OkMark::None) overlay::paint_ok_mark(c, ImVec2(img.x1 - 9, ly), mk, 16 * k);
  // [3.6 D-SONAN, O-036] the round's winner(s): a trophy in the picture's top right corner (none on a draw or a round with no winner)
  const bool trophy = trophy_for(trophies, ci.slot);
  if (trophy) {
    const bool low = paint_trophy(p, img, badge_r);
    if (!state().prewarm) BLT2_TEST_TEXT("sonan_trophy:" + std::to_string(ci.slot) + ":low=" + (low ? "1" : "0"));   // [3.6 D-KUCUK H-333] under the badge (a narrow tile)
  }
  if (!state().prewarm) {
    // "sonan_tile:<seat>:own=<0|1>:trophy=<0|1>:label=<name>[:fallback=1][:killer=<line or badge text>]" (the label is the seat's NAME; fallback=1: the colour word)
    std::string line = "sonan_tile:" + std::to_string(ci.slot) + ":own=" + (own ? "1" : "0") + ":trophy=" + (trophy ? "1" : "0") + ":label=" + name;
    if (name_fallback) line += ":fallback=1";
    if (!killer_txt.empty()) line += ":killer=" + killer_txt;
    else if (G.kill_mode == 2 && ci.died) line += ":badge=" + badge_text;
    BLT2_TEST_TEXT(line);
  }
}

// the clip frames due at time t into the atlas (only cells whose frame changed)
void upload_due(double t) {
  Glue& G = g();
  ImTextureData* tex = atlas();
  if (!can_upload(tex)) return;
  const auto t0 = std::chrono::steady_clock::now();
  const int T = G.tile;
  for (int i = 0; i < G.rec.clips() && i < kMaxPlayers; ++i) {
    const int idx = frame_at(G, G.rec.clip(i), t);
    if (idx == G.shown[size_t(i)]) continue;
    G.rec.decode(i, idx, G.scratch.data());
    const int cx = (i % 4) * T, cy = (i / 4) * T;
    for (int y = 0; y < T; ++y) {
      std::memcpy(tex->GetPixelsAt(cx, cy + y), G.scratch.data() + size_t(y) * size_t(T), size_t(T) * 4);
    }
    if (tex->Status != ImTextureStatus_WantCreate) ImTextureDataQueueUpload(tex, cx, cy, T, T);
    G.shown[size_t(i)] = idx;
    ++G.board_uploads;
  }
  const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
  ++G.board_frames;
  G.board_us_sum += us;
  G.board_us_max = std::max(G.board_us_max, us);
}

}  // namespace

bool enabled() {
  ensure_init();
  return g().on;
}

void feed(const uint32_t* top, const uint32_t* bottom, uint64_t ds_frame) {
  Glue& G = g();
  if (!G.init) ensure_init();
  if (!G.on) return;
  G.top = top;
  G.bottom = bottom;
  G.ds_frame = ds_frame;
  G.fed = top != nullptr && bottom != nullptr;
}

// the switch in Ayarlar: [3.5 SONAN-DAR] the layout no longer matters (a narrow window has its own board, board_geom.h), so every
// platform and every window records, and a resize or a rotation in a round cannot lose clips
static bool active_for(const UiFrameInput& in) { return g().on && in.settings.son_an; }

void frame(const UiFrameInput& in, bool prewarm) {
  Glue& G = g();
  if (!G.init) ensure_init();
  if (!prewarm) G.shield = InputShield{};   // [REV-DAR-A] drawn again this frame, or gone
  if (!G.on) return;
  const uint32_t* top = G.fed ? G.top : nullptr;
  const uint32_t* bottom = G.fed ? G.bottom : nullptr;
  G.fed = false;
  G.top = G.bottom = nullptr;
  if (prewarm) return;
  const bool in_match = (in.state == AppState::Match || in.state == AppState::MatchMenu) && in.match.kind != MatchKind::Replay;
  const bool round_end = in.match.ok_wait.active;
  if (!active_for(in)) {   // the switch is off: nothing recorded, nothing kept, no board
    if (G.showing) board_closed("Son An is off");
    if (G.rec.has_clips() || G.rec.stats().bytes != 0) {
      std::fprintf(stderr, "[sonan] off: clips deleted (%.1f MiB freed)\n", double(G.rec.stats().bytes) * kMiB);
      G.rec.reset();
    }
    return;
  }
  log_budget();
  if (G.showing && (!round_end || !in_match)) board_closed(in_match ? "the round-end screen went" : "the match ended");
  // [3.6 D-SAHIP-CEVAP DAR-2] the hide / show key or button (the host took it: the game never saw it): the narrow board, the only one that covers the picture
  if (in.input.sonan_hide_shortcut && G.showing && G.narrow_layout) {
    G.hidden = !G.hidden;
    std::fprintf(stderr, "[sonan] narrow board %s (key)\n", G.hidden ? "put away" : "brought back");
  }
  const bool had = G.rec.has_clips();
  const int rounds = G.rec.stats().rounds;
  const double bytes = double(G.rec.stats().bytes) * kMiB;
  G.rec.observe(top, bottom, G.ds_frame, in.match.ram, round_end, in_match, in.timing.time_s);
  // [3.6 D-SONAN, O-036] which round these clips are of: the tracker's open round while the battle runs. A new recorded round or a new
  // tracker (a new match) forgets the old key; the trophy is looked up under this key when the board shows (trophy.h)
  if (G.tracker != in.match.karne.tracker || G.rec.stats().rounds != rounds) G.have_key = false;
  G.tracker = in.match.karne.tracker;
  if (in_match && in.match.ram.valid && in.match.karne.round_open) {
    G.have_key = true;
    G.round_key = in.match.karne.round_key;
  }
  if (!had && G.rec.has_clips()) std::fprintf(stderr, "[sonan] %s\n", G.rec.summary().c_str());
  if (G.rec.stats().rounds != rounds) {
    std::fprintf(stderr, "[sonan] battle view: round %d recording (%s%.1f MiB freed)\n", G.rec.stats().rounds,
                 had ? "the last round's clips deleted, " : "", bytes);
  } else if ((had && !G.rec.has_clips()) || (bytes > 0 && G.rec.stats().bytes == 0)) {
    std::fprintf(stderr, "[sonan] clips deleted (%s; %.1f MiB freed)\n", in_match ? "10 s after the round-end screen" : "the match ended",
                 bytes);
  }
}

bool board_due(const Ctx& c, const overlay::Layout& L) {
  (void)L;   // [3.5 SONAN-DAR] any layout: a wide one has the panels, a narrow one the panel over the picture
  const Glue& G = g();
  if (!active_for(c.in)) return false;
  // [SONAN2 K4] ui::prewarm draws the board once (no clips, no atlas, no state) so its text sizes are baked early
  // [SONAN-35 RV-1] only the one frame that asks for it: the other prewarm frames keep the in-match players panel warm
  if (state().prewarm) return state().prewarm_board && c.in.match.ok_wait.active && c.in.match.kind != MatchKind::Replay;
  return c.in.match.ok_wait.active && c.in.match.kind != MatchKind::Replay && G.rec.has_clips();
}

InputShield input_shield() { return g().shield; }

// the narrow board's panel, in design points (board_geom.h: narrow_board_area); too small to draw anything in: the board draws nothing
// and covers nothing (the strip, the tags and the notice cards stay as they were)
static Rect narrow_area(const Ctx& c, const overlay::Layout& L) {
  const BoardRect ds{L.ds.x0, L.ds.y0, L.ds.x1, L.ds.y1};
  const bool port = c.f.mobile_small() && c.f.portrait();
  BoardRect r = narrow_board_area(port, L.strip.y1, L.touch.h() > 0 ? L.touch.y0 : 0.0f, ds, c.f.w, c.f.h);
  if (!c.f.mobile_small()) r = clear_of_strips(r, L.left.x1, L.right.x0);   // a desktop window's strips may lie over the picture's edges
  return Rect{r.x0, r.y0, r.x1, r.y1};
}
static bool area_usable(const Rect& A) { return A.w() >= 60 && A.h() >= 60; }

bool covers_picture(const Ctx& c, const overlay::Layout& L) { return !L.wide && board_due(c, L) && !g().hidden && area_usable(narrow_area(c, L)); }

// the notice cards (countdown / reminder / toasts) of a narrow layout go to the free band right of the picture when there is one
// (overlay/toast.cpp draw_toast: a band of >= 150 points, a card of >= 130); otherwise over the picture's top edge, where the board
// is, so the board carries them itself
static bool toast_band(const Ctx& c, const overlay::Layout& L) {
  const float band = c.f.portrait() ? 0.0f : c.f.w - L.ds.x1;
  return band >= 150 && std::min(band - 16, 300.0f) >= 130;
}
bool carries_toasts(const Ctx& c, const overlay::Layout& L) { return covers_picture(c, L) && !toast_band(c, L); }

namespace {

// the legend (existing strings, both boards)
const char* legend_text(const Ctx& c) {
  return c.T("Ölen oyuncu: ölümünden 7 sn önce ve 1 sn sonrası. Hayatta kalan: son 8 sn. Çerçeveli kare senin.",
             "Out: 7 s before the death and 1 s after. Alive: the last 8 s. The framed tile is yours.");
}

// [3.6 D-SAHIP-CEVAP DAR-2] what the hide / show key is on this device now, for the small chip beside the corner button: the pad's button when a pad plays
// (the PS4's chip {R3}), the key on a keyboard or a mouse, nothing for a finger or when the player bound it away
std::string hide_hint(const Ctx& c) {
  const InputDevice dev = c.in.input.last_device;
  if (dev == InputDevice::Touch) return {};
  const bool ps4 = is_ps4(c.in.platform);
  if (ps4 || c.in.platform.is_switch || dev == InputDevice::Pad) {
    const std::string& b = c.in.input.sonan_hide_pad;
    if (b.empty()) return {};
    return (ps4 || ps_pad(c.in)) && (b == "R3" || b == "L3") ? "{" + b + "}" : b;   // [3.7 Y-MOBIL] H-407: a PlayStation pad elsewhere too
  }
  return c.in.input.sonan_hide_key;
}

// the chip, its right edge at `x1`, centred on `cy`; returns its width (0: none drawn). Test line "sonan_hide_hint:<text>".
float paint_hide_hint(const Ctx& c, float x1, float cy, float max_w) {
  const std::string hint = hide_hint(c);
  if (hint.empty()) return 0.0f;
  const Painter& p = c.p;
  const float w = std::min(max_w, std::max(22.0f, hint_width(p, Face::Bold, 13, hint, max_w) + 14.0f));
  if (w < 22.0f) return 0.0f;
  const Rect hr = Rect::xywh(x1 - w, cy - 11, w, 22);
  p.rect_filled(hr, 6, rgba(11, 16, 48, 200));
  p.rect_stroke(hr, 6, 1.2f, col::kPanelBorder);
  paint_hint_centered(p, hr.center(), Face::Bold, 13, col::kSoft, hint, w - 8);
  if (!state().prewarm) BLT2_TEST_TEXT("sonan_hide_hint:" + hint);
  return w;
}

// the corner button: puts the board away (the picture shows, the game's own round-end screen) and brings it back. Icons only (no
// new words); a 48-point touch target; a pad or the keyboard play the game (A / the OK key) as always, the board needs nothing from them.
void corner_button(Ctx& c, const Rect& r, bool hidden) {
  const Painter& p = c.p;
  const Hit h = hit(c, r, hidden ? "sonan_show" : "sonan_hide");
  p.rect_filled(r, 24, (h.hovered || h.focused) ? col::kRowHover : rgba(17, 26, 62, 225));
  p.rect_stroke(r, 24, 2, col::kPanelBorder);
  paint_icon(p, ImVec2(r.cx(), r.cy()), hidden ? Icon::Eye : Icon::Close, 20, col::kText);
  if (h.focused) screens::focus_ring_mobile(c, r, 24);
  if (h.clicked) {
    g().hidden = !hidden;
    std::fprintf(stderr, "[sonan] narrow board %s\n", hidden ? "brought back" : "put away");
  }
}

// [REV-DAR-A] hands a design-point rectangle to the host's input routing (pixels as drawn, with the keyboard lift)
void shield_add(const Ctx& c, const Rect& r) {
  InputShield& S = g().shield;
  if (S.n >= 2) return;
  const ImVec2 a = c.p.px(r.x0, r.y0), b = c.p.px(r.x1, r.y1);
  S.r[S.n][0] = int(std::floor(a.x));
  S.r[S.n][1] = int(std::floor(a.y));
  S.r[S.n][2] = int(std::ceil(b.x));
  S.r[S.n][3] = int(std::ceil(b.y));
  ++S.n;
}

void draw_board_narrow(Ctx& c, const overlay::Layout& L, bool warm, double t, uint8_t trophies) {
  Glue& G = g();
  const Painter& p = c.p;
  const Rect A = narrow_area(c, L);
  if (!area_usable(A)) return;
  // the FPS badge and the late-fill icon of a window without a strip sit in this corner (fps.cpp, net_late.cpp)
  float corner_res = 0;
  if (!c.f.mobile_small() && A.x1 > c.f.w - 110.0f && A.y0 < 40.0f) {
    if (c.in.settings.fps_counter_on) corner_res += 92.0f;
    if (c.in.match.net_late && c.in.match.kind == MatchKind::Room) corner_res += 36.0f;
  }
  const Rect btn = Rect::xywh(A.x1 - 8 - corner_res - screens::kMinTouch, A.y0 + 4, screens::kMinTouch, screens::kMinTouch);
  if (G.hidden && !warm) {   // put away: the picture shows, the one button (bottom right, clear of the notice card at the top) brings the board back
    const Rect eye = Rect::xywh(A.x1 - 8 - screens::kMinTouch, A.y1 - 8 - screens::kMinTouch, screens::kMinTouch, screens::kMinTouch);
    corner_button(c, eye, true);
    paint_hide_hint(c, eye.x0 - 6, eye.cy(), 80.0f);
    shield_add(c, eye);   // only the button is taken from the game
    return;
  }
  if (!warm) shield_add(c, A);   // the whole panel belongs to the UI: no stylus tap or dead finger starts on it
  p.rect_filled(A, 22, col::kBg);   // opaque: the DS picture lies under the board
  panel(c, A);
  constexpr float kHead = 56;
  const float chip_w = warm ? 0.0f : paint_hide_hint(c, btn.x0 - 6, btn.cy(), std::min(80.0f, std::max(0.0f, btn.x0 - A.x0 - 120.0f)));
  p.text(ImVec2(A.x0 + 18, A.y0 + 4 + screens::kMinTouch * 0.5f), Align::LeftCenter, Face::Display, 20, col::kText,
         p.fit(c.T("Son An", "Last Moment"), Face::Display, 20, btn.x0 - A.x0 - 28 - (chip_w > 0 ? chip_w + 6 : 0.0f)));
  if (!warm) corner_button(c, btn, false);
  const int n = G.rec.clips();
  const float inner_w = A.w() - 2 * kPad;
  const float legend_h = p.block_height(legend_text(c), Face::Bold, 12, inner_w - 6, 16);
  const bool toasts_here = !toast_band(c, L);   // else draw_toast puts them in the band beside the picture
  const float extra = toasts_here ? overlay::side_toasts(c, ImVec2(0, 0), inner_w, false) : 0.0f;
  BoardGrid gr = narrow_grid(A.w(), A.h(), std::max(n, 1), kHead, legend_h + 8, extra > 0 ? extra + 8 : 0.0f, G.kill_mode == 1 ? kLineH : 0.0f);
  if (G.kill_mode == 1 && gr.tile < kLineMinTile) {   // [3.6 D-SAHIP-CEVAP K9] too small for the killer line: the grid as it was, the badge carries the killer
    G.kill_mode = 2;
    gr = narrow_grid(A.w(), A.h(), std::max(n, 1), kHead, legend_h + 8, extra > 0 ? extra + 8 : 0.0f);
  }
  const float y0 = A.y0 + kHead;
  for (int i = 0; i < n; ++i) {
    float x = 0, y = 0;
    grid_tile_origin(gr, A.cx(), y0, i, &x, &y);
    draw_tile(c, Rect::xywh(x, y, gr.tile, gr.tile), i, t, gr.k, trophies);
  }
  float fy = y0 + grid_height(gr) + 8;
  if (gr.legend) {
    p.text_block(ImVec2(A.x0 + kPad + 3, fy), legend_text(c), Face::Bold, 12, col::kSoft, inner_w - 6, false, 16);
    fy += legend_h + 8;
  }
  if (extra > 0) overlay::side_toasts(c, ImVec2(A.x0 + kPad, fy), inner_w, true);
}

// the wide board: both side panels. A title row, the tiles under it (slot order: the first half left, the rest right), then the
// legend (left) and the countdown / reminder card and the notices (right) under the tiles
void draw_board_wide(Ctx& c, const overlay::Layout& L, double t, uint8_t trophies) {
  Glue& G = g();
  const Painter& p = c.p;
  panel(c, L.left);
  panel(c, L.right);
  constexpr float kHead = 52, kFoot = 150, kGap = 14, kLabel = 34;
  const float fps_w = c.in.settings.fps_counter_on ? 92.0f : 0.0f;   // the FPS badge sits in the right panel's corner
  p.text(ImVec2(L.left.x0 + 18, L.left.y0 + 26), Align::LeftCenter, Face::Display, 21, col::kText, c.T("Son An", "Last Moment"));
  p.text(ImVec2(L.right.x0 + 18, L.right.y0 + 26), Align::LeftCenter, Face::Display, 21, col::kText,
         p.fit(c.T("Tur bitti", "Round over"), Face::Display, 21, L.right.w() - 36 - fps_w));
  const int n = G.rec.clips();
  const int nl = (n + 1) / 2;
  const int per_side = std::max(1, nl);
  const int cols = per_side >= 3 ? 2 : 1;
  const int rows = (per_side + cols - 1) / cols;
  const float W = L.left.w() - 36, H = L.left.h() - kHead - kFoot;
  auto tile_for = [&](float label) {
    return std::max(48.0f, std::min({(W - float(cols - 1) * kGap) / float(cols), (H - float(rows) * label - float(rows - 1) * kGap) / float(rows), 300.0f}));
  };
  float label = kLabel;
  float s = tile_for(label);
  if (G.kill_mode == 1) {   // [3.6 D-SAHIP-CEVAP K9] the killer line costs a row under every tile; tiles that would get too small take the badge form instead
    label = kLabel + kLineH;
    s = tile_for(label);
    if (s < kLineMinTile) {
      G.kill_mode = 2;
      label = kLabel;
      s = tile_for(label);
    }
  }
  const float gw = float(cols) * s + float(cols - 1) * kGap;
  const float y0 = L.left.y0 + kHead + 4;
  const float grid_bottom = y0 + float(rows) * (s + label) + float(rows - 1) * kGap;
  auto column = [&](const Rect& R, int first, int count) {
    const float x0 = R.cx() - gw * 0.5f;
    for (int k = 0; k < count; ++k) {
      const int cx = k % cols, cy = k / cols;
      draw_tile(c, Rect::xywh(x0 + float(cx) * (s + kGap), y0 + float(cy) * (s + label + kGap), s, s), first + k, t, 1.0f, trophies);
    }
  };
  column(L.left, 0, nl);
  column(L.right, nl, n - nl);
  const float fy = grid_bottom + 12;
  p.text_block(ImVec2(L.left.x0 + 18, fy), legend_text(c), Face::Bold, 13, col::kSoft, L.left.w() - 36, false, 18);
  overlay::side_toasts(c, ImVec2(L.right.x0 + 12, fy), L.right.w() - 24, true);
  // [3.5 UI-KUCUK] REV-OLM-A: "Kim kimi?" stays reachable in the break (the board took the room panel, where the chip normally sits): at the
  // foot of the left panel, under the legend (kFoot leaves that room), never over a tile, the countdown card or the clips
  overlay::draw_matris_chip(c, Rect{L.left.x0 + 16, L.left.y1 - 16 - 34, L.left.x1 - 16, L.left.y1 - 16});
}

}  // namespace

void shield_ui(const Ctx& c, const Rect& r) {   // [3.7 Y-MOBIL]
  if (!state().prewarm) shield_add(c, r);
}

void draw_board(Ctx& c, const overlay::Layout& L) {
  Glue& G = g();
  const Painter& p = c.p;
  const double t = c.time();
  const bool warm = state().prewarm;   // [SONAN2 K4] a size-warming pass: text only, nothing created or logged
  if (warm) {
    const char* const sample[] = {"Öldü", "Hayatta", "Out", "Alive"};
    for (const char* b : sample) (void)p.measure(Face::Black, 12, b);
    for (const char* b : {"Vuran: ", "By ", "Kendi bombası", "Own bomb", " \xE2\x86\x90 "}) (void)p.measure(Face::Bold, 12, b);   // [3.6 D-SAHIP-CEVAP K9]
    (void)p.fit(tile_label(c, 0, true), Face::Black, 14, 100.0f);
    (void)p.fit(tile_label(c, 3, false), Face::Black, 14, 100.0f);
  }
  if (!G.showing && !warm) {
    G.showing = true;
    G.hidden = false;
    G.t0 = t;
    G.shown.fill(-1);
    G.board_frames = G.board_uploads = 0;
    G.board_us_sum = G.board_us_max = 0;
    std::string own;   // the tiles that get this device's frame (REV-1: every local seat of a Party)
    for (int i = 0; i < G.rec.clips(); ++i)
      if (is_own_clip(c, G.rec.clip(i), G.rec.own_slot())) own += (own.empty() ? "" : ",") + std::to_string(G.rec.clip(i).slot);
    std::fprintf(stderr, "[sonan] board shown: %d clips (%s, %.0fx%.0f pt, framed seats [%s])\n", G.rec.clips(), L.wide ? "wide" : "narrow",
                 double(c.f.w), double(c.f.h), own.c_str());
  }
  if (!warm) G.narrow_layout = !L.wide;   // [3.6 D-SAHIP-CEVAP DAR-2]
  if (!warm && !(G.hidden && !L.wide)) upload_due(t);   // a board put away decodes nothing
  const uint8_t trophies = warm ? uint8_t(0) : trophy_winners(c.in.match.karne, G.have_key, G.round_key);
  if (!warm && G.logged_trophy != int(trophies)) {   // the log (the multi-station gate compares it) says it at the first frame and whenever it moves
    G.logged_trophy = int(trophies);
    std::string seats;
    for (int s = 0; s < kMaxPlayers; ++s)
      if (trophy_for(trophies, s)) seats += (seats.empty() ? "" : ",") + std::to_string(s);
    std::fprintf(stderr, "[sonan] trophy seats [%s] (round key %u%s, mask 0x%02X)\n", seats.c_str(), unsigned(G.round_key), G.have_key ? "" : " unknown",
                 unsigned(trophies));
  }
  // [3.6 D-SAHIP-CEVAP K9] the killers of THIS round (the tracker's death_killer, equal on every station), only under the round key the clips are of
  G.killer.fill(-1);
  G.kill_mode = 0;
  if (!warm && G.have_key && c.in.match.karne.round_key == G.round_key) {
    G.killer = c.in.match.karne.death_killer;
    for (int i = 0; i < G.rec.clips(); ++i)
      if (killer_of(G, G.rec.clip(i)) >= 0) G.kill_mode = 1;   // the layout below may make it 2
  }
  if (!warm) {
    std::string kl;
    for (int i = 0; i < G.rec.clips(); ++i) {
      const ClipInfo& ci = G.rec.clip(i);
      if (!ci.died) continue;
      const int who = killer_of(G, ci);
      kl += (kl.empty() ? "" : ",") + std::to_string(ci.slot) + "<-" + (who < 0 ? std::string("-") : std::to_string(who));
    }
    if (kl != G.logged_killers) {   // the log (the multi-station gate compares it) says it at the first frame and whenever it moves
      G.logged_killers = kl;
      std::fprintf(stderr, "[sonan] killers [%s] (round key %u%s)\n", kl.c_str(), unsigned(G.round_key), G.have_key ? "" : " unknown");
    }
  }
  if (L.wide) draw_board_wide(c, L, t, trophies);
  else draw_board_narrow(c, L, warm, t, trophies);
}

void release() {
  Glue& G = g();
  if (G.tex != nullptr) {
    ImGui::UnregisterUserTexture(G.tex);
    G.tex->DestroyPixels();
    IM_DELETE(G.tex);
    G.tex = nullptr;
  }
  G.rec.reset();
  G.showing = false;
}

}  // namespace sonan
}  // namespace blt2::ui
