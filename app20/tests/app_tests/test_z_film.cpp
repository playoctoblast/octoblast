// [3.7 Z-FILM] the match commentator in the films (docs/v37/Z-FILM.md, docs/v37/SPIKER_PROTOCOL.md): the list a server is given and its keys, the
// request and answer lines and the check of a text against the server's golden files, the kept lines, the match id of a device recording, the
// hand-over to the film's job, when and where the bubble comes up, and the whole asking with a server of the test's own. Synthetic names only.
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>

#include "app/app_api.h"
#include "app/json.h"
#include "app/replay/analysis.h"
#include "app/replay/direction.h"
#include "app/replay/replay_index.h"
#include "app/replay/replay_io.h"
#include "app/replay/server_replays.h"
#include "app/replay/spiker.h"
#include "own_key_fake.h"   // [3.7 Z-ANAHTAR]
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;
namespace hl = blt2::replay::hl;
namespace sp = blt2::replay::spiker;
namespace su = blt2::replay::summary;
using hl::Kind;
using hl::Prim;

namespace {

std::vector<std::string> golden(const char* name, const char* prefix) {
  std::vector<std::string> out;
  const std::string here = __FILE__;
  const size_t cut = here.rfind("app20/tests/");
  const std::string file = test::read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/" + name);
  for (size_t i = 0; i < file.size();) {
    size_t j = file.find('\n', i);
    if (j == std::string::npos) j = file.size();
    const std::string l = file.substr(i, j - i);
    i = j + 1;
    if (l.rfind(prefix, 0) == 0) out.push_back(l.substr(l.find_first_not_of(' ', std::strlen(prefix))));
  }
  return out;
}
const std::string kId(64, '5');
const std::string kMatch = [] {
  std::string s;
  while (s.size() < 64) s += "5f";
  return s;
}();

hl::PrimEv prim(Prim what, uint32_t n, int seat, int other = -1) { return hl::PrimEv{what, {7, n}, 0, 0, int8_t(seat), int8_t(other)}; }
hl::Event event(Kind kind, uint32_t first, uint32_t last, int seat = -1, int count = 1) {
  hl::Event e;
  e.kind = kind, e.first = {7, first}, e.last = {7, last}, e.seat = int8_t(seat), e.count = count;
  return e;
}
hl::Row row(int round, std::vector<hl::Event> ev, bool star = true, double score = 1) {
  hl::Row r;
  r.round = round, r.star = star, r.score = score, r.events = std::move(ev);
  for (const hl::Event& e : r.events) r.kinds.push_back(e.kind);
  return r;
}

}  // namespace

// ── the wire ──

TEST(z_film_requests_are_the_servers_golden_lines) {
  const std::vector<std::string> want = golden("lobby_spiker.txt", "REQ");
  CHECK_EQ(want.size(), size_t(3));
  if (want.size() != 3) return;
  CHECK_EQ(sp::get_line(kMatch), want[0]);
  std::vector<sp::Moment> m(5);
  m[0].g = 1, m[0].r = 2, m[0].n = 10412, m[0].s = 27, m[0].k = {4}, m[0].h = {{0, 3}}, m[0].f = {{1, 12}};
  m[1].g = 1, m[1].r = 2, m[1].n = 12930, m[1].s = 69, m[1].k = {16, 15}, m[1].h = {{8, 0}}, m[1].x = 5, m[1].c = 32, m[1].f = {{2, 3}, {14, 0}};
  m[2].g = 1, m[2].r = 4, m[2].n = 20511, m[2].s = 41, m[2].k = {4}, m[2].h = {{3, 0}};
  m[3].g = 1, m[3].r = 9, m[3].n = 44120, m[3].s = 9, m[3].k = {8}, m[3].o = 1, m[3].c = 64, m[3].f = {{6, 6}, {3, 6}};
  m[4].g = 1, m[4].r = 12, m[4].n = 60702, m[4].s = 88, m[4].k = {5}, m[4].x = 3, m[4].f = {{12, 31}};
  CHECK_EQ(sp::write_line(kMatch, m), want[1]);
  std::vector<std::string> keys;
  for (const sp::Moment& x : m) keys.push_back(x.key());
  CHECK(keys == (std::vector<std::string>{"g1r2d3", "g1r2d0", "g1r4d0", "g1r9k1", "g1r12x"}));   // spiker_keys.txt, its first line
  std::vector<sp::Moment> two(1);
  two[0].r = 1, two[0].n = 700, two[0].s = 5, two[0].k = {0, 11}, two[0].h = {{2, 6}, {2, 2}};
  CHECK_EQ(sp::write_line(kMatch, two), want[2]);
  ClientRequest q;
  q.kind = ClientRequest::Kind::Spiker, q.log_line = want[1];
  CHECK_EQ(to_json_line(q), want[1]);
  // the longest list there can be goes through (16 KiB), and one that would not is not sent
  std::vector<sp::Moment> big(sp::kMomentsMax);
  for (size_t i = 0; i < big.size(); ++i) {
    sp::Moment& x = big[i];
    x.g = 1, x.r = 10 + int(i), x.n = 1000000 + uint32_t(i), x.s = 999, x.k = {0, 1, 2, 3, 4, 5, 6, 7}, x.x = 7, x.o = 9, x.c = 255;
    for (int a = 0; a < 8; ++a) x.h.push_back({8, a}), x.f.push_back({11, 90 + a});
  }
  CHECK(!sp::write_line(kMatch, big).empty());
  for (sp::Moment& x : big) x.n = 4000000000u, x.f.assign(60, {11, 99});
  CHECK(sp::write_line(kMatch, big).empty());
}

TEST(z_film_the_check_of_a_text_is_the_servers) {
  const std::vector<std::string> names = {"Ali", "Dov", "ÇAĞLA", "ボン", "x_X", "P7"};
  int n = 0;
  for (const char* verdict : {"OK", "BAD"})
    for (const std::string& l : golden("spiker_check.txt", verdict)) {
      json::Value v;
      if (!json::parse(l, v, nullptr) || !v.is_string()) continue;   // (a lone surrogate the reader refuses is no text at all)
      ++n;
      const bool ok = sp::text_ok(v.as_string(), names);
      if (ok != (std::string(verdict) == "OK")) std::fprintf(stderr, "  %s %s\n", verdict, l.c_str());
      CHECK_EQ(ok, std::string(verdict) == "OK");
    }
  CHECK(n >= 30);
  CHECK(!sp::text_ok("Ali \xC3(", names) && !sp::text_ok("Ali \xED\xA0\x80", names) && !sp::text_ok(std::string("Ali\0x", 5), names));
}

