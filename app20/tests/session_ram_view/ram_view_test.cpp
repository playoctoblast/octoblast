// app20/tests/session_ram_view/ram_view_test.cpp -- ram_view::read against recorded RAM (U3 A1).
//
// Synthetic cases always run (guards: ROM key, RAM size, n range, pointer range/alignment, +0x58/+0x59/+0x5B/+0x1C8,
// death from the object, kind only for slot < n). The recorded cases need BLT2_RAM_RECORDINGS = a folder with the
// extracted docs/evidence/u3/ram/recordings_runA.tar.xz (ROM-derived RAM ranges: local only, never in git); without
// it they are skipped. Expected values = docs/evidence/u3/ram/r2_tags_p1_death.txt (independent Python reading).
#include "session/session_api.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using blt2::UiRamSnapshot;
namespace rv = blt2::session::ram_view;

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static void w8(std::vector<uint8_t>& r, uint32_t a, uint8_t v) { r[a & 0x3FFFFF] = v; }
static void w16(std::vector<uint8_t>& r, uint32_t a, uint16_t v) { w8(r, a, uint8_t(v)); w8(r, a + 1, uint8_t(v >> 8)); }
static void w32(std::vector<uint8_t>& r, uint32_t a, uint32_t v) { w16(r, a, uint16_t(v)); w16(r, a + 2, uint16_t(v >> 16)); }

// a battle with n bombers: objects at 0x0227D900 + 0x300 * s
static std::vector<uint8_t> battle(int n) {
  std::vector<uint8_t> r(0x400000, 0);
  w8(r, 0x021375F4, uint8_t(n));
  for (int s = 0; s < 8; ++s) {
    const uint32_t p = 0x0227D900u + 0x300u * uint32_t(s);
    if (s < n) w32(r, 0x02137584u + 4u * uint32_t(s), p);
    w8(r, p + 0x58, 1); w8(r, p + 0x59, 1); w8(r, p + 0x5B, uint8_t(s + 1)); w16(r, p + 0x1C8, uint16_t(s));
    w16(r, p + 0x04, uint16_t(8 + 16 * s)); w16(r, p + 0x06, uint16_t(8 + 16 * s));
    w8(r, p + 0x0C, 1); w16(r, p + 0x1CA, 1); w8(r, p + 0x1CC, s < 2 ? 1 : 2);
  }
  w32(r, 0x0210DCFC, 0x02300000); w8(r, 0x02300000 + 0x12E, 1);
  return r;
}

