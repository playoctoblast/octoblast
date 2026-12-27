// app20/tests/app_tests/test_p_ozet.cpp -- [3.7 P-OZET] «Maç özeti» (docs/v37/P-OZET.md): the pick rule, the stories of the moments
// (docs/v37/P-OZET3.md; their film is test_p_ozet2.cpp), the end card's data, the analysis' cards (format 4) and the file name.
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include <filesystem>
#include <map>
#include <memory>

#include "app/app_api.h"
#include "app/replay/analysis.h"
#include "app/replay/highlight_list.h"
#include "app/replay/replay_io.h"
#include "app/replay/summary.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;
namespace su = blt2::replay::summary;
namespace hl = blt2::replay::hl;

namespace {

// a row of the list: its clip from its first event less kEventLead to its last plus kClipTail, the decisive set `at`
su::Moment mom(size_t row, uint32_t at, bool star, double score, int round = 1, uint32_t epoch = 7) {
  su::Moment m;
  m.row = row;
  m.at = hl::Key{epoch, at};
  m.start = hl::Key{epoch, at > hl::kEventLead ? at - hl::kEventLead : 0u};
  m.end = hl::Key{epoch, at + hl::kClipTail};
  m.star = star;
  m.score = score;
  m.round = round;
  return m;
}
constexpr uint32_t kLead = hl::sets_of(3.3), kTail = hl::sets_of(2.1);   // the cut of a moment nothing else is known of
const uint32_t kOneOut = uint32_t(double(kLead + kTail) * su::kPicturesPerSet + su::kSlowCost + 0.5);
double secs(uint64_t frames) { return double(frames) / hl::kSetsPerSecond; }

}  // namespace

// The numbers the rule is built on (rulings 399, 408): a third-speed plateau, a 3 s card, starless moments under 45 s, never past 180 s.
TEST(p_ozet_constants) {
  CHECK_EQ(su::kSlowFactor, 3);
  CHECK_EQ(su::kCardFrames, 179u);
  CHECK(su::kMinS == 45.0 && su::kMaxS == 180.0);
  CHECK(su::kMaxFrames <= 180.0 * hl::kSetsPerSecond);
}

// No moment: no plan (no button); the reason is the caller's.
TEST(p_ozet_pick_none) {
  const su::Plan p = su::pick({});
  CHECK(p.chosen.empty() && p.stories.empty() && p.total_ms() == 0 && p.stars == 0);
}

// One ★ moment of a one-round match: it alone, one story of one take, one slow part, the card after it (short: there is no more).
TEST(p_ozet_pick_one_star_one_round) {
  const su::Plan p = su::pick({mom(0, 3000, true, 5.0)}, hl::Key{7, 4000});
  CHECK_EQ(p.chosen.size(), size_t(1));
  CHECK_EQ(p.stories.size(), size_t(1));
  if (p.stories.size() != 1) return;
  const su::Story& x = p.stories[0];
  CHECK(x.takes.size() == 1 && x.takes[0].from == 3000 - kLead && x.takes[0].to == 3000 + kTail);
  CHECK(x.beats.size() == 1 && x.beats[0].show == su::Show::Act && x.beats[0].at == 3000);
  CHECK_EQ(x.frames(), kOneOut);
  CHECK_EQ(p.total_ms(), uint32_t(std::lround(secs(kOneOut + su::kCardFrames) * 1000.0)));
  CHECK(p.stars == 1 && p.stars_dropped == 0);
}