TEST(z_film_answers_are_read_strictly) {
  const std::vector<std::string> r = golden("lobby_spiker.txt", "RESP");
  CHECK_EQ(r.size(), size_t(11));
  if (r.size() != 11) return;
  srep::List l;
  CHECK(srep::parse_list(r[0], 0, &l, nullptr) == srep::Err::None && l.spiker == 0);
  CHECK(srep::parse_list(r[1], 0, &l, nullptr) == srep::Err::None && l.spiker == 1);
  using K = sp::Answer::Kind;
  const std::vector<std::string> names = {"Ali", "Dov"};
  const auto kind = [&](const std::string& line) { return sp::parse_answer(line, kMatch, names).kind; };
  CHECK(kind(r[2]) == K::None && kind(r[4]) == K::Failed);
  const sp::Answer w = sp::parse_answer(r[3], kMatch, names);
  CHECK(w.kind == K::Writing && w.wait_ms == 2000);
  const sp::Answer a = sp::parse_answer(r[5], kMatch, names);
  CHECK(a.kind == K::Lines && a.lines.style == "kuru" && a.lines.lines.size() == 2);
  if (a.lines.lines.size() == 2) CHECK(a.lines.lines[0].k == "g1r2d3" && a.lines.lines[0].tr == "Dov'a kargo var. Gönderen: Ali." && a.lines.lines[1].en == "Return to sender. Dov kept the address.");
  CHECK(sp::parse_answer(r[6], kMatch, names).code == "SPIKER_OFF" && kind(r[6]) == K::Refused && kind(r[7]) == K::Refused && kind(r[8]) == K::NotFound && kind(r[9]) == K::Refused);
  // the app's own types carry the two answers as whole lines
  for (int i : {2, 3, 4, 5}) {
    ServerResponse x;
    CHECK(parse_response(r[size_t(i)], x, nullptr) && x.kind == ServerResponse::Kind::Spiker && x.raw == r[size_t(i)] && to_json_line(x) == r[size_t(i)]);
  }
  // hostile: another match, no object, a key of no form, too many, nonsense; an unknown state is "failed"
  CHECK(sp::parse_answer(r[5], kId, names).kind == K::Bad && kind("") == K::Bad && kind("[]") == K::Bad && kind("{\"SpikerLines\":7}") == K::Bad);
  const auto lines = [&](const std::string& items) { return "{\"SpikerLines\":{\"id\":\"" + kMatch + "\",\"v\":1,\"style\":\"kuru\",\"lines\":[" + items + "]}}"; };
  CHECK(kind(lines("{\"k\":\"../x\",\"tr\":\"a\",\"en\":\"a\"}")) == K::Bad && kind(lines("{\"k\":\"g1r1d1\",\"tr\":\"a\"}")) == K::Bad);
  std::string many;
  for (int i = 0; i < 65; ++i) many += std::string(i ? "," : "") + "{\"k\":\"g1r" + std::to_string(1 + i) + "x\",\"tr\":\"a\",\"en\":\"a\"}";
  CHECK(kind(lines(many)) == K::Bad);
  CHECK(kind("{\"SpikerState\":{\"id\":\"" + kMatch + "\",\"state\":\"later\"}}") == K::Failed);
  // a line that fails the check goes, the others stay; the first of a key counts
  const sp::Answer b = sp::parse_answer(lines("{\"k\":\"g1r1d1\",\"tr\":\"bak: www.ornek\",\"en\":\"a\"},{\"k\":\"g1r2x\",\"tr\":\"iyi\",\"en\":\"good\"},{\"k\":\"g1r2x\",\"tr\":\"iki\",\"en\":\"two\"}"), kMatch, names);
  CHECK(b.kind == K::Lines && b.lines.lines.size() == 1 && b.lines.lines[0].tr == "iyi");
  for (const char* k : {"g1r3d2", "g1r12x", "g2r9k1", "g64r99d7"}) CHECK(sp::key_ok(k));
  for (const char* k : {"", "g", "g0r1x", "g65r1x", "g1r100x", "g1r1d8", "g1r1k0", "g1r1x ", "g01r1x", "g1r1", "g1r1dd", "G1r1x"}) CHECK(!sp::key_ok(k));
}

// ── the list ──

TEST(z_film_the_list_comes_from_the_log) {
  sp::Match m;
  m.round_starts = {{7, 100}, {7, 3000}, {7, 6000}, {7, 9000}};
  m.round_games = {4, 4, 5, 5};   // two games of two rounds
  // round 1: a double death, one of them by nobody; round 2: a thief goes out; round 3: a scramble that starred by the talk; round 4: a kick duel
  m.prims = {prim(Prim::Death, 700, 5, 2),  prim(Prim::Death, 720, 1, -1),    prim(Prim::KeyTake, 3300, 3),  prim(Prim::Steal, 3300, 3), prim(Prim::Goal, 3420, 3),
             prim(Prim::KeyTake, 6100, 0),  prim(Prim::Steal, 6200, 1),       prim(Prim::Death, 9500, 6, 6)};
  const std::vector<hl::Row> rows = {row(1, {event(Kind::DoubleDeath, 700, 720)}), row(1, {event(Kind::KeyScramble, 1500, 1600, -1, 6)}, false), row(2, {event(Kind::StealExitLast, 3300, 3420, 3)}),
                                     row(3, {event(Kind::KeyScramble, 6100, 6200, -1, 7)}), row(4, {event(Kind::KickDuel, 9500, 9500, 6, 3)}), row(4, {event(Kind::Streak, 9400, 9500, 6, 3)})};
  m.rows = &rows;
  const std::vector<sp::Moment> v = sp::moments(m);
  CHECK_EQ(v.size(), size_t(4));   // the last row has the key of the one before it: only the first is sent
  if (v.size() != 4) return;
  CHECK(v[0].g == 1 && v[0].r == 1 && v[0].n == 720 && v[0].s == 10 && v[0].h == (std::vector<std::pair<int, int>>{{2, 5}, {8, 1}}) && v[0].x == -1 && v[0].key() == "g1r1d1");
  CHECK(v[1].g == 1 && v[1].r == 2 && v[1].x == 3 && v[1].h.empty() && v[1].key() == "g1r2x" && v[1].f == (std::vector<std::pair<int, int>>{{17, 1}, {12, 20}}));
  CHECK(v[2].g == 2 && v[2].r == 1 && v[2].o == 1 && v[2].key() == "g2r1k1" && v[2].f == (std::vector<std::pair<int, int>>{{6, 7}, {13, 1}}));   // [3.7 Z-ANAHTAR] seat 1 took the key: it has a name now (ZD2-R1)
  CHECK(v[3].g == 2 && v[3].r == 2 && v[3].h == (std::vector<std::pair<int, int>>{{6, 6}}) && v[3].f == (std::vector<std::pair<int, int>>{{11, 3}}) && v[3].row == 4);
  // no game numbers: one game; no log: nothing to say
  m.round_games.clear();
  CHECK_EQ(sp::moments(m)[2].key(), std::string("g1r3k1"));
  m.prims.clear();
  const auto none = sp::moments(m);
  CHECK(std::all_of(none.begin(), none.end(), [](const sp::Moment& x) { return x.h.empty() && x.x < 0; }));
  // more than 64: the best by the app's own rank stay, in the match's order
  std::vector<hl::Row> lots;
  m.round_starts.clear();
  for (int i = 0; i < 80; ++i) {
    const uint32_t n = uint32_t(1000 * (i + 1));
    m.round_starts.push_back({7, n - 500});
    m.prims.push_back(prim(Prim::Death, n, i % 8, 0));
    lots.push_back(row(i + 1, {event(Kind::TripleDeath, n, n)}, true, i < 16 ? 0.5 : 2));
  }
  m.rows = &lots;
  const auto best = sp::moments(m);
  CHECK(best.size() == 64 && best.front().r == 17 && best.back().r == 80 && !sp::write_line(kId, best).empty());
}

