// app20/ui/overlay/karne.cpp -- the "Oyun Karnesi" (v3.1 KARNE, PLAN 8.1 rulings 101-102): the per-game report card.
// Shown in the left side panel on the game's "The Result" screen (UiKarne::show), in place of the players list; a small
// pill at the bottom switches back to the players and forth. Reset by the session when the next game starts (UiKarne::game).
// The numbers are tallied by session/karne_ram.* from the emulated RAM (read only); this file only draws them.
// Names: the seat's name is LATCHED while the game runs (NS-6 of docs/V31_W1_NAMESEAT.md): the lobby drops a player who
// left (the K1 statue) about 25 s later, and then the roster no longer names the seat; the card keeps the name it saw.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "ui/karne_rows.h"
#include "ui/stats_result.h"   // [3.7 W-LIDER]
#include "ui/overlay/overlay.h"
#include "ui/screens/common.h"   // [3.7 Y-MOBIL] scroll_area (the narrow card's rows)
#include "ui/screens/mobile.h"   // [3.7 Y-MOBIL] kMinTouch
#include "ui/sonan/board_geom.h"   // [3.7 Y-MOBIL] the narrow layouts' panel area
#include "ui/sonan/sonan.h"        // [3.7 Y-MOBIL] shield_ui
#include "ui/widgets.h"