// A take never leaves its round nor the match: a moment at the very start or the very end is cut there.
TEST(p_ozet_cut_inside_clip_and_match) {
  auto a = su::stories({mom(0, 40, true, 1.0)});
  CHECK(a.size() == 1 && a[0].takes[0].from == 0 && a[0].takes[0].to == 40 + kTail);
  auto b = su::stories({mom(1, 5000, false, 1.0)}, hl::Key{7, 5030});
  CHECK(b.size() == 1 && b[0].takes[0].from == 5000 - kLead && b[0].takes[0].to == 5030);
  su::Moment in = mom(1, 5000, false, 1.0);
  in.first = 4950, in.last = 5020;
  auto r = su::stories({in}, hl::Key{7, 9000});
  CHECK(r.size() == 1 && r[0].takes[0].from == 4950 && r[0].takes[0].to == 5020);
  su::Moment unknown = mom(2, 3000, false, 1.0);   // no decisive set known (an older list): the clip's end less its tail
  unknown.at = hl::Key{};
  auto c = su::stories({unknown});
  CHECK(c.size() == 1 && c[0].takes[0].from == 3000 - kLead && c[0].takes[0].to == 3000 + kTail);
  auto d = su::stories({mom(3, 9000, true, 1.0)}, hl::Key{7, 4000});   // past the end of the recording: never no window
  CHECK(d.size() == 1 && !d[0].takes.empty() && d[0].takes[0].to > d[0].takes[0].from && d[0].takes[0].to <= 4000);
}

// No ★: the best-scored others while the video is shorter than 45 s, in the match's order; the rest are left.
TEST(p_ozet_pick_no_star_fills_to_target) {
  std::vector<su::Moment> all;
  for (int i = 0; i < 12; ++i) all.push_back(mom(size_t(i), 1000 + uint32_t(i) * 2000, false, double(i % 5) + i * 0.01, i + 1));
  const su::Plan p = su::pick(all);
  const double total = p.total_ms() / 1000.0;
  CHECK(total >= 45.0 && total < 45.0 + secs(kOneOut) + 0.1);
  CHECK_EQ(p.chosen.size(), size_t(6));
  for (size_t k = 1; k < p.chosen.size(); ++k) CHECK(p.chosen[k - 1].at.n < p.chosen[k].at.n);   // time order
  std::vector<size_t> rows;   // the six best rows
  for (const su::Moment& m : p.chosen) rows.push_back(m.row);
  CHECK(rows == (std::vector<size_t>{3, 4, 7, 8, 9, 11}) || rows == (std::vector<size_t>{2, 3, 4, 7, 8, 9}));
}

// Every ★ is taken before any other one, even a better-scored other; from 45 s of ★ on there is no other one.
TEST(p_ozet_pick_stars_first) {
  std::vector<su::Moment> all = {mom(0, 1000, false, 50.0), mom(1, 5000, true, 1.0), mom(2, 9000, true, 2.0), mom(3, 13000, false, 40.0)};
  const su::Plan p = su::pick(all);
  CHECK_EQ(p.chosen.size(), size_t(4));   // 4 cuts + card < 45 s: all of them
  su::Targets t;
  t.min_s = 10.0;   // a target the stars alone reach: no other one
  const su::Plan q = su::pick(all, hl::Key{}, t);
  CHECK_EQ(q.chosen.size(), size_t(2));
  CHECK(q.chosen[0].row == 1 && q.chosen[1].row == 2);
  std::vector<su::Moment> stars;
  for (int i = 0; i < 8; ++i) stars.push_back(mom(size_t(i), 1000 + uint32_t(i) * 2000, true, 1.0, i + 1));
  stars.push_back(mom(8, 30000, false, 99.0));
  CHECK_EQ(su::pick(stars).chosen.size(), size_t(8));
}

// Too many ★ for 180 s: the lowest-scored go, whole, one by one, and the log says which; the others never come in.
TEST(p_ozet_pick_many_stars_drop_lowest) {
  std::vector<su::Moment> all;
  for (int i = 0; i < 40; ++i) all.push_back(mom(size_t(i), 1000 + uint32_t(i) * 2000, true, 10.0 + i, i + 1));
  all.push_back(mom(40, 90000, false, 99.0));
  const su::Plan p = su::pick(all);
  CHECK(p.total_ms() <= 180000 && p.total_ms() >= 170000);
  CHECK(p.stars == 40 && p.stars_dropped == 40 - int(p.chosen.size()));
  for (const su::Moment& m : p.chosen) CHECK(m.star && int(m.row) >= p.stars_dropped);   // the lowest scores went
  for (const su::Story& s : p.stories) CHECK(s.takes[0].to - s.takes[0].from == kLead + kTail);   // nobody was shortened
  size_t said = 0;
  for (const std::string& l : p.log) said += l.find("left out") != std::string::npos ? 1 : 0;
  CHECK_EQ(said, size_t(p.stars_dropped));
  CHECK(p.log.front().find("round 1 ") != std::string::npos);   // the lowest (row 0, round 1) went first
}

