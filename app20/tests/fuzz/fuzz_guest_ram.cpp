// app20/tests/fuzz/fuzz_guest_ram.cpp -- [SEC-4 r3] target guest_ram: the host code that reads the emulated main RAM
// every frame and follows the game's own pointers (session/v22_ram.*, session/karne_ram.*, session/auto_walk.*). The
// guest's RAM is written by the game, which reads what the other stations send (and, with a malicious replay or a
// guest-code bug, anything): every read must stay inside the buffer it is given, whatever the bytes and the size.
// The cartridge save image readers (read_save_profile, save_name_patch) run on the input as a save image too.
// Input: [u8 flags][u24 size cut]{[u8 anchor][u8 off][u8 n][n bytes]}*: patches at the game addresses the readers start
// from (or anywhere), into a zeroed 4 MiB RAM; pointer words aim inside and outside RAM.
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#include "fz.h"
#include "session/auto_walk.h"
#include "session/karne_ram.h"
#include "session/v22_ram.h"

namespace v22 = blt2::session::v22;
namespace karne = blt2::session::karne;
namespace walk = blt2::session::walk;

namespace {
constexpr uint32_t kBase = 0x02000000u;
const uint32_t kAnchors[] = {v22::kSceneCur,      v22::kScenePending,  v22::kWlWorkPtr,     v22::kSaveWorkPtr,
                             v22::kSlotKinds,     v22::kSlotTeams,     karne::kRules,       karne::kRoundsPlayed,
                             karne::kPlayerCount, karne::kSlotTable,   karne::kBombTable,   karne::kBlockPtr,
                             karne::kDecided,     karne::kStepsTable,  karne::kKillerTable, karne::kWinnersMask,
                             0x02100000u,         0x023FFF00u,         0x02000000u,         0x02200000u};

std::vector<uint8_t>& ram() {
  static std::vector<uint8_t> r(v22::kRamSize, 0);
  return r;
}

void check_writes(const std::vector<std::pair<uint32_t, uint16_t>>& w, uint32_t size) {
  for (const auto& x : w) FZ_CHECK("guest_ram", x.first >= kBase && x.first + 2 <= kBase + size);
}
}  // namespace

FZ_TARGET(guest_ram, 8 * 1024, nullptr) {
  std::vector<uint8_t>& r = ram();
  blt2::fz::Cursor c(data, size);
  const uint8_t flags = c.u8();
  uint32_t cut = uint32_t(c.u8()) | uint32_t(c.u8()) << 8 | uint32_t(c.u8()) << 16;
  const uint32_t sz = (flags & 1) ? std::min<uint32_t>(cut << 2, v22::kRamSize) : v22::kRamSize;
  std::vector<std::pair<uint32_t, size_t>> touched;
  int guard = 0;
  while (c.more() && ++guard < 256) {
    const uint8_t a = c.u8();
    const uint32_t anchor = (a & 0x80) ? (kBase + ((uint32_t(a & 0x7F) << 15) | (uint32_t(c.u8()) << 7)))
                                       : kAnchors[a % (sizeof kAnchors / sizeof kAnchors[0])];
    const uint32_t off = uint32_t(c.u8()) * 2;
    const blt2::fz::Bytes v = c.take(c.u8());
    const uint32_t at = (anchor - kBase + off) & (v22::kRamSize - 1);
    const size_t n = std::min<size_t>(v.size(), v22::kRamSize - at);
    std::memcpy(r.data() + at, v.data(), n);
    touched.emplace_back(at, n);
  }
  // a buffer of exactly `sz` bytes, so a read past it is a heap overflow under ASan
  std::vector<uint8_t> view;
  if (sz < v22::kRamSize) view.assign(r.begin(), r.begin() + sz);
  const uint8_t* m = sz < v22::kRamSize ? view.data() : r.data();
  (void)v22::read_ok(m, sz);
  (void)v22::read_round_ok(m, sz);
  (void)v22::read_guard(m, sz);
  blt2::UiTeams teams;
  v22::read_teams(m, sz, teams);
  const v22::ProfileRef p = v22::read_profile(m, sz);
  blt2::fz::note(p.valid);
  v22::NameUnits want{};
  for (size_t i = 0; i < want.size() - 1; ++i) want[i] = uint16_t('A' + i);
  check_writes(v22::profile_name_writes(m, sz, p, want), sz);
  v22::ProfileNamer namer;
  namer.configure(want, true);
  for (int k = 0; k < 3; ++k) check_writes(namer.step(m, sz), sz);
  karne::Tracker t;
  t.set_enabled(true);
  for (uint64_t f = 0; f < 4; ++f) t.update(m, sz, f);
  (void)t.view();
  (void)t.json();
  (void)walk::read_view(m, sz);
  // the input as a cartridge save image
  std::vector<uint8_t> sav(data, data + size);
  if (flags & 2) sav.resize(0x2000 + (size & 0xFF), 0);   // past both profile records
  (void)v22::read_save_profile(sav);
  (void)v22::save_name_patch(sav.data(), uint32_t(sav.size()), want);
  for (const auto& x : touched) std::memset(r.data() + x.first, 0, x.second);
}

FZ_SEEDS(guest_ram) {
  using blt2::fz::Bytes;
  std::vector<Bytes> out;
  // battle scene, 4 players, the slot table pointing into RAM, the WLWork and save-work pointers set
  Bytes b{0, 0, 0, 0};
  auto patch32 = [&](uint8_t anchor, uint8_t off, uint32_t v) {
    b.push_back(anchor);
    b.push_back(off);
    b.push_back(4);
    blt2::fz::put32(b, v);
  };
  patch32(0, 0, 0x18);
  patch32(1, 0, 0x24);
  patch32(2, 0, 0x02200000u);
  patch32(3, 0, 0x02200400u);
  b.insert(b.end(), {8, 0, 1, 4});
  for (uint8_t s = 0; s < 4; ++s) patch32(9, uint8_t(s * 2), 0x02210000u + s * 0x400);
  patch32(11, 0, 0x02139DC4u);
  // the save work S = 0x02200400: "HuBBP207" at S+8, the active record pointer S+0xFD0 = S+0x10
  b.insert(b.end(), {0x80 | 0x40, 8, 4, 8, 'H', 'u', 'B', 'B', 'P', '2', '0', '7'});
  b.insert(b.end(), {0x80 | 0x40, 0x27, 0x28, 4});
  blt2::fz::put32(b, 0x02200410u);
  out.push_back(b);
  Bytes c = b;
  c[0] = 3;
  c[1] = 0x00;
  c[2] = 0x40;
  c[3] = 0x02;   // a 2.25 MiB RAM view
  out.push_back(c);
  return out;
}
