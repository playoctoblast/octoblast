// app20/session/ram_view.cpp -- the in-match RAM read for the overlay (U3 A1; docs/U3_PLAN.md 2.2, docs/U3_RAM.md 5a
// with the verifier's two corrections, docs/evidence/u3/ramverify/).
//
// Read-only: ~60 byte loads from the ARM9 main RAM right after the frame, never a write, never a cached object
// address. Every guard of U3_PLAN 2.2 is applied each frame; any failure -> out.valid = false (no tags that frame).
// [v22-s1] plus the 16 team-setting bytes (U3_RAM_V22.md 5) into out.teams, on every screen.
#include "session/session_api.h"
#include "session/v22_ram.h"   // [v22-s1] V22-TEAMS: the team bytes, read on every screen

namespace blt2::session::ram_view {

namespace {
// EU YB2P addresses (keyed on the ROM hash by the caller: rom_known)
constexpr uint32_t kSlotTable = 0x02137584u;   // 8 x u32 -> bomber object
constexpr uint32_t kPlayerCount = 0x021375F4u; // u8, 2..8 in a battle
constexpr uint32_t kWlWorkPtr = 0x0210DCFCu;   // u32 -> WLWork (rooms / party)
constexpr uint32_t kWlOwnAid = 0x12Eu;         // WLWork + 0x12E: own aid (= own slot)
constexpr uint32_t kWlLobbyTable = 0x2CCu, kWlLobbyEntry = 0x1Eu;   // [3.7 X-GIRIS] the MB lobby's table: entry + 0 == 1 = in (spect_session.cpp)
constexpr uint32_t kRoundEndTimer = 0x02139DD0u; // u16: 0 until the round is decided, then 959 (bomb_owner_20261107 REPORT s.4)
constexpr uint32_t kExitTile = 0x02137479u;    // u8 column 0..14, u8 row 0..20 of the round's exit in the key modes (docs/v37/P-OZET3.md)
// [3.7 P-OZET3] the round's live tile map: u16 per tile, 18 per row (read out of the two private recordings, docs/v37/P-OZET3.md)
constexpr uint32_t kTileMap = 0x0227A860u;
constexpr int kTileMapWidth = 18;
constexpr uint16_t kTileStone = 0x01, kTileBrick = 0x02, kTileExit = 0x20;
constexpr uint32_t kObjLo = 0x02200000u, kObjHi = 0x02400000u;   // object pointer range (exclusive end)

struct Ram {
  const uint8_t* p;
  uint32_t mask;
  uint8_t u8(uint32_t a) const { return p[a & mask]; }
  uint16_t u16(uint32_t a) const { return uint16_t(u8(a) | (u8(a + 1) << 8)); }
  uint32_t u32(uint32_t a) const { return uint32_t(u16(a)) | (uint32_t(u16(a + 2)) << 16); }
};
}  // namespace

bool read(const uint8_t* ram, uint32_t ram_size, bool rom_known, UiRamSnapshot& out) {
  out = UiRamSnapshot{};
  // 4 MiB DS main RAM (mask 0x3FFFFF) only; anything else is not the console this table belongs to
  if (!rom_known || !ram || ram_size != 0x400000u) return false;
  v22::read_teams(ram, ram_size, out.teams);   // [v22-s1] menus, Results and battle alike (not gated by `valid`)
  const Ram r{ram, ram_size - 1u};
  if (const uint32_t wlw = r.u32(kWlWorkPtr); v22::ram_pointer(wlw)) {   // [3.7 X-GIRIS] not gated by `valid`
    out.wl_phase = r.u8(wlw + 0x12Fu);
    out.wl_comm = r.u8(wlw + 0x131u);
  }
  const int n = r.u8(kPlayerCount);
  if (n < 2 || n > kMaxPlayers) return false;   // not in a battle (another overlay's code sits here)
  for (int s = 0; s < n; ++s) {
    const uint32_t p = r.u32(kSlotTable + 4u * uint32_t(s));
    if (p < kObjLo || p >= kObjHi || (p & 3u)) return false;
    if (r.u8(p + 0x58) != 1 || r.u8(p + 0x59) != 1 || r.u8(p + 0x5B) != uint8_t(s + 1) || r.u16(p + 0x1C8) != uint16_t(s))
      return false;
    UiRamSlot& o = out.slot[size_t(s)];
    o.valid = true;
    o.x = int16_t(int16_t(r.u16(p + 0x04)) + 8);    // stacked 256x384 picture (U3_RAM 3.3)
    o.y = int16_t(int16_t(r.u16(p + 0x06)) + 24);
    const uint16_t state = r.u16(p + 0x1CA);        // 6 = dying / dead
    const bool shown = r.u8(p + 0x0C) != 0;         // 0 once the death animation is over
    o.dying = state == 6;
    o.visible = shown;
    o.alive = !o.dying && shown;                    // death from the OBJECT, never the alive array alone (R13)
    const uint8_t kind = r.u8(p + 0x1CC);           // 1 human, 2 COM -- only here: slot < n, pointer valid
    o.kind = kind == 2 ? RamKind::Cpu : kind == 1 ? RamKind::Human : RamKind::Unknown;
    o.hud_row = int8_t(s < 4 ? 0 : 1);              // top HUD slots 0..3, bottom 4..7
    o.hud_col = int8_t(s & 3);
  }
  out.n_players = n;
  const uint16_t end_timer = r.u16(kRoundEndTimer);   // [SONAN2] 0 while the round is on, 959 from the decision
  out.decided = end_timer != 0 && end_timer <= 959;
  const uint32_t wl = r.u32(kWlWorkPtr);
  const int own = (wl >= 0x02000000u && wl < 0x02400000u) ? r.u8(wl + kWlOwnAid) : 0;
  out.own_slot = own < n ? own : 0;
  out.valid = true;
  return true;
}

bool read_recruit(const uint8_t* ram, uint32_t ram_size, bool rom_known, Recruit& out) {   // [3.7 X-GIRIS]
  out = Recruit{};
  if (!rom_known || !ram || ram_size != 0x400000u) return false;
  const v22::GuardScreen g = v22::read_guard(ram, ram_size);
  if (!g.active || !g.host) return false;
  const Ram r{ram, ram_size - 1u};
  const uint32_t wl = r.u32(kWlWorkPtr);   // a RAM pointer (read_guard)
  out.open = true;
  for (uint32_t a = 1; a < 8; ++a)
    if (r.u8(wl + kWlLobbyTable + kWlLobbyEntry * a) == 1) out.in = uint8_t(out.in | (1u << a));
  return true;
}

bool read_exit(const uint8_t* ram, uint32_t ram_size, bool rom_known, ExitField& out) {
  out = ExitField{};
  if (!rom_known || !ram || ram_size != 0x400000u) return false;
  const Ram r{ram, ram_size - 1u};
  const int c = r.u8(kExitTile), l = r.u8(kExitTile + 1);
  if (c >= ExitField::kColumns || l >= ExitField::kRows) return false;
  out.column = c, out.row = l;
  const auto cell = [&](int x, int y) { return r.u16(kTileMap + 2u * uint32_t(y * kTileMapWidth + x)); };
  // believed only as what it is: the exit's bit on the exit's tile and the wall right of and under the field
  bool good = (cell(c, l) & kTileExit) != 0;
  for (int y = 0; good && y < ExitField::kRows; ++y) good = (cell(ExitField::kColumns, y) & kTileStone) != 0;
  for (int x = 0; good && x < ExitField::kColumns; ++x) good = (cell(x, ExitField::kRows) & kTileStone) != 0;
  out.map = good;
  for (int y = 0; good && y < ExitField::kRows; ++y)
    for (int x = 0; x < ExitField::kColumns; ++x) out.solid[y * ExitField::kColumns + x] = (cell(x, y) & (kTileStone | kTileBrick)) != 0;
  return true;
}

}  // namespace blt2::session::ram_view