// Moments of one round whose takes touch (or leave less than 0.7 s out) are one story; nothing is shown twice. Rounds never join.
TEST(p_ozet_merge_overlapping_cuts) {
  const su::Plan p = su::pick({mom(0, 1000, true, 3), mom(1, 1200, true, 2), mom(2, 1360 + kTail, true, 1), mom(3, 5000, true, 1, 2)});
  CHECK_EQ(p.stories.size(), size_t(2));
  if (p.stories.size() != 2) return;
  const su::Story& a = p.stories[0];
  CHECK(a.moments == (std::vector<size_t>{0, 1, 2}) && a.beats.size() == 3 && a.starts.size() == 3);
  CHECK(a.takes.size() == 1 && a.takes[0].from == 1000 - kLead && a.takes[0].to == 1360 + 2 * kTail);
  CHECK(a.score == 3 && a.star);
  CHECK_EQ(su::pick({mom(0, 1000, true, 1), mom(1, 1000 + kLead + kTail + hl::sets_of(0.8), true, 1)}).stories.size(), size_t(2));
  CHECK_EQ(su::pick({mom(0, 1000, true, 1, 1), mom(1, 1100, true, 1, 2)}).stories.size(), size_t(2));       // two rounds
  CHECK_EQ(su::pick({mom(0, 1000, true, 1, 1, 7), mom(1, 1050, true, 1, 1, 8)}).stories.size(), size_t(2));   // two epochs
}

// The camera's rectangle never leaves the picture.
TEST(p_ozet_zoom_path) {
  const su::View c = su::view_at(5, 5, 1.6f);                // a corner: moved inside
  CHECK(c.x == 0 && c.y == 0 && std::fabs(c.w - 160.0f) < 1e-3f && std::fabs(c.h - 240.0f) < 1e-3f);
  const su::View e = su::view_at(250, 380, 1.6f);
  CHECK(std::fabs(e.x + e.w - 256.0f) < 1e-3f && std::fabs(e.y + e.h - 384.0f) < 1e-3f);
  CHECK(su::view_at(128, 192, 1.0f).whole());
}

namespace {
hl::GameCard card(int players, std::initializer_list<std::array<int, 6>> seats, bool key_mode = false, bool teams = false) {
  hl::GameCard g;   // per seat: wins, kills, streak, steals, combo, team
  g.game = 1;
  g.players = uint8_t(players);
  g.key_mode = key_mode;
  g.teams = teams;
  g.rounds = 3;
  int s = 0;
  for (const auto& x : seats) {
    hl::CardSeat& c = g.seat[size_t(s++)];
    c.wins = uint16_t(x[0]), c.kills = uint16_t(x[1]), c.streak = uint16_t(x[2]), c.steals = uint16_t(x[3]), c.combo = uint16_t(x[4]);
    c.team = int8_t(x[5]);
  }
  return g;
}
}  // namespace