static void synthetic() {
  UiRamSnapshot o;
  auto r = battle(8);
  CHECK(rv::read(r.data(), uint32_t(r.size()), true, o));
  CHECK(o.valid && o.n_players == 8 && o.own_slot == 1);
  CHECK(o.slot[3].x == 8 + 48 + 8 && o.slot[3].y == 8 + 48 + 24);
  CHECK(o.slot[0].kind == blt2::RamKind::Human && o.slot[5].kind == blt2::RamKind::Cpu);
  CHECK(o.slot[5].hud_row == 1 && o.slot[5].hud_col == 1 && o.slot[2].hud_row == 0 && o.slot[2].hud_col == 2);
  CHECK(!rv::read(r.data(), uint32_t(r.size()), false, o) && !o.valid);           // unknown ROM
  CHECK(!rv::read(r.data(), 0x200000, true, o));                                    // wrong RAM size
  CHECK(!rv::read(nullptr, 0x400000, true, o));
  { auto q = r; w8(q, 0x021375F4, 1); CHECK(!rv::read(q.data(), 0x400000, true, o)); }
  { auto q = r; w8(q, 0x021375F4, 9); CHECK(!rv::read(q.data(), 0x400000, true, o)); }
  { auto q = r; w32(q, 0x02137584 + 8, 0x021FFFFC); CHECK(!rv::read(q.data(), 0x400000, true, o)); }   // below range
  { auto q = r; w32(q, 0x02137584 + 8, 0x02400000); CHECK(!rv::read(q.data(), 0x400000, true, o)); }   // above range
  { auto q = r; w32(q, 0x02137584 + 8, 0x0227DE02); CHECK(!rv::read(q.data(), 0x400000, true, o)); }   // unaligned
  const uint32_t p2 = 0x0227D900u + 0x600u;
  { auto q = r; w8(q, p2 + 0x58, 0); CHECK(!rv::read(q.data(), 0x400000, true, o)); }
  { auto q = r; w8(q, p2 + 0x59, 2); CHECK(!rv::read(q.data(), 0x400000, true, o)); }
  { auto q = r; w8(q, p2 + 0x5B, 2); CHECK(!rv::read(q.data(), 0x400000, true, o)); }
  { auto q = r; w16(q, p2 + 0x1C8, 7); CHECK(!rv::read(q.data(), 0x400000, true, o)); }
  { // death from the object: state 6 = dying (dim), +0x0C = 0 = hidden; the alive ARRAY is never read
    auto q = r; w16(q, p2 + 0x1CA, 6);
    CHECK(rv::read(q.data(), 0x400000, true, o) && o.slot[2].dying && !o.slot[2].alive && o.slot[2].visible);
    w8(q, p2 + 0x0C, 0);
    CHECK(rv::read(q.data(), 0x400000, true, o) && !o.slot[2].visible && !o.slot[2].alive);
    auto a = r; w8(a, 0x021375FA + 2, 0);   // alive array 0 alone (verifier run B glitch): still alive
    CHECK(rv::read(a.data(), 0x400000, true, o) && o.slot[2].alive);
  }
  { // n = 3: slots 3..7 untouched (their setup kind byte reads 2 for empty slots -> must stay Unknown)
    auto q = battle(3);
    CHECK(rv::read(q.data(), 0x400000, true, o) && o.n_players == 3);
    CHECK(o.slot[2].valid && !o.slot[3].valid && o.slot[4].kind == blt2::RamKind::Unknown);
    CHECK(o.own_slot == 1);
  }
  { auto q = r; w32(q, 0x0210DCFC, 0); CHECK(rv::read(q.data(), 0x400000, true, o) && o.own_slot == 0); }
}

// recorded run A, round 2, snapshots 24 / 30 / 40 (P1 hit and gone)
static bool recorded(const std::string& dir) {
  std::ifstream mj(dir + "/rec_r2.json");
  if (!mj) return false;
  std::stringstream ss; ss << mj.rdbuf();
  const std::string m = ss.str();
  std::vector<std::pair<uint32_t, uint32_t>> ranges;   // "ranges": [[a, len], ...] (pretty-printed JSON)
  {
    const size_t b = m.find("\"ranges\""), e = m.find("\"snaps\"");
    std::vector<uint32_t> nums;
    for (size_t i = b; i < e && i < m.size(); ++i) {
      if (m[i] >= '0' && m[i] <= '9') {
        char* end = nullptr;
        nums.push_back(uint32_t(std::strtoul(m.c_str() + i, &end, 10)));
        i = size_t(end - m.c_str());
      }
    }
    for (size_t i = 0; i + 1 < nums.size(); i += 2) ranges.push_back({nums[i], nums[i + 1]});
  }
  CHECK(ranges.size() == 3);
  struct Exp { int snap; int x[8], y[8], active[8], state[8]; };
  // docs/evidence/u3/ram/r2_tags_p1_death.txt (raw +0x04/+0x06; the read adds +8/+24)
  const Exp exp[] = {
    {24, {28, 40, 8, 216, 200, 200, 232, 43}, {200, 136, 300, 8, 136, 328, 232, 8}, {1, 1, 1, 1, 1, 1, 1, 1}, {1, 1, 1, 2, 1, 0, 1, 2}},
    {30, {28, 40, 8, 216, 200, 200, 232, 43}, {200, 136, 300, 8, 136, 328, 232, 8}, {1, 1, 1, 1, 1, 1, 1, 1}, {6, 1, 1, 2, 1, 0, 1, 2}},
    {40, {28, 40, 8, 216, 200, 200, 232, 43}, {200, 136, 300, 8, 136, 328, 232, 8}, {0, 1, 1, 1, 1, 1, 1, 1}, {6, 1, 1, 2, 1, 0, 1, 2}},
  };
  int valid_snaps = 0, total = 0;
  for (int i = 0; i < 64; ++i) {
    std::ifstream b(dir + "/rec_r2_" + std::to_string(i) + ".bin", std::ios::binary);
    if (!b) break;
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(b)), std::istreambuf_iterator<char>());
    std::vector<uint8_t> ram(0x400000, 0);
    size_t off = 0;
    for (auto [a, l] : ranges) {
      if (off + l > raw.size()) break;
      std::memcpy(&ram[a & 0x3FFFFF], raw.data() + off, l);
      off += l;
    }
    UiRamSnapshot o;
    const bool ok = rv::read(ram.data(), 0x400000, true, o);
    ++total;
    if (ok) ++valid_snaps;
    for (const Exp& e : exp) {
      if (e.snap != i) continue;
      CHECK(ok && o.n_players == 8);
      for (int s = 0; s < 8; ++s) {
        CHECK(o.slot[size_t(s)].x == e.x[s] + 8 && o.slot[size_t(s)].y == e.y[s] + 24);
        CHECK(o.slot[size_t(s)].visible == (e.active[s] != 0));
        CHECK(o.slot[size_t(s)].dying == (e.state[s] == 6));
        CHECK(o.slot[size_t(s)].alive == (e.active[s] != 0 && e.state[s] != 6));
      }
    }
  }
  std::printf("recorded r2: %d snapshots, %d with a valid table\n", total, valid_snaps);
  CHECK(total >= 41);
  return true;
}