namespace blt2::ui::overlay {

namespace {

std::string fallback_name(int seat) {
  char b[16];
  std::snprintf(b, sizeof b, "P%d", seat + 1);
  return b;
}

const char* row_title(const Ctx& c, KarneRowKind k) {
  switch (k) {
    case KarneRowKind::Collector: return c.T("Eşya toplayıcı", "Collector");
    case KarneRowKind::Streak: return c.T("Seri katil", "Kill streak");
    case KarneRowKind::Kills: return c.T("En çok öldüren", "Most kills");
    case KarneRowKind::KickCombo: return c.T("Tekme kombosu", "Kick combo");
    case KarneRowKind::ThrowCombo: return c.T("Fırlatma kombosu", "Throw combo");
    case KarneRowKind::ComboMaster: return c.T("Kombo ustası", "Combo master");
    case KarneRowKind::MostWalked: return c.T("En çok yürüyen", "Most walked");
    case KarneRowKind::LeastWalked: return c.T("En az yürüyen", "Least walked");
    case KarneRowKind::KeyCarrier: return c.T("Anahtar taşıyıcı", "Key carrier");
    case KarneRowKind::KeyGoal: return c.T("Hedefe ulaşan", "Goal reacher");
    case KarneRowKind::KeyThief: return c.T("Anahtar hırsızı", "Key thief");
    case KarneRowKind::KeyExpert: return c.T("Uzman hırsız", "Expert thief");   // [ANAHTAR-KARNE, ruling 206]
    case KarneRowKind::Nemesis: return c.T("Baş belası", "Nemesis");   // [CILA-UI, ruling 161]
    case KarneRowKind::DeadClub: return c.T("Ölüler kulübü", "Dead club");   // [CILA-UI, ruling 161]
    case KarneRowKind::Kumarbaz: return c.T("Kumarbaz", "Gambler");   // [CILA-UI, ruling 161] was "Kâhin"
    // [KARNE-2] the seven titles of the old draft (owner 22 Nov); the English names are proposals
    case KarneRowKind::SelfEnemy: return c.T("Kendi kendinin düşmanı", "Own worst enemy");
    case KarneRowKind::Survivor: return c.T("Hayatta kalma uzmanı", "Survival expert");
    case KarneRowKind::BombFactory: return c.T("Bomba fabrikası", "Bomb factory");
    case KarneRowKind::TargetBoard: return c.T("Hedef tahtası", "Sitting duck");
    case KarneRowKind::Untouchable: return c.T("Dokunulmaz", "Untouchable");
    case KarneRowKind::Thrower: return c.T("Atıcı", "Thrower");
    case KarneRowKind::GraveShooter: return c.T("Mezardan vuran", "Shot from the grave");
  }
  return "";
}

// [3.7 T-CILA5] V-EKRAN-1: the English count takes the singular for 1 ("1 time", "1 player", "1 bomb"); Turkish has one form
const char* count_fmt(const Ctx& c, unsigned v, const char* tr, const char* en_one, const char* en_many) {
  return c.T(tr, v == 1u ? en_one : en_many);
}

std::string row_value(const Ctx& c, const KarneRow& r) {
  char b[64];
  const unsigned v = r.value;
  switch (r.kind) {
    case KarneRowKind::Collector: std::snprintf(b, sizeof b, count_fmt(c, v, "%u eşya", "%u item", "%u items"), v); break;
    case KarneRowKind::Streak: std::snprintf(b, sizeof b, c.T("art arda %u", "%u in a row"), v); break;
    case KarneRowKind::Kills: std::snprintf(b, sizeof b, count_fmt(c, v, "%u kişi", "%u player", "%u players"), v); break;
    case KarneRowKind::KickCombo:
    case KarneRowKind::ThrowCombo:
    case KarneRowKind::ComboMaster: std::snprintf(b, sizeof b, count_fmt(c, v, "%u kez", "%u time", "%u times"), v); break;
    case KarneRowKind::MostWalked:
    case KarneRowKind::LeastWalked: std::snprintf(b, sizeof b, count_fmt(c, v, "%u adım", "%u step", "%u steps"), v); break;
    case KarneRowKind::KeyCarrier: std::snprintf(b, sizeof b, c.T("%u,%u sn", "%u.%u s"), v / 10u, v % 10u); break;
    case KarneRowKind::KeyGoal: std::snprintf(b, sizeof b, count_fmt(c, v, "%u kez", "%u time", "%u times"), v); break;
    case KarneRowKind::KeyThief: std::snprintf(b, sizeof b, count_fmt(c, v, "%u kez", "%u time", "%u times"), v); break;
    case KarneRowKind::KeyExpert: std::snprintf(b, sizeof b, count_fmt(c, v, "%u kez", "%u time", "%u times"), v); break;
    case KarneRowKind::Kumarbaz: std::snprintf(b, sizeof b, count_fmt(c, v, "%u puan", "%u pt", "%u pts"), v); break;   // [v3.1 B13]
    case KarneRowKind::Nemesis: std::snprintf(b, sizeof b, count_fmt(c, v, "%u kez", "%u time", "%u times"), v); break;   // [CILA-UI] (the victim's name is added by the drawing)
    case KarneRowKind::SelfEnemy:
    case KarneRowKind::TargetBoard:
    case KarneRowKind::Thrower:
    case KarneRowKind::GraveShooter: std::snprintf(b, sizeof b, count_fmt(c, v, "%u kez", "%u time", "%u times"), v); break;   // [KARNE-2]
    case KarneRowKind::BombFactory: std::snprintf(b, sizeof b, count_fmt(c, v, "%u bomba", "%u bomb", "%u bombs"), v); break;    // [KARNE-2]
    case KarneRowKind::Untouchable: std::snprintf(b, sizeof b, "%s", c.T("hiç ölmedi", "never died")); break;   // [KARNE-2]
    case KarneRowKind::Survivor:   // [KARNE-2] value in 0.1 s, written like the Ölüler kulübü
    case KarneRowKind::DeadClub: {   // [CILA-UI] value in 0.1 s
      const unsigned sec = (v + 5u) / 10u;
      if (sec < 60u) std::snprintf(b, sizeof b, c.T("%u sn", "%u s"), sec);
      else std::snprintf(b, sizeof b, c.T("%u dk %u sn", "%u min %u s"), sec / 60u, sec % 60u);
      break;
    }
  }
  return b;
}

// the names that have been latched for this game (UiState); updated while the game runs, frozen on The Result
void latch_names(Ctx& c) {
  UiState& st = state();
  const UiKarne& k = c.in.match.karne;
  bool first_sight = false;
  if (k.game != st.karne_game || (k.tracker != 0 && k.tracker != st.karne_tracker)) {   // [CILA2UI-6] a new session's game 1 is a new game too
    st.karne_game = k.game;
    st.karne_tracker = k.tracker;
    st.karne_names = {};
    st.karne_flip_logged = {};
    st.karne_players_view = false;
    first_sight = true;
  }
  // frozen on the card; but a card that is already showing when the game is first seen (a static ui_host state, the UI opened late) takes
  // the names the roster has right now instead of "P<n>" for every seat
  if (k.game == 0 || (k.show && !first_sight)) return;
  // a replay's header lists the room's seats, not the DS seats the game numbers (6 Nov: header berkay, Ece, Nil, Tuna; DS P1..P4 berkay,
  // Tuna, Nil, Ece): its card says P1..P4, as the game's own screens do, instead of names on the wrong rows. [REPLAY-FMT, KARNE-4] A file
  // that carries the seat map (3.5 room recordings) has its roster by seat (seats.from_server): those names are the right ones.
  if (c.in.match.kind == MatchKind::Replay && !c.in.match.seats.from_server) return;
  for (int s = 0; s < kMaxPlayers; ++s) {
    if (!k.seat[size_t(s)].present) continue;
    // [3.6 D-KARNE, H-143] a latched name is replaced only from the settled seat map of a running battle round (when the match opens the
    // room's map passes through states that still carry lobby-phase seats); outside a round only a seat with no name yet takes one
    if (!k.round_open && !first_sight && !st.karne_names[size_t(s)].empty()) continue;
    std::string n = seat_name(c, s, false);
    if (n.empty()) continue;
    // a seat the lobby no longer names reads "P<n>": keep the name seen before
    if (n == fallback_name(s) && !st.karne_names[size_t(s)].empty()) continue;
    // [KARNE-CPU, ruling 206] a name latched for a human seat is never replaced by "CPU" (a real bot seat has no latched name: it keeps
    // reading "CPU"). seat_name no longer says "CPU" for a present room member, so this only fires if some other path does; the one
    // line per seat and game tells the live logs which input flipped (the host saw it on 26 Nov; the cause was not proven)
    if (n == "CPU" && !st.karne_names[size_t(s)].empty() && st.karne_names[size_t(s)] != "CPU") {
      if (!st.karne_flip_logged[size_t(s)] && !st.prewarm) {
        st.karne_flip_logged[size_t(s)] = true;
        const UiRamSlot& rs = c.in.match.ram.slot[size_t(s)];
        std::fprintf(stderr, "[karne] seat %d: latched name \"%s\" kept, \"CPU\" refused (kind %s, member %s, game %u, kind-of-match %d)\n", s,
                     st.karne_names[size_t(s)].c_str(), rs.kind == RamKind::Cpu ? "cpu" : rs.kind == RamKind::Human ? "human" : "unknown",
                     c.in.match.roster[size_t(s)].present ? "present" : "absent", k.game, int(c.in.match.kind));
      }
      if (!st.prewarm) BLT2_TEST_TEXT("latchkeep:" + std::to_string(s));   // ui_host checks
      continue;
    }
    st.karne_names[size_t(s)] = std::move(n);
  }
}

}  // namespace

bool karne_showing(const Ctx& c) {
  const UiKarne& k = c.in.match.karne;
  return k.show && !state().karne_players_view;
}

// [3.7 W-LIDER] a room match's finished game goes to the app once, when its card has shown for kStatsSettleS (the Kâhin points of the
// game's last round are settled by then; the card itself does not change on The Result). A spectator or a stored replay sends nothing.
constexpr double kStatsSettleS = 1.5;
static void stats_update(Ctx& c) {
  const UiMatch& m = c.in.match;
  const UiKarne& k = m.karne;
  UiState& st = state();
  if (m.kind != MatchKind::Room || m.spect.active || m.spect.replay || !k.show || k.game == 0) {
    st.lb_show_at = -1;
    return;
  }
  if (st.lb_sent_tracker == k.tracker && st.lb_sent_game == k.game) return;
  if (st.lb_show_at < 0 || st.lb_show_tracker != k.tracker || st.lb_show_game != k.game) {
    st.lb_show_tracker = k.tracker;
    st.lb_show_game = k.game;
    st.lb_show_at = c.time();
    return;
  }
  if (c.time() - st.lb_show_at < kStatsSettleS) return;
  st.lb_sent_tracker = k.tracker;
  st.lb_sent_game = k.game;
  StatsResult r;
  if (stats_result_of(karne_with_kahin(k, st.bahis), &r)) c.emit(UiActionKind::StatsResult, 0, -1, stats_result_text(r));
}

void karne_update(Ctx& c) {
  bahis_update(c);   // [v3.1 B13] the Ölüler Bahsi's board (the Kâhin row of the card needs it on every screen of a match); it also starts this frame's ui_host text list
  latch_names(c);    // [ANAHTAR-KARNE] after it: the latch's own "latchkeep:" test text must survive the clear
  matris_update(c);  // [3.5 OLUM-MATRIS] the dropped seats' latch, the shortcut (L3 / K), the card's auto-close at a round start
  stats_update(c);   // [3.7 W-LIDER] the finished game's scorecard for the leaderboard (after the bets' board is in step)
}

// [3.6 I-EKRAN] The card's content, built once per frame and shared by every place the card is drawn: the heading, the line under
// it, each row (its title, "—" or the value, the leaders' names and colours, "+N", the Baş belası's rival) and the pill's words. Where
// it goes is one decision (karne_place); the placement only lays these out. A row added to karne_rows() shows wherever the card does.
namespace {

struct KarneLeader {
  int seat = 0;
  int cs = 0;              // the bomber colour (colour_slot)
  std::string name;        // the latched name, else "P<n>"
};
struct KarneRowView {
  KarneRowKind kind{};
  const char* title = "";
  bool any = false;        // false: "—"
  std::string value;       // "3 kez"; the Baş belası: before its rival is added (it is fitted to the row's width by the drawing)
  uint32_t raw = 0;        // the row's number (the ui_host texts)
  bool nemesis = false;
  int first_leader = -1;
  int victim = -1;         // the Baş belası's rival (seat), -1 none
  std::string victim_name;
  std::string victim_tail; // "'yi 3 kez)" / ", 3 times)"
  std::vector<KarneLeader> leaders;   // every leader, seat order
  int show_n = 0;          // how many of them are named (the first two; the Baş belası one); the rest read "+N"
};
struct KarneView {
  const char* title = "";
  std::string sub;         // "5 tur, 4 oyuncu"
  std::vector<KarneRowView> rows;
  int n_left = 0;          // the rows of the first panel (ruling 161: spread evenly, no second page)
};
KarneView karne_view(const Ctx& c) {
  const UiKarne& k = c.in.match.karne;
  const UiState& st = state();
  KarneView v;
  v.title = c.T("Oyun Karnesi", "Game report");
  char sub[64];
  std::snprintf(sub, sizeof sub, c.T("%d tur, %d oyuncu", k.rounds == 1 ? (k.n_players == 1 ? "%d round, %d player" : "%d round, %d players")
                                                         : (k.n_players == 1 ? "%d rounds, %d player" : "%d rounds, %d players")),
                k.rounds, k.n_players);
  v.sub = sub;
  const std::vector<KarneRow> rows = karne_rows(karne_with_kahin(k, st.bahis));   // [v3.1 B13] + the Kumarbaz row
  for (const KarneRow& r : rows) {
    KarneRowView rv;
    rv.kind = r.kind;
    rv.title = row_title(c, r.kind);
    rv.any = r.any;
    rv.raw = r.value;
    if (r.any) {
      rv.value = row_value(c, r);
      rv.nemesis = r.kind == KarneRowKind::Nemesis;
      for (int s = 0; s < kMaxPlayers; ++s) {
        if (!(r.mask & (1u << s))) continue;
        if (rv.first_leader < 0) rv.first_leader = s;
        KarneLeader l;
        l.seat = s;
        l.cs = colour_slot(c, s);
        l.name = st.karne_names[size_t(s)];
        if (l.name.empty()) l.name = fallback_name(s);
        rv.leaders.push_back(std::move(l));
      }
      // Baş belası: "X (Y'yi N kez)": the value reads the rival of the first leader; a tie adds "+N" after the name
      if (rv.nemesis && rv.first_leader >= 0 && r.victim[size_t(rv.first_leader)] >= 0) {
        rv.victim = r.victim[size_t(rv.first_leader)];
        rv.victim_name = st.karne_names[size_t(rv.victim)];
        if (rv.victim_name.empty()) rv.victim_name = fallback_name(rv.victim);
        const std::string suffix = c.lang == Lang::En ? std::string() : "'" + tr_accusative_suffix(rv.victim_name);   // from the whole name, before it is cut to fit
        rv.victim_tail = c.lang == Lang::En ? ", " + rv.value + ")" : suffix + " " + rv.value + ")";
      }
      rv.show_n = std::min(rv.nemesis ? 1 : 2, int(rv.leaders.size()));
    }
    v.rows.push_back(std::move(rv));
  }
  v.n_left = karne_left_count(int(v.rows.size()));
  return v;
}

}  // namespace

// `count` rows of the card from `first`, the first one's top left at (x, y), `w` wide, `step` apart (both placements).
static void draw_karne_rows(Ctx& c, float x, float y, float w, const KarneView& v, size_t first, size_t count, float step) {
  const Painter& p = c.p;
  for (size_t ri = first; ri < first + count && ri < v.rows.size(); ++ri) {
    const KarneRowView& r = v.rows[ri];
    const Rect rr = Rect::xywh(x, y, w, step - 4);
    p.rect_filled(rr, 12, col::kRow);
    p.text(ImVec2(rr.x0 + 12, rr.y0 + rr.h() * 0.30f), Align::LeftCenter, Face::Black, 12.5f, col::kMuted, r.title);
    if (!state().prewarm) BLT2_TEST_TEXT("ktitle:" + std::to_string(int(r.kind)) + ":" + r.title);   // [ANAHTAR-KARNE] ui_host checks: the row's title as drawn
    const float line_y = rr.y0 + rr.h() * 0.72f;
    if (!r.any) {
      p.text(ImVec2(rr.x0 + 12, line_y), Align::LeftCenter, Face::Bold, 15, col::kFaint, "\xE2\x80\x94");
    } else {
      std::string value = r.value;
      if (r.victim >= 0) {
        const float vroom = std::max(40.0f, w * 0.52f - p.measure(Face::Bold, 14, r.victim_tail).x - 14.0f);
        value = "(" + p.fit(r.victim_name, Face::Bold, 14, vroom) + r.victim_tail;
        if (!state().prewarm) BLT2_TEST_TEXT("beles:" + std::to_string(r.first_leader) + ":" + std::to_string(r.victim) + ":" + std::to_string(r.raw));
      }
      const float vw = p.measure(Face::Bold, 14, value).x;
      p.text(ImVec2(rr.x1 - 12, line_y), Align::RightCenter, Face::Bold, 14, col::kSoft, value);
      // the leaders: a colour dot and the name each, the first two, then "+N" (the Baş belası shows one: the pair is the point)
      float nx = rr.x0 + 12;
      const float max_x = rr.x1 - 12 - vw - 10;
      const int total = int(r.leaders.size());
      const int show_n = r.show_n;
      const float name_room = std::max(30.0f, (max_x - nx - 18.0f * float(show_n) - 12.0f * float(show_n - 1) - (total > show_n ? 28.0f : 0.0f)) / float(show_n));
      for (int i = 0; i < show_n; ++i) {
        const KarneLeader& l = r.leaders[size_t(i)];
        const ImVec2 dc(nx + 7, line_y);
        p.circle_filled(dc, 6.5f, player_col(l.cs));
        p.circle_stroke(dc, 6.5f, 1.5f, l.cs == 1 ? rgb(135, 144, 181) : col::kInk);
        const Rect nr = p.text(ImVec2(nx + 18, line_y), Align::LeftCenter, Face::Black, 15, col::kText, p.fit(l.name, Face::Black, 15, name_room));
        nx = nr.x1 + 12;
        [[maybe_unused]] const int s = l.seat;
        if (!state().prewarm) BLT2_TEST_TEXT("kname:" + std::to_string(int(r.kind)) + ":" + std::to_string(s) + ":" + l.name);   // [ANAHTAR-KARNE] ui_host checks: the leader's name as the card reads it
        if (!state().prewarm) {
          if (r.kind == KarneRowKind::Kumarbaz) {
            BLT2_TEST_TEXT("kumarbaz:" + std::to_string(s) + ":" + std::to_string(r.raw));
            BLT2_TEST_TEXT("kumarbazname:" + std::to_string(s) + ":" + std::to_string(l.cs) + ":" + l.name);
          } else if (r.kind == KarneRowKind::DeadClub) {
            BLT2_TEST_TEXT("kulup:" + std::to_string(s) + ":" + value);
          } else if (r.kind >= KarneRowKind::SelfEnemy) {   // [KARNE-2] "k2:<kind>:<seat>:<value text>" for the ui_host checks
            BLT2_TEST_TEXT("k2:" + std::to_string(int(r.kind)) + ":" + std::to_string(s) + ":" + value);
          }
        }
      }
      if (total > show_n) {
        char more[16];
        std::snprintf(more, sizeof more, "+%d", total - show_n);
        p.text(ImVec2(nx, line_y), Align::LeftCenter, Face::Black, 14, col::kSoft, more);
      }
    }
    y += step;
  }
}

// One side panel of the card: the heading and `count` rows from `first`.
static void draw_karne_panel(Ctx& c, const Rect& pr, const KarneView& v, size_t first, size_t count, float step, bool left) {
  const Painter& p = c.p;
  panel(c, pr);
  p.text(ImVec2(pr.x0 + 18, pr.y0 + 26), Align::LeftCenter, Face::Display, 21, left ? col::kText : col::kSoft, v.title);
  p.text(ImVec2(pr.x0 + 18, pr.y0 + 50), Align::LeftCenter, Face::Bold, 14, col::kMuted, v.sub);
  draw_karne_rows(c, pr.x0 + 16, pr.y0 + 70, pr.w() - 32, v, first, count, step);
}

// [3.7 Y-MOBIL] KARNE-TELEFON-DAR (H-138): the narrow layouts' place for the card, in design points: the Son An narrow board's panel
// (ui/sonan/board_geom.h): a phone or tablet held upright gets the whole width between the strip and the touch controller (a full-screen
// page; with a pad playing P1, down to the bottom), a phone in landscape and a narrow desktop window the DS picture's own rectangle.
static Rect karne_over_area(const Ctx& c, const Layout& L) {
  const sonan::BoardRect ds{L.ds.x0, L.ds.y0, L.ds.x1, L.ds.y1};
  const bool port = c.f.mobile_small() && c.f.portrait();
  sonan::BoardRect r = sonan::narrow_board_area(port, L.strip.y1, L.touch.h() > 0 ? L.touch.y0 : 0.0f, ds, c.f.w, c.f.h);
  if (!c.f.mobile_small()) r = sonan::clear_of_strips(r, L.left.x1, L.right.x0);   // a desktop window's dot strips may lie over the picture's edges
  return Rect{r.x0, r.y0, r.x1, r.y1};
}
static bool karne_over_usable(const Rect& A) { return A.w() >= 200 && A.h() >= 180; }
// the notice cards of a narrow layout go to the free band right of the picture when there is one (toast.cpp draw_toast; the Son An rule)
static bool karne_toast_band(const Ctx& c, const Layout& L) {
  const float band = c.f.portrait() ? 0.0f : c.f.w - L.ds.x1;
  return band >= 150 && std::min(band - 16, 300.0f) >= 130;
}

KarnePlace karne_place(const Ctx& c, const Layout& L) {
  // [v3.1 KARNE] [CILA-UI, ruling 161] the side panels when they fit (both: the rows spread evenly). [3.7 Y-MOBIL] H-138: the narrow
  // window and the phone / tablet layouts: one panel over the picture's area (karne_over_area), the same karne_view
  if (L.wide) return KarnePlace::SidePanels;
  return karne_over_usable(karne_over_area(c, L)) ? KarnePlace::Over : KarnePlace::None;
}

bool karne_covers_picture(const Ctx& c, const Layout& L) { return karne_place(c, L) == KarnePlace::Over && karne_showing(c); }
bool karne_carries_toasts(const Ctx& c, const Layout& L) { return karne_covers_picture(c, L) && !karne_toast_band(c, L); }

const char* karne_pill_label(const Ctx& c) {
  if (!c.in.match.karne.show) return nullptr;
  return karne_showing(c) ? c.T("Oyuncuları göster", "Show players") : c.T("Oyun karnesi", "Game report");
}

void draw_karne(Ctx& c, const Layout& L, bool menu_hint) {
  const Painter& p = c.p;
  const KarneView v = karne_view(c);
  const int n = int(v.rows.size());
  const int nl = v.n_left;
  // one step for both panels: what the taller one needs (the left one), the toggle pill / the menu hint sit under the rows
  const float avail = (L.left.y1 - 54) - (L.left.y0 + 70);
  // [ANAHTAR-KARNE] the key card has 21 rows (11 on the left): the floor is 27 pt (11 x 27 = 297 pt, as the 20-row card's 10 x 30 was), so the card
  // that fit a 480 pt tall window before still fits it
  const float step = std::clamp(avail / float(std::max(1, nl)), 27.0f, 54.0f);
  draw_karne_panel(c, L.left, v, 0, size_t(nl), step, true);
  draw_karne_panel(c, L.right, v, size_t(nl), size_t(n - nl), step, false);
  // the room notices that lived at the top of the right panel ("X koptu, karakteri yerinde duruyor", ...) keep their place: a column above
  // the menu hint, under the rows (skipped when the rows leave no room for it)
  {
    const float tx = L.right.x0 + 12, tw = L.right.w() - 24;
    const float th = side_toasts(c, ImVec2(tx, 0), tw, false);
    const float rows_bottom = L.right.y0 + 70 + step * float(n - nl);
    const float bottom = L.right.y1 - 16 - (menu_hint ? 34.0f + 8.0f : 0.0f);
    if (th > 0 && bottom - th >= rows_bottom) side_toasts(c, ImVec2(tx, bottom - th), tw, true);
  }
  if (menu_hint) draw_menu_hint(c, ImVec2(L.right.x0 + 14, L.right.y1 - 16), L.right.w() - 28);
  // the pill: back to the players list
  const Rect& pr = L.left;
  const float x = pr.x0 + 16, w = pr.w() - 32;
  const char* label = karne_pill_label(c);
  const float pw = std::min(w, p.measure(Face::Black, 15, label).x + 30);
  const Rect pill = Rect::xywh(x, pr.y1 - 16 - 34, pw, 34);
  const Hit h = hit(c, pill, "karne_toggle");
  p.rect_filled(pill, 17, h.hovered ? col::kRowHover : rgba(11, 16, 48, 178));
  p.rect_stroke(pill, 17, 1.5f, col::kPanelBorder);
  p.text(ImVec2(pill.x0 + 15, pill.cy()), Align::LeftCenter, Face::Black, 15, col::kText, p.fit(label, Face::Black, 15, pw - 30));
  if (h.clicked) state().karne_players_view = true;
}

// the pill on the players list while a card is available: back to the report
void draw_karne_pill(Ctx& c, const Layout& L) {
  const Painter& p = c.p;
  const Rect& pr = L.left;
  const char* label = karne_pill_label(c);
  const float pw = std::min(pr.w() - 32, p.measure(Face::Black, 15, label).x + 30);
  const Rect pill = Rect::xywh(pr.x0 + 16, pr.y1 - 16 - 34, pw, 34);
  const Hit h = hit(c, pill, "karne_toggle");
  p.rect_filled(pill, 17, h.hovered ? col::kRowHover : rgba(11, 16, 48, 178));
  p.rect_stroke(pill, 17, 1.5f, col::kFocus);
  p.text(ImVec2(pill.x0 + 15, pill.cy()), Align::LeftCenter, Face::Black, 15, col::kText, p.fit(label, Face::Black, 15, pw - 30));
  if (h.clicked) state().karne_players_view = false;
}

// [3.7 Y-MOBIL] KARNE-TELEFON-DAR (H-138): the card as one panel over the picture's area (opaque; the game's own The Result is under
// it): the heading, a 48 pt "put away" button (the Son An board's X), the rows in one column (two where the panel is wide: a tablet held
// upright), a scroll when they do not fit (a phone in landscape), the notice cards under them where the layout has no band for them.
// Put away, a pill with the card's name ("Oyun karnesi") at the foot of the area brings it back. The panel (or the pill) is the UI's:
// no finger or click on it reaches the DS touch screen (sonan::shield_ui).
static void draw_karne_over(Ctx& c, const Layout& L) {
  const Painter& p = c.p;
  const Rect A = karne_over_area(c, L);
  const bool touch = c.f.mobile_small();
  if (!karne_showing(c)) {
    const char* label = karne_pill_label(c);
    const float ph = touch ? screens::kMinTouch : 34.0f;
    const float pw = std::min(A.w() - 16, p.measure(Face::Black, 15, label).x + 30);
    const Rect pill = Rect::xywh(A.cx() - pw * 0.5f, A.y1 - 8 - ph, pw, ph);
    const Hit h = hit(c, pill, "karne_toggle");
    p.rect_filled(pill, ph * 0.5f, h.hovered || h.focused ? col::kRowHover : rgba(11, 16, 48, 225));
    p.rect_stroke(pill, ph * 0.5f, 1.5f, col::kFocus);
    p.text(ImVec2(pill.x0 + 15, pill.cy()), Align::LeftCenter, Face::Black, 15, col::kText, p.fit(label, Face::Black, 15, pw - 30));
    sonan::shield_ui(c, pill);
    if (!state().prewarm) BLT2_TEST_TEXT("karne:over:away");
    if (h.clicked) state().karne_players_view = false;
    return;
  }
  const KarneView v = karne_view(c);
  sonan::shield_ui(c, A);
  p.rect_filled(A, 22, col::kBg);   // opaque: the DS picture lies under the card
  panel(c, A);
  // the FPS badge and the late-fill icon of a window without a strip sit in this corner (fps.cpp, net_late.cpp): the button keeps clear
  float corner_res = 0;
  if (!touch && A.x1 > c.f.w - 110.0f && A.y0 < 40.0f) {
    if (c.in.settings.fps_counter_on) corner_res += 92.0f;
    if (c.in.match.net_late && c.in.match.kind == MatchKind::Room) corner_res += 36.0f;
  }
  const Rect btn = Rect::xywh(A.x1 - 8 - corner_res - screens::kMinTouch, A.y0 + 6, screens::kMinTouch, screens::kMinTouch);
  const float tw = btn.x0 - A.x0 - 26;
  p.text(ImVec2(A.x0 + 18, A.y0 + 24), Align::LeftCenter, Face::Display, 20, col::kText, p.fit(v.title, Face::Display, 20, tw));
  p.text(ImVec2(A.x0 + 18, A.y0 + 46), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, p.fit(v.sub, Face::Bold, 13.5f, tw));
  {
    const Hit h = hit(c, btn, "karne_hide");
    p.rect_filled(btn, 24, (h.hovered || h.focused) ? col::kRowHover : rgba(17, 26, 62, 225));
    p.rect_stroke(btn, 24, 2, col::kPanelBorder);
    paint_icon(p, btn.center(), Icon::Close, 20, col::kText);
    if (h.clicked) state().karne_players_view = true;
  }
  // the notice cards at the foot when there is no band beside the picture for them
  const float inner_w = A.w() - 24;
  const bool toasts_here = !karne_toast_band(c, L);
  const float th = toasts_here ? side_toasts(c, ImVec2(0, 0), inner_w, false) : 0.0f;
  const Rect rows{A.x0 + 12, A.y0 + 62, A.x1 - 12, A.y1 - 12 - (th > 0 ? std::min(th, A.h() * 0.35f) + 8 : 0.0f)};
  const int n = int(v.rows.size());
  // two columns from 520 pt; [3.7 Y-CILA] Y-MOB-4: not where one column takes every row at its least step (an upright tablet): two
  // half-filled columns left an empty half page under the rows
  const int cols = rows.w() >= 520 && float(n) * 46.0f > rows.h() ? 2 : 1;
  const int per = cols == 2 ? v.n_left : n;   // ruling 161's split: the first column takes the left panel's rows
  const float gap = 10;
  const float colw = cols == 2 ? (rows.w() - gap) * 0.5f : rows.w();
  const float step = std::clamp(rows.h() / float(std::max(1, per)), 46.0f, 54.0f);
  const float content = step * float(per);
  if (!state().prewarm) BLT2_TEST_TEXT(std::string("karne:over:") + (cols == 2 ? "2" : "1") + (content > rows.h() + 1 ? ":scroll" : ""));
  auto draw_rows = [&](Ctx& cc, float w) {
    const float cw = cols == 2 ? (w - gap) * 0.5f : w;
    draw_karne_rows(cc, rows.x0 - 4, rows.y0, cw + 8, v, 0, size_t(per), step);
    if (cols == 2) draw_karne_rows(cc, rows.x0 + cw + gap - 4, rows.y0, cw + 8, v, size_t(per), size_t(n - per), step);
  };
  (void)colw;
  if (content > rows.h() + 1) screens::scroll_area(c, rows, "karne_rows", content, [&](Ctx& cc) { draw_rows(cc, rows.w() - 14); });
  else draw_rows(c, rows.w());
  if (th > 0) side_toasts(c, ImVec2(A.x0 + 12, rows.y1 + 8), inner_w, true);
}

bool draw_karne_slot(Ctx& c, const Layout& L, bool menu_hint) {
  switch (karne_place(c, L)) {
    case KarnePlace::SidePanels:
      if (karne_showing(c)) {
        draw_karne(c, L, menu_hint);
        return true;
      }
      return false;
    case KarnePlace::Over:   // [3.7 Y-MOBIL] H-138
      if (!c.in.match.karne.show) return false;
      draw_karne_over(c, L);
      return karne_showing(c);
    case KarnePlace::None: return false;
  }
  return false;
}

}  // namespace blt2::ui::overlay