// The end card: the most rounds won over the games; a tie names them all; kills, the longest streak (2 or more), key steals in a key game
// else combos; a line nobody has is left out; a team battle's winners in their team's colour.
TEST(p_ozet_end_card_data) {
  CHECK(!su::end_card({}).known);
  su::EndCard c = su::end_card({card(3, {{{2, 4, 3, 0, 1, -1}}, {{1, 6, 1, 0, 0, -1}}, {{0, 0, 0, 0, 0, -1}}})});
  CHECK(c.known && c.winners == 0x01 && c.wins == 2 && !c.teams && c.games == 1 && c.rounds == 3);
  CHECK_EQ(c.lines.size(), size_t(3));
  if (c.lines.size() == 3) {
    CHECK(c.lines[0].kind == 1 && c.lines[0].seats == 0x02 && c.lines[0].value == 6);
    CHECK(c.lines[1].kind == 2 && c.lines[1].seats == 0x01 && c.lines[1].value == 3);
    CHECK(c.lines[2].kind == 4 && c.lines[2].seats == 0x01 && c.lines[2].value == 1);
  }
  // two games: the wins add up (a tie), the streak is the longest of one game; a key game: steals instead of combos
  c = su::end_card({card(2, {{{2, 1, 1, 0, 0, -1}}, {{0, 1, 1, 2, 3, -1}}}), card(2, {{{0, 0, 1, 1, 0, -1}}, {{2, 2, 1, 0, 0, -1}}}, true)});
  CHECK(c.winners == 0x03 && c.wins == 2 && c.key_mode && c.games == 2);
  CHECK_EQ(c.lines.size(), size_t(2));   // no streak of 2
  if (c.lines.size() == 2) CHECK(c.lines[1].kind == 3 && c.lines[1].seats == 0x02 && c.lines[1].value == 2);
  CHECK_EQ(su::card_title(Lang::Tr, c), std::string("Berabere"));
  CHECK_EQ(su::card_title(Lang::En, c), std::string("Tied"));
  // a team battle: the winning team's seats, its colour (the team's first seat's)
  c = su::end_card({card(4, {{{0, 1, 0, 0, 0, 1}}, {{3, 2, 0, 0, 0, 0}}, {{0, 0, 0, 0, 0, 1}}, {{3, 1, 0, 0, 0, 0}}}, false, true)});
  CHECK(c.teams && c.winners == 0x0A && c.team == 0);
  CHECK(c.seat_team[1] == 0 && c.seat_team[3] == 0 && c.seat_team[0] == 1);
  CHECK_EQ(su::card_title(Lang::Tr, c), std::string("Kazanan takım"));
  // nobody won a round
  c = su::end_card({card(2, {{{0, 0, 0, 0, 0, -1}}, {{0, 0, 0, 0, 0, -1}}})});
  CHECK(c.winners == 0 && c.lines.empty());
  CHECK_EQ(su::card_title(Lang::Tr, c), std::string("Kazanan yok"));
  const std::array<std::string, 8> names = {"Ali", "", "Can", "", "", "", "", ""};
  CHECK_EQ(su::seat_list(0x07, names), std::string("Ali, P2, Can"));
  CHECK_EQ(su::card_line_text(Lang::Tr, su::CardLine{1, 0x01, 6}, names), std::string("En çok öldüren: Ali (6)"));
  CHECK_EQ(su::card_line_text(Lang::En, su::CardLine{2, 0x05, 3}, names), std::string("Longest streak: Ali, Can (3)"));
}

// The analysis keeps every game's card (format 4); a strict decoder refuses a card that cannot be.
TEST(p_ozet_analysis_cards_round_trip) {
  hl::AnalysisResult r;
  r.content = std::string(64, 'c');
  r.replay_size = 1234;
  r.kind = hl::SourceKind::Device;
  r.sets = 5000;
  r.end = hl::Key{7, 5000};
  r.ended = true;
  r.round_starts = {hl::Key{7, 10}};
  r.cards.push_back(card(3, {{{2, 4, 3, 0, 1, -1}}, {{1, 6, 1, 0, 0, -1}}, {{0, 0, 0, 0, 0, -1}}}));
  r.cards.push_back(card(4, {{{0, 1, 0, 0, 0, 1}}, {{3, 2, 0, 0, 0, 0}}}, true, true));
  std::vector<uint8_t> b = hl::analysis_encode(r);
  hl::AnalysisResult q;
  std::string why;
  CHECK(hl::analysis_decode(b, &q, &why));
  CHECK(q.version == hl::kAnalysisVersion && q.cards.size() == 2 && q.cards == r.cards);
  for (size_t cut = 0; cut + 1 < b.size(); cut += 7) CHECK(!hl::analysis_decode(std::vector<uint8_t>(b.begin(), b.begin() + std::ptrdiff_t(cut)), &q, &why));
  UiKarne k;
  UiTeams t;
  hl::GameCard g;
  CHECK(!hl::game_card_of(k, t, &g));   // no game
  k.game = 3, k.n_players = 2, k.rounds = 2, k.key_mode = true;
  k.seat[0].round_wins = 2, k.seat[0].kills = 5, k.seat[1].key_steals = 4, k.seat[1].combo_kills = 1;
  t.on = true, t.team[0] = 2, t.team[1] = 3;
  CHECK(hl::game_card_of(k, t, &g));
  CHECK(g.game == 3 && g.players == 2 && g.key_mode && g.teams && g.rounds == 2 && g.seat[0].wins == 2 && g.seat[0].kills == 5 && g.seat[1].steals == 4 &&
        g.seat[1].combo == 1 && g.seat[0].team == 2 && g.seat[1].team == 3 && g.seat[2].team == -1);
}