// [3.7 P-OZET3] the round's exit and the tile map around it (synthetic: a wall on the right and below, one brick, the exit's bit)
static void exits() {
  std::vector<uint8_t> r(0x400000, 0);
  w8(r, 0x02137479, 6), w8(r, 0x0213747A, 7);
  const auto tile = [&](int x, int y, uint8_t v) { w8(r, 0x0227A860u + 2u * uint32_t(18 * y + x), v); };
  rv::ExitField f;
  CHECK(!rv::read_exit(r.data(), 0x400000, false, f) && f.column == -1);
  CHECK(!rv::read_exit(r.data(), 0x200000, true, f));
  CHECK(rv::read_exit(r.data(), 0x400000, true, f) && f.column == 6 && f.row == 7 && !f.map && !f.covered());   // no map there: the tile alone
  for (int y = 0; y < 21; ++y) tile(15, y, 1);
  for (int x = 0; x < 15; ++x) tile(x, 21, 1);
  tile(3, 2, 2), tile(1, 1, 1), tile(5, 5, 4);
  CHECK(rv::read_exit(r.data(), 0x400000, true, f) && !f.map);   // the exit's bit is not on the exit's tile: not believed
  tile(6, 7, 0x22);
  CHECK(rv::read_exit(r.data(), 0x400000, true, f) && f.map && f.covered());
  tile(6, 7, 0x20);
  CHECK(rv::read_exit(r.data(), 0x400000, true, f) && f.map && !f.covered());
  CHECK(f.solid[2 * 15 + 3] && f.solid[1 * 15 + 1] && !f.solid[5 * 15 + 5] && !f.solid[0]);
  w8(r, 0x02137479, 15);
  CHECK(!rv::read_exit(r.data(), 0x400000, true, f) && f.column == -1 && !f.map);
}

int main() {
  synthetic();
  exits();
  const char* d = std::getenv("BLT2_RAM_RECORDINGS");
  if (d && *d) {
    if (!recorded(d)) { std::fprintf(stderr, "BLT2_RAM_RECORDINGS=%s: rec_r2.json not found\n", d); ++g_fail; }
  } else {
    std::printf("recorded cases skipped (BLT2_RAM_RECORDINGS unset)\n");
  }
  std::printf("session_ram_view: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