TEST(z_film_facts_come_from_the_scene) {
  sp::Match m;
  m.round_starts = {{7, 100}};
  // seat 2 stole the key, is killed by seat 0 four tiles from the exit; seat 4 stands on it, seat 5 beside it; the key stays where it fell
  m.prims = {prim(Prim::KeyTake, 500, 2), prim(Prim::Steal, 500, 2), prim(Prim::Death, 700, 2, 0)};
  hl::Scene s;
  s.at = {7, 700}, s.alive = 0b110001, s.cpu = 0b100000, s.holders = 0b100, s.door_x = 7, s.door_y = 10;
  s.x = {1, -1, 7, -1, 7, 8, -1, -1}, s.y = {2, -1, 6, -1, 10, 10, -1, -1};
  m.scenes = {s};
  std::vector<hl::Row> rows = {row(1, {event(Kind::ThiefKilled, 500, 700, 0)})};
  m.rows = &rows;
  auto has = [&](int code, int value) {
    const auto v = sp::moments(m);
    return !v.empty() && std::find(v[0].f.begin(), v[0].f.end(), std::pair<int, int>{code, value}) != v[0].f.end();
  };
  CHECK(has(14, 2) && has(13, 2) && has(5, 1) && has(2, 4) && has(1, 10) && has(3, 4) && has(15, 2) && has(8, 3));
  CHECK((sp::moments(m)[0].f.front() == std::pair<int, int>{8, 3}));   // ruling 464: how many are left, always and first
  CHECK_EQ(int(sp::moments(m)[0].c), 0b100000);
  m.scenes[0].alive |= 0b100;   // the card counted him a few pictures before he falls: he is not one of those who are left
  CHECK(has(8, 3));
  m.scenes[0].alive &= uint8_t(~0b100);
  CHECK(!has(17, 0) && !has(17, 2));                // three are left and the log ends: nobody knows what became of the round
  m.prims.push_back(prim(Prim::Death, 900, 5, 4));
  CHECK(has(17, 0));
  m.prims.pop_back();
  m.scenes[0].alive = 0;
  CHECK(has(17, 2) && has(8, 0));
  m.scenes[0].alive = 0b110001;
  hl::Scene steal;                                  // the picture of the steal: seat 6 had the key right before
  steal.at = {7, 500}, steal.alive = 0b1110101, steal.holders = 0b1000000;
  m.scenes.insert(m.scenes.begin(), steal);
  CHECK(has(18, 6));
  m.scenes[0].holders = 0b1000010;                  // two had one
  CHECK(!has(18, 6) && !has(18, 1));
  m.scenes.erase(m.scenes.begin());
  m.prims.push_back(prim(Prim::KeyTake, 760, 4));   // somebody has it a second later
  CHECK(!has(5, 1) && has(14, 2));
  m.scenes[0].door_x = m.scenes[0].door_y = -1;     // the exit under its brick: nobody knows where it is
  CHECK(!has(2, 4) && !has(3, 4) && !has(15, 2));
  m.scenes[0].holders = 0;                          // he had no key
  CHECK(!has(14, 2) && !has(13, 2));
  m.scenes.clear();                                 // an analysis of the build before
  CHECK(sp::moments(m)[0].f.empty() && sp::moments(m)[0].c == 0);
}

TEST(z_film_rounds_won_are_only_said_when_nothing_is_missing) {
  sp::Match m;
  m.round_starts = {{7, 100}, {7, 1000}, {7, 2000}};
  m.round_games = {4, 4, 4};
  m.prims = {prim(Prim::Goal, 900, 3), prim(Prim::Goal, 1900, 3), prim(Prim::Death, 2500, 3, 1), prim(Prim::Death, 2510, 2, 1), prim(Prim::Goal, 2900, 1)};
  const std::vector<hl::Row> rows = {row(3, {event(Kind::DoubleDeath, 2500, 2510, 1)})};
  m.rows = &rows;
  hl::GameCard c;
  c.game = 4, c.players = 8, c.key_mode = true, c.rounds = 3;
  c.seat[3].wins = 2, c.seat[1].wins = 1;
  m.cards = {c};
  m.whole = true;
  const auto said = [&] {
    std::vector<int> v;
    const auto all = sp::moments(m);
    for (const auto& p : all[0].f)
      if (p.first == 19) v.push_back(p.second);
    return v;
  };
  CHECK(said() == (std::vector<int>{200, 302}));   // the two who fell, before this round
  m.whole = false;
  CHECK(said().empty());                           // a recording that began in the middle
  m.whole = true, m.cards[0].seat[0].wins = 1;
  CHECK(said().empty());                           // a round was won that the log has no exit of
  m.cards[0].seat[0].wins = 0, m.cards[0].key_mode = false;
  CHECK(said().empty());
  m.cards[0].key_mode = true, m.round_games = {3, 3, 4};
  CHECK(said().empty());                           // the first round of a game
}

// ── the analysis' scenes ──

TEST(z_film_the_analysis_keeps_the_scenes) {
  hl::SceneWatch w;
  UiKarne k;
  k.game = 3, k.n_players = 3, k.round_open = true, k.key_mode = true;
  UiRamSnapshot ram;
  ram.valid = true, ram.n_players = 3;
  for (int q = 0; q < 3; ++q) {
    auto& p = ram.slot[size_t(q)];
    p.valid = true, p.x = int16_t(16 + 32 * q), p.y = 48, p.kind = q == 2 ? RamKind::Cpu : RamKind::Human;
  }
  session::ram_view::ExitField f;
  f.map = true, f.column = 5, f.row = 6;
  hl::Scene s;
  uint32_t n = 100;
  for (int i = 0; i < 40; ++i) CHECK(!w.update(k, ram, f, {7, n++}, &s));
  k.key_holders = 2;
  CHECK(!w.update(k, ram, f, {7, n++}, &s));
  k.key_holders = 0;   // it falls on the tick that counts the death
  k.seat[1].deaths = 1;
  ram.slot[1].alive = false, ram.slot[1].dying = true;
  ram.slot[0].kind = RamKind::Cpu;   // one read that says so is not enough
  CHECK(w.update(k, ram, f, {7, 500}, &s));
  CHECK(s.at.n == 500 && s.alive == 0b101 && s.cpu == 0b100 && s.holders == 0b10 && s.door_x == 5 && s.door_y == 6 && s.x[1] == 2 && s.y[1] == 1);
  CHECK(!w.update(k, ram, f, {7, 501}, &s));
  f.solid[6 * session::ram_view::ExitField::kColumns + 5] = true;   // under its brick
  k.seat[0].goals = 1;
  CHECK(w.update(k, ram, f, {7, 502}, &s) && s.door_x == -1);
  k = UiKarne{};       // another game starts from zero: that is no event
  k.game = 4;
  CHECK(!w.update(k, ram, f, {7, 503}, &s));
  hl::AnalysisResult r, q;
  r.content = kId, r.replay_size = 5, r.round_starts = {{7, 1}, {7, 400}}, r.round_games = {3, 3}, r.scenes = {s, s};
  r.scenes[1].at.n = 900;
  std::string why;
  const std::vector<uint8_t> b = hl::analysis_encode(r);
  CHECK(hl::analysis_decode(b, &q, &why) && q.scenes == r.scenes && q.round_games == r.round_games);
  for (size_t cut = 1; cut < 80; ++cut) CHECK(!hl::analysis_decode(std::vector<uint8_t>(b.begin(), b.end() - std::ptrdiff_t(cut)), &q, &why));
  std::swap(r.scenes[0], r.scenes[1]);   // never back in time
  CHECK(!hl::analysis_decode(hl::analysis_encode(r), &q, &why) && why.rfind("scene", 0) == 0);
  r.scenes = {s}, r.scenes[0].x[3] = 15;
  CHECK(!hl::analysis_decode(hl::analysis_encode(r), &q, &why));
}

// ── the kept lines ──