// The video's name: the room and the minute of a device recording, "<oda>-ozet-<YYYYMMDD-HHMM>.mp4"; a server replay's stem as it is.
TEST(p_ozet_file_name) {
  CHECK_EQ(su::file_name("20261216-212030_ali-in-odasi"), std::string("ali-in-odasi-ozet-20261216-2120.mp4"));
  CHECK_EQ(su::file_name("8125abcd"), std::string("8125abcd-ozet.mp4"));
  CHECK_EQ(su::file_name("a b/c"), std::string("a-b-c-ozet.mp4"));
  CHECK_EQ(su::file_name(""), std::string("mac-ozet.mp4"));
}

// The decisive moment of a row: the last change of its best-scored event (a tie: the later one); the zoom follows who did it and to whom.
TEST(p_ozet_row_decisive_and_focus) {
  using hl::Event;
  std::vector<Event> ev(3);
  ev[0].kind = hl::Kind::MultiKill;
  ev[0].first = ev[0].last = hl::Key{7, 1000};
  ev[0].seat = 0, ev[0].seats = 0x03, ev[0].victims = 0x02, ev[0].score = 2;
  ev[1].kind = hl::Kind::MultiKill;
  ev[1].first = hl::Key{7, 1010}, ev[1].last = hl::Key{7, 1030};
  ev[1].seat = 0, ev[1].seats = 0x0D, ev[1].victims = 0x0C, ev[1].score = 5;
  ev[2].kind = hl::Kind::DoubleDeath;   // nobody did it: the seats in it
  ev[2].first = hl::Key{7, 2000}, ev[2].last = hl::Key{7, 2010};
  ev[2].seats = 0x30, ev[2].score = 5;
  hl::Key at;
  uint8_t focus = 0;
  CHECK(!hl::decisive_of(ev, {}, &at, &focus));
  CHECK(hl::decisive_of(ev, {0, 1}, &at, &focus) && at.n == 1030 && focus == 0x0D);
  CHECK(hl::decisive_of(ev, {0}, &at, &focus) && at.n == 1000 && focus == 0x03);
  CHECK(hl::decisive_of(ev, {1, 2}, &at, &focus) && at.n == 2010 && focus == 0x30);   // the same score: the later one
  CHECK(hl::decisive_of(ev, {9, 0}, &at, &focus) && at.n == 1000);                    // an index that is no event is passed over
}

// ── the app ─────────────────────────────────────────────────────────────────────────────────────────────────────────

namespace {

session::ReplayProgress at7(uint32_t n) {
  session::ReplayProgress p;
  p.started = p.key_valid = true;
  p.key_e = 7;
  p.key_n = n;
  p.sets = n;
  p.t_ms = uint32_t(double(n) * 1000.0 / hl::kSetsPerSecond);
  return p;
}

class OPlat final : public PlatformServices {
 public:
  double t = 100.0;
  Os os() const override { return Os::MacOs; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

struct ORig {
  test::Scratch dir;
  OPlat plat;
  std::unique_ptr<AppMachine> m;
  std::shared_ptr<session::ReplaySource> src;
  bool clip = true, auto_ana = false;
  explicit ORig(const std::string& name, bool clip_export = true, bool auto_analysis = false) : dir(name), clip(clip_export), auto_ana(auto_analysis) { boot(); }
  void boot() {
    m.reset();
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = std::string(64, 'a');
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = true;
    cfg.replay_analysis = true;
    cfg.auto_analysis = auto_ana;
    cfg.clip_export = clip;
    cfg.clip_dir = (dir.dir / "Movies").u8string();
    cfg.video_export = clip;
    AppServices svc;
    svc.platform = &plat;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ali"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  std::string make_replay(const std::string& file, const std::string& kind = "lan") {
    const fs::path d = dir.dir / "data" / "replays";
    fs::create_directories(d);
    const std::string path = test::S(d / file);
    replay::ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = kind;
    h.created_unix = 1792000000;
    h.local_slots = {0};
    h.players = {replay::ReplayPlayer{0, "Ali"}, replay::ReplayPlayer{1, "Veli"}, replay::ReplayPlayer{2, "Can"}};
    replay::RecorderSink s(path, h);
    s.identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
    session::ReplaySeedPoint p;
    p.ds_epoch = 7;
    p.next_n = 1;
    p.frame = 100;
    const std::string lc = "blt2-layerc-session 1\nnext_n 1\n", meta = "blt2-replay-meta 1\nconsumed 1\n";
    s.seed(p, {session::ReplayBlob{"melonds_state", std::vector<uint8_t>(4096, 0x5A)},
               session::ReplayBlob{"layerc_session", std::vector<uint8_t>(lc.begin(), lc.end())},
               session::ReplayBlob{"meta", std::vector<uint8_t>(meta.begin(), meta.end())}});
    for (uint32_t n = 1; n <= 9000; ++n) {
      session::ReplaySet st;
      st.ds_epoch = 7;
      st.n = n;
      st.frame = 100 + n;
      st.recv_bitmap = 7;
      st.data_len = 4;
      st.data = {uint8_t(n), 1, 2, 3, 0, 5, 6, 7, 8, 9, 10, 11};
      s.set(st);
    }
    return s.finish(true) ? path : std::string();
  }
  // an «Analiz» result: seat 0 hits both others at each of `at` (a multi kill: ★), and the game's card (seat 0 won 2 rounds)
  bool analyse(const std::string& path, const std::vector<uint32_t>& at_n, bool cards = true) {
    hl::AnalysisResult r;
    r.kind = hl::SourceKind::Device;
    r.content = replay::replay_content_id(path);
    r.replay_size = uint64_t(fs::file_size(fs::u8path(path)));
    for (uint32_t n : at_n)
      for (int victim : {1, 2})
        for (hl::Prim what : {hl::Prim::Kill, hl::Prim::Death}) {
          hl::PrimEv e;
          e.what = what;
          e.at = hl::Key{7, n};
          e.seat = int8_t(what == hl::Prim::Kill ? 0 : victim);
          e.other = int8_t(what == hl::Prim::Kill ? victim : 0);
          r.prims.push_back(hl::to_stored(e));
        }
    r.round_starts = {{7, 1}, {7, 4000}};
    r.end = {7, 9000};
    r.sets = r.updates = 9000;
    r.ended = true;
    if (cards) r.cards.push_back(card(3, {{{2, 6, 3, 0, 1, -1}}, {{0, 0, 0, 0, 0, -1}}, {{0, 0, 0, 0, 0, -1}}}));
    std::string why;
    return hl::analysis_save((dir.dir / "data" / "replay_analysis").u8string(), r, &why);
  }
  UiReplayEntry entry(const std::string& path) {
    m->apply(nav_action(AppState::Replays));
    tick();
    for (const UiReplayEntry& e : m->snapshot().replay.list.entries)
      if (e.path == path) return e;
    return UiReplayEntry{};
  }
  bool play_at(const std::string& path, uint32_t n) {
    m->apply(nav_action(AppState::Replays));
    tick();
    m->apply(make_action(UiActionKind::ReplayPlay, path));
    auto q = m->take_requests();
    if (!q.start_session || !q.start_session->replay_source) return false;
    src = q.start_session->replay_source;
    m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""}, session::SessionStats{});
    src->report(at7(n));
    tick();
    return true;
  }
  void summary(const std::string& target, int from, int value) {
    UiAction a = make_action(UiActionKind::ReplaySummary, target);
    a.value = value;
    a.index = from;
    m->apply(a);
  }
  bool saw(const std::string& name) {
    for (const AutoEvent& e : m->take_events())
      if (e.event == name) return true;
    return false;
  }
};
constexpr int kChoice = kVideoExportDialog | kVideoExportFramed | kVideoExportCaptions;

}  // namespace