TEST(z_film_lines_are_kept_with_the_replay) {
  test::Scratch sc("zfilm-store");
  const std::string dir = (sc.dir / "replay_spiker").u8string(), a(64, 'a'), b(64, 'b');
  sp::Lines l, q;
  l.id = kId, l.style = "kuru", l.lines = {{"g1r1d1", "Ali \"yine\" geldi", "Ali's back"}, {"g1r2x", "Çıktı.", "Out."}};
  std::string why;
  CHECK(sp::save(dir, a, 100, l, &why) && sp::save(dir, b, 200, l, &why) && !sp::save(dir, "../x", 1, l, &why));
  CHECK(sp::load(dir, a, 100, &q) && q.lines == l.lines && q.style == "kuru" && q.id == kId);
  CHECK(!sp::load(dir, a, 101, &q) && !sp::load(dir, std::string(64, 'c'), 100, &q));
  test::write_file(fs::u8path(dir) / (a + ".json.tmp"), "x");
  test::write_file(fs::u8path(dir) / "notes.txt", "mine");
  CHECK_EQ(sp::prune(dir, {200}), 2);
  CHECK(!sp::load(dir, a, 100, &q) && sp::load(dir, b, 200, &q) && fs::exists(fs::u8path(dir) / "notes.txt"));
  test::write_file(fs::u8path(sp::path_of(dir, b)), "{\"format\":\"blt2-spiker 1\",\"replay_size\":200,\"lines\":[{\"k\":\"g1r1d1\"}]}");
  CHECK(!sp::load(dir, b, 200, &q));
  CHECK(sp::drop(dir, b) && !sp::drop(dir, b) && !sp::drop(dir, "x"));
}

// ── the match id ──

namespace {
struct Rec {
  std::vector<std::string> names = {"Ali", "Veli", "Can"};
  uint32_t first = 1, sets = 700, hole = 0;
  std::string kind = "internet";
  int blocks = 1;
  uint32_t taken = 0;   // the last seat is taken at this set only (0: everybody is there from the start)
};
std::string record(const fs::path& dir, const std::string& name, const Rec& c) {
  fs::create_directories(dir);
  const std::string path = test::S(dir / name);
  replay::ReplayHeader h;
  h.room_name = "Oda", h.room_kind = c.kind, h.created_unix = 1792000000, h.local_slots = {0};
  for (size_t i = 0; i < c.names.size(); ++i) h.players.push_back(replay::ReplayPlayer{int(i), c.names[i]});
  replay::RecorderSink s(path, h);
  s.identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
  std::vector<uint8_t> state(20000, 0x5A);
  for (int k = 0; k < c.blocks; ++k) {   // the battle setup block: eight entries of 0x24, the members, the rule, the seed
    const size_t at = 5000 + 1000 * size_t(k);
    std::fill(state.begin() + long(at), state.begin() + long(at) + 0x128, uint8_t(0));
    for (size_t a = 0; a < c.names.size(); ++a)
      for (size_t i = 0; i < c.names[a].size() && i < 10; ++i) state[at + 0x24 * a + 2 + 2 * i] = uint8_t(c.names[a][i]);
    state[at + 0x120] = uint8_t((1u << c.names.size()) - 1);
    state[at + 0x122] = 0x44, state[at + 0x123] = 0x36, state[at + 0x124] = uint8_t(0xD3 + k), state[at + 0x125] = 0xA8;
  }
  session::ReplaySeedPoint p;
  p.ds_epoch = 7, p.next_n = c.first, p.frame = 100;
  const std::string lc = "blt2-layerc-session 1\nnext_n 1\n", meta = "blt2-replay-meta 1\nconsumed 1\n";
  s.seed(p, {session::ReplayBlob{"melonds_state", state}, session::ReplayBlob{"layerc_session", std::vector<uint8_t>(lc.begin(), lc.end())},
             session::ReplayBlob{"meta", std::vector<uint8_t>(meta.begin(), meta.end())}});
  const auto seats = [&](size_t n) {
    std::vector<replay::SeatEntry> v;
    for (size_t i = 0; i < n; ++i) v.push_back({uint8_t(i), uint8_t(i), c.names[i]});
    s.seats(v);
  };
  if (c.taken) seats(c.names.size() - 1);
  for (uint32_t n = c.first; n <= c.sets; ++n) {
    if (c.taken && n == c.taken) seats(c.names.size());
    if (n == c.hole) continue;
    session::ReplaySet st;
    st.ds_epoch = 7, st.n = n, st.frame = 100 + n, st.recv_bitmap = 7, st.data_len = 4;
    st.data = {uint8_t(n), 1, 2, 3, 0, 5, 6, 7, 8, 9, 10, 11};
    s.set(st);
  }
  return s.finish(true) ? path : std::string();
}
}  // namespace

// The hash itself is checked against the real server (tools/spiker_film_gate.py: a match of two apps, its recordings and the server's id)
TEST(z_film_a_device_recording_knows_its_match_id) {
  test::Scratch sc("zfilm-id");
  Rec c;
  const auto ids = [&](const Rec& x, const char* name) { return sp::match_ids(record(sc.dir, name, x)); };
  const sp::MatchIds a = ids(c, "a.blt2rep");
  CHECK(a.epoch == 7 && a.ids.size() == 1 && srep::id_valid(a.ids.empty() ? "" : a.ids[0]));
  Rec d = c;
  d.first = 3, d.sets = 4000;   // the same match recorded by another station, longer
  CHECK(ids(d, "b.blt2rep").ids == a.ids);
  Rec two = c;
  two.blocks = 2;   // an earlier match's block is still in the memory: both are asked for
  CHECK_EQ(ids(two, "c.blt2rep").ids.size(), size_t(2));
  Rec bad = c;
  bad.first = 65;
  CHECK(ids(bad, "d.blt2rep").ids.empty());   // came in later
  bad = c, bad.sets = 663 - 1;
  CHECK(ids(bad, "e.blt2rep").ids.empty());   // too short to be stored anywhere
  bad = c, bad.hole = 300;
  CHECK(ids(bad, "f.blt2rep").ids.empty());
  bad = c, bad.blocks = 0;
  CHECK(ids(bad, "g.blt2rep").ids.empty());
  bad = c, bad.kind = "single";
  CHECK(ids(bad, "h.blt2rep").ids.empty());
  CHECK(sp::match_ids((sc.dir / "none.blt2rep").u8string()).ids.empty());
}

// ── the hand-over ──

TEST(z_film_the_job_waits_no_longer_than_it_may) {
  using Clock = std::chrono::steady_clock;
  const auto ms = [](Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); };
  std::atomic<bool> cancel{false};
  {   // the lines come while it waits
    sp::Box b;
    CHECK(!b.settled() && !b.waiting());
    std::thread t([&] {
      while (!b.waiting()) std::this_thread::yield();
      b.settle({{"g1r1x", "a", "b"}});
    });
    CHECK_EQ(b.take(cancel).size(), size_t(1));
    t.join();
    b.settle({});
    CHECK(b.settled() && !b.late() && b.take(cancel).size() == 1);   // one film keeps what it has
  }
  {   // nobody answers: the time is up, and what comes later is the next film's
    sp::Box b(0.15);
    const auto t = Clock::now();
    CHECK(b.take(cancel).empty() && ms(t) >= 140 && ms(t) < 5000 && b.late());
    b.settle({{"g1r1x", "a", "b"}});
    CHECK(b.take(cancel).empty());
  }
  {   // İptal is heard at once
    sp::Box b;
    std::thread t([&] {
      while (!b.waiting()) std::this_thread::yield();
      cancel = true;
    });
    const auto t0 = Clock::now();
    CHECK(b.take(cancel).empty() && ms(t0) < 5000 && !b.late());
    t.join();
  }
}

// ── when and where ──