// An analysed replay's row offers «Maç özeti» with what it will show; its window's Başla asks the host for one MP4 of the plan: the parts with
// their stories, the captions, the end card's winner and lines, the summary's name in the clips folder, its length.
TEST(p_ozet_app_row_offers_and_asks) {
  ORig r("ozet-row");
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(!path.empty());
  UiReplayEntry e = r.entry(path);
  CHECK(!e.analysed && e.ozet == -1);   // not analysed: no summary
  r.summary(path, 0, kChoice);
  CHECK(!r.m->take_requests().start_video_export.has_value());
  CHECK(r.analyse(path, {1500, 3000, 6000}));
  r.boot();
  e = r.entry(path);
  CHECK(e.analysed && e.ozet == 3 && e.ozet_stars == 3);
  CHECK(e.ozet_ms > 3000 && e.ozet_ms < 30000);   // three cuts (21 s) and the card
  r.summary(path, 0, kChoice);
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value());
  if (!q.start_video_export) return;
  const VideoExportRequest& v = *q.start_video_export;
  CHECK(v.clip.on && v.clip.summary && v.clip.jump && v.framed);
  CHECK_EQ(v.clip.parts.size(), size_t(3));
  CHECK(v.clip.stories.size() == 3 && v.clip.story_captions.size() == 3);
  CHECK_EQ(v.total_ms, e.ozet_ms);
  for (size_t i = 0; i < v.clip.stories.size() && i < v.clip.parts.size(); ++i) {
    const auto& p = v.clip.parts[i];
    const su::Story& st = v.clip.stories[i];
    CHECK(st.takes.size() == 1 && p.from_n == st.takes[0].from && p.to_n == st.takes[0].to && p.captions.empty());
    CHECK(st.beats.size() == 1 && st.beats[0].event.kind == hl::Kind::MultiKill && st.beats[0].event.victims == 0x06 && !st.log.empty());
    CHECK(p.to_n - p.from_n == kLead + kTail);
    CHECK_EQ(v.clip.story_captions[i].size(), size_t(1));
  }
  if (!v.clip.story_captions.empty() && !v.clip.story_captions[0].empty())
    CHECK_EQ(v.clip.story_captions[0][0].title, std::string("Tur 1 · Çift ölüm + Çoklu öldürme"));   // the list's own words
  CHECK(v.clip.card.winners == 0x01 && !v.clip.card.en && v.clip.card.title == "Kazanan" && v.clip.card.lines.size() == 3);
  CHECK(fs::u8path(v.out_path).parent_path() == r.dir.dir / "Movies");
  CHECK_EQ(fs::u8path(v.out_path).filename().u8string(), std::string("oda-ozet-20261025-1200.mp4"));
  CHECK(!v.fonts_dir.empty());
  // the card: a video card without «Tekrara dön»
  r.tick();
  const UiReplayExport x = r.m->snapshot().replay.list.export_job;
  CHECK(x.state == UiExportState::Running && x.clip && x.moments && !x.clip_resume);
}