namespace {
struct Film {
  su::Film film;
  su::Story story;
  explicit Film(double y) {
    su::Moment m;
    m.at = {7, 1000}, m.start = {7, 700}, m.end = {7, 1180}, m.star = true, m.round = 1, m.first = 1, m.last = 2400, m.score = 3;
    hl::Event e = event(Kind::ThrowKill, 1000, 1000, 0);
    e.seats = 0b11, e.victims = 0b10;
    m.events = {e};
    m.log = {prim(Prim::Kill, 1000, 0, 1), prim(Prim::Death, 1000, 1, 0)};
    story = su::stories({m}, {7, 2400}).front();
    film.start = {0};
    for (uint32_t n = story.takes[0].from + 1; n <= story.takes[0].to; ++n) {
      su::Source s;
      s.set = n;
      s.ram.valid = true, s.ram.n_players = 2;
      for (int q = 0; q < 2; ++q) {
        auto& p = s.ram.slot[size_t(q)];
        p.valid = true, p.x = int16_t(q ? 150 : 100), p.y = int16_t(y + 8);
      }
      if (n >= 1000) s.ram.slot[1].alive = false, s.ram.slot[1].dying = true;
      if (n > 1060) s.ram.slot[1].visible = false;
      film.src.push_back(s);
    }
  }
};
const std::function<su::Area(bool)> kBand = [](bool up) { return up ? su::Area{4, 8, 250, 56} : su::Area{4, 330, 250, 378}; };
}  // namespace

TEST(z_film_the_bubble_comes_after_the_event_and_stays_out_of_its_way) {
  for (size_t look = 0; look < 4; ++look)
    for (double y : {60., 192., 340.}) {
      const Film f(y);
      const su::Edit e = su::direct(f.film, f.story, su::look_of(look, 9, f.story));
      CHECK(su::told(f.story, e) == (std::vector<int>{0}));
      const su::Bubble b = su::bubble(f.film, f.story, e, {0, 1000, 0b10, 0b11}, kBand);
      CHECK(b.on() && !e.hits.empty());
      if (!b.on()) continue;
      CHECK_EQ(b.from, e.hits[0].video + su::kBubbleAfter);   // never before the event: the joke would give it away
      CHECK(b.lit - b.from >= su::kBubbleMin && e.frames[size_t(b.lit - 1)].light == 1);   // two seconds before the picture goes dark
      CHECK(b.to == int(e.frames.size()));   // to the end of the scene
      if (y > 300) CHECK(b.upper && !b.event);
      if (y < 200) CHECK(!b.upper && !b.event);
    }
}

TEST(z_film_no_bubble_without_two_seconds) {
  Film f(100);
  while (f.film.src.back().set > 1030) f.film.src.pop_back();   // the match ends half a second after the event
  const su::Edit e = su::direct(f.film, f.story, su::look_of(0, 9, f.story));
  CHECK(!su::bubble(f.film, f.story, e, {0, 1000, 0b10, 0b11}, kBand).on());
  const Film g(100);
  const su::Edit h = su::direct(g.film, g.story, su::look_of(0, 9, g.story));
  CHECK(!su::bubble(g.film, g.story, h, {1, 1000, 0b10, 0b11}, kBand).on());   // a moment the film does not tell
  const su::Bubble late = su::bubble(g.film, g.story, h, {0, 1020, 0b10, 0b11}, kBand);   // its last event is after the one the camera is at
  CHECK(!late.on() || late.from > su::bubble(g.film, g.story, h, {0, 1000, 0b10, 0b11}, kBand).from);
}

TEST(z_film_two_moments_of_a_story_take_turns) {
  const auto on = [](int from, int to) { su::Bubble b; b.from = from, b.to = to, b.lit = to; return b; };
  su::Edit e;
  e.titles = {0, 500};   // the second moment's part begins at picture 500
  // told() order: the last one standing (moment 1) tells more than what came before it (moment 0)
  const std::vector<su::About> about = {{1, 0, 0, 0}, {0, 0, 0, 0}};
  std::vector<su::Bubble> b = {on(700, 1000), on(200, 1000)};
  su::share(e, about, &b);
  CHECK(b[0].from == 700 && b[0].to == 1000 && b[1].from == 200 && b[1].to == 500);   // the first goes where the second's part begins
  b = {on(700, 1000), on(450, 1000)};   // its part is nearly over: up to the other's bubble
  su::share(e, about, &b);
  CHECK(b[1].from == 450 && b[1].to == 700);
  b = {on(500, 1000), on(450, 1000)};   // no time for both: the one that tells more
  su::share(e, about, &b);
  CHECK(b[0].on() && b[0].to == 1000 && !b[1].on());
  b = {on(200, 1000), on(560, 1000)};   // the higher one first: it makes room when it can be read ...
  su::share(e, {{0, 0, 0, 0}, {1, 0, 0, 0}}, &b);
  CHECK(b[0].to == 500 && b[1].on() && b[1].from == 560);
  b = {on(480, 1000), on(560, 1000)};   // ... and keeps its place when not
  su::share(e, {{0, 0, 0, 0}, {1, 0, 0, 0}}, &b);
  CHECK(b[0].on() && b[0].to == 1000 && !b[1].on());
}

// ── the whole asking ──