// The same from the replay being watched (its highlights card): the playback ends for the job, «Tekrara dön» goes back to where it was.
TEST(p_ozet_app_from_the_player) {
  ORig r("ozet-player");
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(r.analyse(path, {1500, 3000, 6000}));
  CHECK(r.play_at(path, 2500));
  UiReplayPlayer pl = r.m->snapshot().replay.player;
  CHECK(pl.ozet == 3 && pl.ozet_stars == 3 && pl.ozet_ms > 0);
  r.summary("", 2, kChoice);
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value() && q.stop_session);
  if (q.start_video_export) CHECK(q.start_video_export->clip.summary && q.start_video_export->clip.parts.size() == 3);
}

// A replay whose analysis found nothing: «Öne çıkan an yok» on the row, no summary (a toast says why). An analysis of an older version
// (no cards): not analysed, so no summary until «Analiz» again; a device that cannot make videos: never.
TEST(p_ozet_app_not_offered) {
  {
    ORig r("ozet-none");
    const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
    CHECK(r.analyse(path, {}));
    UiReplayEntry e = r.entry(path);
    CHECK(e.analysed && e.ozet == 0);
    r.summary(path, 0, kChoice);
    CHECK(!r.m->take_requests().start_video_export.has_value());
    CHECK(r.saw("replay_summary_failed"));
  }
  {
    ORig r("ozet-novideo", false);
    const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
    CHECK(r.analyse(path, {1500}));
    CHECK_EQ(r.entry(path).ozet, -1);
    r.summary(path, 0, kChoice);
    CHECK(!r.m->take_requests().start_video_export.has_value());
  }
}

// The analysis after a match, by itself (desktops): a finished recording waits until the app is in the menus, runs with no card (the row says
// «Analiz ediliyor»), and the player's own action takes the emulator back at once (the file waits again). Off: nothing runs by itself.
TEST(p_ozet_app_auto_analysis) {
  {
    ORig r("ozet-auto-off");
    const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
    r.m->post_command("replay_auto_analysis " + path);
    for (int i = 0; i < 60; ++i) r.tick();
    CHECK(!r.m->take_requests().start_analysis.has_value());
  }
  ORig r("ozet-auto", true, true);
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  const std::string single = r.make_replay("20261025-130000_tek.blt2rep", "single");
  r.m->apply(nav_action(AppState::Replays));
  r.m->post_command("replay_auto_analysis " + single);   // a single-player file has no list: passed over
  r.m->post_command("replay_auto_analysis " + path);
  r.tick();
  CHECK(!r.m->take_requests().start_analysis.has_value());   // a few seconds after the match first
  std::optional<AnalysisRequest> started;
  for (int i = 0; i < 60 && !started; ++i) {
    r.tick();
    started = r.m->take_requests().start_analysis;
  }
  CHECK(started.has_value());
  if (!started) return;
  CHECK(started->replay_size == uint64_t(fs::file_size(fs::u8path(path))));
  UiFrameInput in = r.m->snapshot();
  CHECK(in.replay.list.analysis.state == UiAnalysisState::None);   // no card
  bool shown = false;
  for (const UiReplayEntry& e : in.replay.list.entries)
    if (e.path == path) shown = e.ozet_auto;
  CHECK(shown);
  // the player plays a replay: the job goes quietly (no toast, no card) and the file waits again
  const size_t toasts = r.m->snapshot().toasts.size();
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  auto q = r.m->take_requests();
  CHECK(q.cancel_analysis && q.start_session.has_value());
  CHECK_EQ(r.m->snapshot().toasts.size(), toasts);
  // its end: back in the menus, the job starts again by itself
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::Ended, -1, ""}, session::SessionStats{});
  r.m->apply(make_action(UiActionKind::ReplayExit));
  r.tick();
  r.m->apply(nav_action(AppState::Replays));
  started.reset();
  for (int i = 0; i < 80 && !started; ++i) {
    r.tick();
    started = r.m->take_requests().start_analysis;
  }
  CHECK(started.has_value());
  // it ends: no card, the row is analysed
  AnalysisReport done;
  done.state = AnalysisReport::State::Done;
  r.m->on_analysis(done);
  r.tick();
  CHECK(r.m->snapshot().replay.list.analysis.state == UiAnalysisState::None);
}