namespace {

// the internet server: a script of answers, one line in, one line out
class Server final : public LobbyClient {
 public:
  std::recursive_mutex mu;
  std::vector<std::string> got;
  std::function<std::string(const std::string&)> say;   // "" = no connection
  int offers = 1;                                       // ReplayList's "spiker" (0: a server without it)
  LobbyResult request(const std::string&, int, const ClientRequest& q, int) override {
    std::lock_guard<std::recursive_mutex> g(mu);
    const std::string line = to_json_line(q);
    if (line.find("Replays") != std::string::npos || line.find("Spiker") != std::string::npos) got.push_back(line);
    LobbyResult r;
    std::string a;
    if (q.kind == ClientRequest::Kind::ListReplays)
      a = "{\"ReplayList\":{\"items\":[],\"page\":0,\"more\":false,\"total\":0,\"upload\":true" + std::string(offers ? ",\"spiker\":" + std::to_string(offers) : "") + "}}";
    else if (q.kind == ClientRequest::Kind::Spiker && say) a = say(line);
    r.ok = !a.empty() && parse_response(a, r.response, nullptr);
    return r;
  }
  size_t count(const char* what) {
    std::lock_guard<std::recursive_mutex> g(mu);
    return size_t(std::count_if(got.begin(), got.end(), [&](const std::string& l) { return l.find(what) != std::string::npos; }));
  }
  std::string id_of(const std::string& line) { return line.substr(line.find("\"id\":\"") + 6, 64); }
  std::string lines(const std::string& line, const std::string& items = "{\"k\":\"g1r1d1\",\"tr\":\"Veli yine yerde.\",\"en\":\"Veli is down again.\"}") {
    return "{\"SpikerLines\":{\"id\":\"" + id_of(line) + "\",\"v\":1,\"style\":\"kuru\",\"lines\":[" + items + "]}}";
  }
  std::string state(const std::string& line, const char* s) { return "{\"SpikerState\":{\"id\":\"" + id_of(line) + "\",\"state\":\"" + s + "\",\"wait_ms\":1000}}"; }
};

struct Rig {
  test::Scratch dir;
  Server server;
  struct Plat final : PlatformServices {
    double t = 100;
    Os os() const override { return Os::MacOs; }
    double now_s() const override { return t; }
    std::string local_ip() const override { return "10.0.0.83"; }
    void open_folder(const std::string&) override {}
    void open_fix(FixKind) override {}
    void set_clipboard(const std::string&) override {}
    std::string display_path(const std::string& p) const override { return p; }
  } plat;
  std::vector<AutoEvent> ev;
  std::unique_ptr<AppMachine> m;
  std::string path;
  std::shared_ptr<test::own_key::FakeSystem> own;   // [3.7 Z-ANAHTAR] the player's own key; null = this device has none
  explicit Rig(const std::string& name, Rec rec = {}) : dir(name) {
    rec.sets = 9000;
    path = record(data() / "replays", "20261025-120000_oda.blt2rep", rec);
    boot();
  }
  fs::path data() const { return dir.dir / "data"; }
  void boot(bool with_server = true) {
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = data().u8string();
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = std::string(64, 'a');
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = cfg.replay_analysis = cfg.clip_export = cfg.video_export = true;
    cfg.clip_dir = (dir.dir / "Movies").u8string();
    cfg.free_space = [](const std::string&) { return int64_t(500) * 1000000000; };
    AppServices svc;
    svc.platform = &plat;
    svc.lobby_client = &server;
    cfg.own_key = own;
    m.reset();
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ali"));
    if (with_server) m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  }
  bool analyse() {   // round 1: Ali kills both others with a throw each; nothing else
    hl::AnalysisResult r;
    r.content = replay::replay_content_id(path);
    r.replay_size = uint64_t(fs::file_size(fs::u8path(path)));
    for (int v : {1, 2})
      for (const hl::PrimEv& e : {prim(Prim::Kill, 1500, 0, v), prim(Prim::Death, 1500, v, 0)}) r.prims.push_back(hl::to_stored(e));
    r.round_starts = {{7, 1}, {7, 4000}};
    r.round_games = {1, 1};
    r.end = {7, 9000}, r.sets = r.updates = 9000, r.ended = true;
    std::string why;
    return hl::analysis_save((data() / "replay_analysis").u8string(), r, &why);
  }
  void tick(int n = 1, double step = 0.1) {
    for (; n > 0; --n) {
      m->tick(plat.t += step);
      for (AutoEvent& e : m->take_events()) ev.push_back(std::move(e));
    }
  }
  std::optional<VideoExportRequest> film(int extra = kVideoExportCaptions | kVideoExportSpiker) {
    ev.clear();
    m->apply(make_action(UiActionKind::ReplaySummary, path, video_export_value(DisplayFilter::Standard, false) | extra));
    tick();
    return m->take_requests().start_video_export;
  }
  std::string step() const {   // the last thing the commentator's side said
    for (auto e = ev.rbegin(); e != ev.rend(); ++e)
      if (e->event == "spiker") return e->detail_json;
    return {};
  }
  bool ended(const VideoExportRequest& q) {   // ticks until the lines are settled
    for (int i = 0; i < 600; ++i) {
      tick(1, 0.25);
      if (q.clip.spiker.box->settled()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
  }
  size_t lines(const VideoExportRequest& q) {
    std::atomic<bool> no{false};
    return q.clip.spiker.box->take(no).size();
  }
  void done() {
    VideoExportReport d;
    d.state = VideoExportReport::State::Done;
    m->on_video_export(d);
    m->apply(make_action(UiActionKind::ReplayExportClose));
    tick(3);
  }
  bool kept() const { return fs::exists(data() / "replay_spiker" / (replay::replay_content_id(path) + ".json")); }
};

}  // namespace

TEST(z_film_first_film_asks_the_second_does_not) {
  Rig r("zfilm-first");
  CHECK(!r.path.empty() && r.analyse());
  int gets = 0;
  r.server.say = [&](const std::string& l) {
    if (l.find("SpikerWrite") != std::string::npos) return r.server.state(l, "writing");
    return ++gets == 1 ? r.server.state(l, "none") : gets == 2 ? r.server.state(l, "writing") : r.server.lines(l);
  };
  auto q = r.film();
  CHECK(q && q->clip.spiker.box);
  if (!q || !q->clip.spiker.box) return;
  CHECK(q->clip.spiker.of.size() == q->clip.stories.size() && q->clip.spiker.of[0].size() == 1);
  const auto& a = q->clip.spiker.of[0][0];
  CHECK(a.key == "g1r1d1" && a.last == 1500 && a.fallen == 0b110 && a.seats == 0b111 && !q->clip.spiker.en);
  CHECK(r.m->snapshot().replay.list.export_job.spiker);   // the card says why it may take longer
  CHECK(r.ended(*q));
  CHECK_EQ(r.lines(*q), size_t(1));
  CHECK(!r.m->snapshot().replay.list.export_job.spiker);
  CHECK(r.step().find("\"step\":\"lines\"") != std::string::npos && r.kept());
  CHECK(r.server.count("SpikerWrite") == 1 && r.server.count("SpikerGet") == 3 && r.server.count("ListReplays") == 1);
  // the list is numbers and the id, no name
  for (const std::string& l : r.server.got) CHECK(l.find("Ali") == std::string::npos && l.find("Veli") == std::string::npos);
  r.done();
  // the next film, without any server at all: the same lines from the disk
  const size_t asked = r.server.got.size();
  r.boot(false);
  q = r.film();
  CHECK(q && q->clip.spiker.box && q->clip.spiker.box->settled() && r.lines(*q) == 1 && r.server.got.size() == asked);
  CHECK(r.step().find("\"step\":\"stored\"") != std::string::npos);
  r.done();
  // the replay deleted: its lines go too
  r.m->apply(make_action(UiActionKind::ReplayDelete, r.path));
  CHECK(fs::is_empty(r.data() / "replay_spiker"));
}

TEST(z_film_whatever_goes_wrong_is_todays_film) {
  struct Case {
    const char* name;
    std::function<std::string(Server&, const std::string&)> say;
    const char* why;
    int offers;
  };
  const Case cases[] = {
      {"older", [](Server&, const std::string&) { return std::string("{\"LeftRoom\":{}}"); }, "no commentator", 0},
      {"unknown", [](Server&, const std::string&) { return std::string("{\"Error\":{\"message\":\"x\",\"code\":\"SPIKER_NOT_FOUND\"}}"); }, "not on the server", 1},
      {"off", [](Server&, const std::string&) { return std::string("{\"Error\":{\"message\":\"x\",\"code\":\"SPIKER_OFF\"}}"); }, "SPIKER_OFF", 1},
      {"limit", [](Server&, const std::string&) { return std::string("{\"Error\":{\"message\":\"x\",\"code\":\"SPIKER_LIMIT\"}}"); }, "SPIKER_LIMIT", 1},
      {"busy", [](Server&, const std::string&) { return std::string("{\"Error\":{\"message\":\"x\",\"code\":\"SPIKER_BUSY\"}}"); }, "SPIKER_BUSY", 1},
      {"failed", [](Server& s, const std::string& l) { return s.state(l, "failed"); }, "failed", 1},
      {"gone", [](Server&, const std::string&) { return std::string(); }, "no answer", 1},
      {"gone-later", [](Server& s, const std::string& l) { return s.count("Spiker") > 2 ? std::string() : s.state(l, "writing"); }, "no answer", 1},
      {"empty", [](Server& s, const std::string& l) { return s.lines(l, ""); }, "no line passed", 1},
      {"ugly", [](Server& s, const std::string& l) { return s.lines(l, "{\"k\":\"g1r1d1\",\"tr\":\"http://ornek\",\"en\":\"a\"}"); }, "no line passed", 1},
      {"other", [](Server& s, const std::string& l) { std::string x = s.lines(l); return x.replace(x.find("\"id\":\"") + 6, 64, kId); }, "cannot be read", 1},
      {"forgets", [](Server& s, const std::string& l) { return s.state(l, "none"); }, "not taken", 1},
  };
  for (const Case& c : cases) {
    Rig r(std::string("zfilm-") + c.name);
    CHECK(r.analyse());
    r.server.offers = c.offers;
    r.server.say = [&](const std::string& l) {   // (the lock is the request's own)
      return c.say(r.server, l);
    };
    auto q = r.film();
    CHECK(q && q->clip.spiker.box);
    if (!q || !q->clip.spiker.box) continue;
    const bool ok = r.ended(*q) && r.lines(*q) == 0 && !r.kept() && r.step().find(c.why) != std::string::npos;
    if (!ok) std::fprintf(stderr, "  case %s: %s\n", c.name, r.step().c_str());
    CHECK(ok);
    if (c.offers == 0) CHECK_EQ(r.server.count("Spiker"), size_t(0));   // a server that does not know the requests is never sent one
    CHECK(r.m->snapshot().toasts.empty());                               // no message: it is simply today's film
  }
}

TEST(z_film_off_and_nothing_to_say) {
  Rig r("zfilm-off");
  CHECK(r.analyse());
  CHECK(r.m->snapshot().replay.list.video_spiker);   // on at the first start
  auto q = r.film(kVideoExportCaptions);             // the switch off: not a word to the server, and remembered
  CHECK(q && !q->clip.spiker.box && q->clip.spiker.of.empty() && r.server.got.empty());
  CHECK(!r.m->snapshot().replay.list.video_spiker);
  r.done();
  r.boot();
  CHECK(!r.m->snapshot().replay.list.video_spiker);
  q = r.film(kVideoExportSpiker);                    // «Yazılar» off, «Spiker» on
  CHECK(q && q->clip.spiker.box && q->clip.story_captions.empty() && r.m->snapshot().replay.list.video_spiker);
  // no server address: at once without lines
  Rig n("zfilm-noserver");
  n.boot(false);
  n.m->apply(make_action(UiActionKind::SaveServerAddress, ""));
  CHECK(n.analyse());
  q = n.film();
  CHECK(q && q->clip.spiker.box);
  // a recording that began in the middle of the match has no id: nothing is asked
  Rec late;
  late.first = 100;
  Rig l("zfilm-late", late);
  CHECK(l.analyse());
  l.server.say = [&](const std::string& x) { return l.server.lines(x); };
  q = l.film();
  CHECK(q && q->clip.spiker.box && l.ended(*q) && l.lines(*q) == 0 && l.server.got.empty() && l.step().find("no match id") != std::string::npos);
}

// [3.7 Z-ANAHTAR] the server's lines first; only where it cannot write, the player's own key; without one, today's film (ruling 457)
namespace {
std::string own_answer(const char* tr = "Veli yine yerde.", const char* s = "") {
  return "{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\"{\\\"lines\\\":[{\\\"k\\\":\\\"g1r1d1\\\",\\\"s\\\":\\\"" + std::string(s) +
         "\\\",\\\"tr\\\":\\\"" + tr + "\\\",\\\"en\\\":\\\"Down again.\\\"}]}\"}]}";
}
void give_key(Rig* r, OwnKeyReply a) {
  r->own = std::make_shared<test::own_key::FakeSystem>();
  r->own->kept = test::own_key::kKey;
  r->own->answers = {std::move(a)};
}
}  // namespace

TEST(z_anahtar_film_the_own_key_writes_where_the_server_cannot) {
  using test::own_key::http;
  struct Case {
    const char* name;
    std::function<std::string(Server&, const std::string&)> say;
    int offers;
    bool own;
  };
  for (const Case& c : {Case{"unknown", [](Server&, const std::string&) { return std::string("{\"Error\":{\"message\":\"x\",\"code\":\"SPIKER_NOT_FOUND\"}}"); }, 1, true},
                        Case{"limit", [](Server&, const std::string&) { return std::string("{\"Error\":{\"message\":\"x\",\"code\":\"SPIKER_LIMIT\"}}"); }, 1, true},
                        Case{"older", [](Server&, const std::string&) { return std::string("{\"LeftRoom\":{}}"); }, 0, true},
                        Case{"gone", [](Server&, const std::string&) { return std::string(); }, 1, true},
                        Case{"failed", [](Server& s, const std::string& l) { return s.state(l, "failed"); }, 1, false},   // Claude was asked already: no use to pay for the same again
                        Case{"has", [](Server& s, const std::string& l) { return s.lines(l); }, 1, false}}) {
    Rig r(std::string("zanahtar-") + c.name);
    give_key(&r, http(200, own_answer()));
    r.boot();
    CHECK(r.analyse());
    r.server.offers = c.offers;
    r.server.say = [&](const std::string& l) { return c.say(r.server, l); };
    auto q = r.film();
    CHECK(q && q->clip.spiker.box);
    if (!q || !q->clip.spiker.box) continue;
    CHECK(r.ended(*q));
    if (r.own->posts() != size_t(c.own)) std::fprintf(stderr, "  case %s: %s\n", c.name, r.step().c_str());
    CHECK_EQ(r.own->posts(), size_t(c.own));
    CHECK_EQ(r.lines(*q), size_t(std::string(c.name) != "failed"));
    CHECK_EQ(r.step().find("\"step\":\"own\"") != std::string::npos, c.own);
    if (!c.own) continue;
    CHECK(r.kept() && r.m->snapshot().toasts.empty());
    CHECK(r.own->asks.back().body.find("Veli") != std::string::npos);        // the names go to Claude ...
    for (const std::string& l : r.server.got) CHECK(l.find("Veli") == std::string::npos && l.find("yerde") == std::string::npos && l.find("INVENTED") == std::string::npos);   // ... and neither they, nor the lines, nor the key to our server
    r.done();
    const size_t asked = r.server.got.size();                                // the next film: the kept lines, nobody is asked, nobody is paid
    q = r.film();
    CHECK(q && r.lines(*q) == 1 && r.server.got.size() == asked && r.own->posts() == 1 && r.step().find("\"step\":\"stored\"") != std::string::npos);
    // the planted key is in no file of the app
    for (const auto& f : fs::recursive_directory_iterator(r.dir.dir))
      if (f.is_regular_file()) CHECK(test::read_file(f.path()).find("INVENTED") == std::string::npos);
    for (const AutoEvent& e : r.ev) CHECK(e.detail_json.find("INVENTED") == std::string::npos);
  }
}

TEST(z_anahtar_film_no_server_no_match_id_and_errors) {
  using test::own_key::http;
  {   // no server address at all
    Rig r("zanahtar-noserver");
    give_key(&r, http(200, own_answer("Ali attı, Veli yattı.", "P2")));
    r.boot(false);
    r.m->apply(make_action(UiActionKind::SaveServerAddress, ""));
    CHECK(r.analyse());
    auto q = r.film();
    CHECK(q && q->clip.spiker.box && r.ended(*q) && r.lines(*q) == 1 && r.server.got.empty() && r.own->posts() == 1);
    r.done();
  }
  {   // a recording that began in the middle of the match: the server cannot know it, the own key can write it
    Rec late;
    late.first = 100;
    Rig r("zanahtar-late", late);
    give_key(&r, http(200, own_answer()));
    r.boot();
    CHECK(r.analyse());
    auto q = r.film();
    CHECK(q && q->clip.spiker.box && r.ended(*q) && r.lines(*q) == 1 && r.server.got.empty() && r.own->posts() == 1);
  }
  for (int status : {401, 402, 529}) {   // the film is today's, and the player is told why
    Rig r("zanahtar-err" + std::to_string(status));
    give_key(&r, http(status, "{}", "60"));
    r.boot(false);
    r.m->apply(make_action(UiActionKind::SaveServerAddress, ""));
    CHECK(r.analyse());
    auto q = r.film();
    CHECK(q && q->clip.spiker.box && r.ended(*q) && r.lines(*q) == 0 && !r.kept() && r.own->posts() == 1);
    const auto t = r.m->snapshot().toasts;
    CHECK(t.size() == 1 && t[0].text.tr.rfind("Spiker: ", 0) == 0 && t[0].wrap);
  }
  {   // the page is there but no key: exactly today's film, nobody is told anything
    Rig r("zanahtar-nokey");
    give_key(&r, http(200, own_answer()));
    r.own->kept.clear();
    r.boot(false);
    r.m->apply(make_action(UiActionKind::SaveServerAddress, ""));
    CHECK(r.analyse());
    auto q = r.film();
    CHECK(q && r.ended(*q) && r.lines(*q) == 0 && r.own->asks.empty() && r.m->snapshot().toasts.empty() && r.step().find("no server") != std::string::npos);
  }
}

TEST(z_anahtar_film_cancelled_and_finished_first) {
  using test::own_key::http;
  for (bool cancelled : {true, false}) {
    Rig r(cancelled ? "zanahtar-cut" : "zanahtar-slow");
    give_key(&r, http(200, own_answer()));
    r.own->hang = true;
    r.boot(false);
    r.m->apply(make_action(UiActionKind::SaveServerAddress, ""));
    CHECK(r.analyse());
    auto q = r.film();
    CHECK(q && q->clip.spiker.box);
    for (int i = 0; i < 2000 && r.own->in_call == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK_EQ(int(r.own->in_call), 1);
    VideoExportReport d;
    d.state = cancelled ? VideoExportReport::State::Cancelled : VideoExportReport::State::Done;
    r.m->on_video_export(d);
    r.tick(3);
    CHECK(q->clip.spiker.box->settled());
    if (!cancelled) {   // the film was faster than Claude: the request is paid for, its lines are the next film's
      r.own->hang = false;
      for (int i = 0; i < 2000 && !r.kept(); ++i) {
        r.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    } else {
      for (int i = 0; i < 100; ++i) {
        r.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    CHECK_EQ(r.kept(), !cancelled);
    CHECK_EQ(r.own->posts(), size_t(1));
  }
}

// (ZD2-R1) nobody dies and nobody leaves: the ones who took the key from each other are named, the last thief first, each once
TEST(z_anahtar_a_key_scramble_names_who_fought) {
  sp::Match m;
  m.round_starts = {{7, 100}};
  m.prims = {prim(Prim::Steal, 400, 6), prim(Prim::Steal, 500, 2), prim(Prim::Steal, 560, 4), prim(Prim::Steal, 600, 2), prim(Prim::Steal, 900, 5)};
  hl::Scene s;
  s.at = {7, 600}, s.alive = 0b1110101, s.holders = 0b10000;
  m.scenes = {s};
  std::vector<hl::Row> rows = {row(1, {event(Kind::KeyScramble, 500, 600, -1, 3)})};
  m.rows = &rows;
  auto v = sp::moments(m);
  CHECK(v.size() == 1 && v[0].key() == "g1r1k1" && v[0].h.empty());
  if (v.size() != 1) return;
  std::vector<std::pair<int, int>> thieves;
  for (const auto& f : v[0].f)
    if (f.first == 13) thieves.push_back(f);
  CHECK((thieves == std::vector<std::pair<int, int>>{{13, 2}, {13, 4}}));   // not seat 6 before it, not seat 5 after it
  CHECK(std::find(v[0].f.begin(), v[0].f.end(), std::pair<int, int>{18, 4}) != v[0].f.end());
  m.prims.push_back(prim(Prim::Death, 610, 0, 2));                          // somebody dies in it: the hit names the seats, as before
  rows[0].events[0].last.n = 620;
  v = sp::moments(m);
  CHECK(v.size() == 1 && !v[0].h.empty() && std::none_of(v[0].f.begin(), v[0].f.end(), [](const auto& f) { return f.first == 13; }));
}

TEST(z_anahtar_the_speakers_name_is_the_one_of_the_moment) {
  using S = VideoExportRequest::Clip::Spiker;
  S s;
  s.names = {"Ali", "Veli", "", "Can"};
  s.computer = "bilgisayar";
  S::Moment m;
  m.cpu = 0b1000;
  CHECK(s.speaker(m, 1) == "Veli" && s.speaker(m, 2) == "bilgisayar" && s.speaker(m, 3) == "bilgisayar" && s.speaker(m, -1).empty() && s.speaker(m, 8).empty());
  // the server's line with a speaker, kept and read again; a wrong seat costs only the name
  const std::string id = kMatch;
  sp::Answer a = sp::parse_answer("{\"SpikerLines\":{\"id\":\"" + id + "\",\"v\":1,\"style\":\"magdur\",\"lines\":[{\"k\":\"g1r1d1\",\"s\":3,\"tr\":\"Bana mı?\",\"en\":\"Me?\"},{\"k\":\"g1r2x\",\"s\":9,\"tr\":\"Olur.\",\"en\":\"Fine.\"},"
                                  "{\"k\":\"g1r3x\",\"s\":\"P1\",\"tr\":\"Peki.\",\"en\":\"Okay.\"}]}}", id, {});
  CHECK(a.lines.lines.size() == 3 && a.lines.lines[0].s == 3 && a.lines.lines[1].s == -1 && a.lines.lines[2].s == -1);
  test::Scratch d("zanahtar-speaker");
  sp::Lines back;
  CHECK(sp::save(d.dir.u8string(), kId, 5, a.lines, nullptr) && sp::load(d.dir.u8string(), kId, 5, &back) && back.lines == a.lines.lines);
}

// H-498: a computer played the seat, a person took it later: he is not named for what happened before
TEST(z_film_who_a_seat_was_is_asked_at_the_moment) {
  sp::Match m;
  m.round_starts = {{7, 100}, {7, 3000}};
  m.prims = {prim(Prim::Death, 700, 5, 0), prim(Prim::Death, 3700, 5, 0)};
  std::vector<hl::Row> rows = {row(1, {event(Kind::KickKill, 700, 700, 0)}), row(2, {event(Kind::KickKill, 3700, 3700, 0)})};
  m.rows = &rows;
  hl::Scene a, b;
  a.at = {7, 700}, a.cpu = 0b100000, b.at = {7, 3700};
  m.scenes = {a, b};
  CHECK(sp::cpus(m, rows[0]) == 0b100000 && sp::cpus(m, rows[1]) == 0 && sp::moments(m)[0].c == 0b100000 && sp::moments(m)[1].c == 0);
  m.scenes.clear();   // a device recording without an analysis: its own seat chunks say it
  CHECK_EQ(int(sp::cpus(m, rows[0])), 0);
  m.held = {{{0, 0}, 0b1}, {{7, 2990}, 0b100001}};
  CHECK(sp::cpus(m, rows[0]) == 0b100000 && sp::cpus(m, rows[1]) == 0);
  // the film's requests carry it, and its captions say "CPU"
  Rec c;
  c.taken = 4100;
  Rig r("zfilm-taken", c);
  CHECK(r.analyse());
  auto q = r.film();
  CHECK(q && q->clip.story_captions.size() == 1);
  if (!q || q->clip.story_captions.size() != 1) return;
  const auto& cap = q->clip.story_captions[0][0];
  CHECK(cap.cpu == 0b100 && cap.names.find("CPU") != std::string::npos && cap.names.find("Can") == std::string::npos && cap.names.find("Veli") != std::string::npos);
}
