// app20/tests/app_tests/test_v22.cpp -- [v22-s1] session/v22_ram (docs/U3_RAM_V22.md, docs/V22_S1.md) on synthetic RAM
// and save images: V21-OK (read_ok + OkTracker), V22-BGUARD (read_guard), V22-TEAMS (read_teams, ram_view::read on a
// menu), U3I-5 1b (the profile record, the name writes with the CRC, ProfileNamer's rule, the save's name, the one
// backup). No ROM data: every byte here is made up by the test.
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "session/session_api.h"
#include "session/v22_ram.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
namespace v22 = blt2::session::v22;
namespace fs = std::filesystem;

namespace {

struct FakeRam {
  std::vector<uint8_t> b = std::vector<uint8_t>(0x400000, 0);
  void w8(uint32_t a, uint8_t v) { b[a & 0x3FFFFF] = v; }
  void w16(uint32_t a, uint16_t v) { w8(a, uint8_t(v)), w8(a + 1, uint8_t(v >> 8)); }
  void w32(uint32_t a, uint32_t v) { w16(a, uint16_t(v)), w16(a + 2, uint16_t(v >> 16)); }
  uint16_t r16(uint32_t a) const { return uint16_t(b[a & 0x3FFFFF] | (b[(a + 1) & 0x3FFFFF] << 8)); }
  const uint8_t* p() const { return b.data(); }
  uint32_t n() const { return uint32_t(b.size()); }
  void apply(const std::vector<std::pair<uint32_t, uint16_t>>& w) {
    for (const auto& x : w) w16(x.first, x.second);
  }
};

constexpr uint32_t kWl = 0x02300000;
constexpr uint32_t kS = 0x021994E0;

// a room's Results screen: `members` aid bitmap, `pressed` aids with flag bit 2, own aid, own barrier byte
FakeRam results_room(uint8_t members, uint8_t pressed, int own, bool own_in_barrier) {
  FakeRam r;
  r.w32(v22::kSceneCur, 0x13);
  r.w32(v22::kScenePending, 0x24);
  r.w32(v22::kWlWorkPtr, kWl);
  r.w8(kWl + 0x12F, 7);
  r.w8(kWl + 0x000, members);
  r.w8(kWl + 0x12E, uint8_t(own));
  r.w8(kWl + 0x131, own_in_barrier ? 9 : 8);
  r.w8(kWl + 0x13A, own_in_barrier ? 1 : 0);
  for (int aid = 0; aid < 8; ++aid) {
    if (!((members >> aid) & 1)) continue;
    r.w8(kWl + 0x1CC + 0x20u * uint32_t(aid) + 0x0A, ((pressed >> aid) & 1) ? 0x0F : 0x0B);
  }
  return r;
}

void put_name(std::vector<uint8_t>& rec, const char* name) {
  for (int i = 0; i < 11; ++i) {
    const uint16_t u = i < int(std::strlen(name)) ? uint16_t(name[i]) : 0;
    rec[0x6A + 2 * i] = uint8_t(u);
    rec[0x6B + 2 * i] = uint8_t(u >> 8);
  }
}

std::vector<uint8_t> record(const char* name, bool valid_crc) {
  std::vector<uint8_t> rec(0x7E0, 0);
  for (size_t i = 0; i < rec.size(); ++i) rec[i] = uint8_t(i * 7 + 3);   // "statistics", ids, the friend roster ...
  put_name(rec, name);
  const uint16_t crc = v22::crc16_xmodem(rec.data(), 0x7DE);
  rec[0x7DE] = uint8_t(valid_crc ? crc : crc ^ 0x5A5A);
  rec[0x7DF] = uint8_t((valid_crc ? crc : crc ^ 0x5A5A) >> 8);
  return rec;
}

// the loaded profile: S at kS, "HuBBP207" at S+8, records A/B, active pointer at S+0xFD0
FakeRam profile_ram(const char* a, const char* b, bool b_valid, bool active_b) {
  FakeRam r;
  r.w32(v22::kSaveWorkPtr, kS);
  std::memcpy(&r.b[(kS + 8) & 0x3FFFFF], "HuBBP207", 8);
  const auto ra = record(a, true), rb = record(b, b_valid);
  std::memcpy(&r.b[(kS + 0x10) & 0x3FFFFF], ra.data(), ra.size());
  std::memcpy(&r.b[(kS + 0x7F0) & 0x3FFFFF], rb.data(), rb.size());
  r.w32(kS + 0xFD0, active_b ? kS + 0x7F0 : kS + 0x10);
  return r;
}

std::vector<uint8_t> save_image(const char* a, bool a_valid, const char* b, bool b_valid) {
  std::vector<uint8_t> s(0x2000, 0xFF);
  std::memcpy(&s[0x1000], "HuBBP207", 8);
  const auto ra = record(a, a_valid), rb = record(b, b_valid);
  std::memcpy(&s[0x1008], ra.data(), ra.size());
  std::memcpy(&s[0x17E8], rb.data(), rb.size());
  return s;
}

}  // namespace

TEST(v22_crc16_xmodem_and_names) {
  const char* v = "123456789";
  CHECK_EQ(v22::crc16_xmodem(reinterpret_cast<const uint8_t*>(v), 9), uint16_t(0x31C3));   // the XMODEM check value
  const v22::NameUnits n = v22::name_units("Ayse Nur C!");   // 11 characters: the game's limit is 10
  CHECK_EQ(v22::name_text(n), std::string("Ayse Nur C"));
  CHECK_EQ(n[10], uint16_t(0));
  CHECK_EQ(v22::name_text(v22::name_units("a\tb\xC3\xA7")), std::string("ab"));   // printable ASCII only
  v22::NameUnits x = v22::name_units("Mert");
  x[6] = 0x41;   // bytes after the terminator do not count
  CHECK(v22::same_name(x, v22::name_units("Mert")));
  CHECK(!v22::same_name(v22::name_units("Mert"), v22::name_units("Mert2")));
  CHECK(!v22::same_name(v22::name_units("Mer"), v22::name_units("Mert")));
}

TEST(v22_ok_read_room_results) {
  FakeRam r = results_room(0x07, 0x01, 1, false);   // host pressed, aids 1 and 2 not yet; this station is aid 1
  v22::OkFrame f = v22::read_ok(r.p(), r.n());
  CHECK(f.waiting && f.room);
  CHECK_EQ(int(f.members), 7);
  CHECK_EQ(int(f.pressed), 1);
  CHECK_EQ(f.own_aid, 1);
  CHECK(!f.local_pressed);
  r.w8(kWl + 0x131, 9);   // the local A (comm 9) shows before the shared record does
  CHECK(v22::read_ok(r.p(), r.n()).local_pressed);
  r.w32(v22::kScenePending, 0x16);   // released: the next round is queued
  CHECK(!v22::read_ok(r.p(), r.n()).waiting);
  r.w32(v22::kScenePending, 0x24);
  r.w32(v22::kSceneCur, 0x18);   // a battle
  CHECK(!v22::read_ok(r.p(), r.n()).waiting);
  CHECK(!v22::read_ok(r.p(), 0x200000).waiting);   // not the 4 MiB main RAM
}

TEST(v22_ok_tracker_marks) {
  v22::OkTracker t;
  FakeRam r = results_room(0x0B, 0x00, 0, false);   // aids 0, 1, 3
  t.update(v22::read_ok(r.p(), r.n()), v22::OkMode::Room, 10.0, false);
  UiOkWait o = t.view(12.5);
  CHECK(o.active);
  CHECK(o.seconds > 2.4f && o.seconds < 2.6f);
  CHECK(o.mark[0] == OkMark::Waiting && o.mark[1] == OkMark::Waiting && o.mark[3] == OkMark::Waiting);
  CHECK(o.mark[2] == OkMark::None && o.mark[4] == OkMark::None);
  // aid 3 pressed; then the flags clear again (the game's own end of the barrier): the mark stays until the screen goes
  r.w8(kWl + 0x1CC + 0x60 + 0x0A, 0x0F);
  t.update(v22::read_ok(r.p(), r.n()), v22::OkMode::Room, 13.0, false);
  r.w8(kWl + 0x1CC + 0x60 + 0x0A, 0x0B);
  t.update(v22::read_ok(r.p(), r.n()), v22::OkMode::Room, 13.1, false);
  CHECK(t.view(13.1).mark[3] == OkMark::Pressed);
  // the own A: the barrier byte marks the own seat at once; a local A restarts the reminder clock
  r.w8(kWl + 0x13A, 1);
  t.update(v22::read_ok(r.p(), r.n()), v22::OkMode::Room, 14.0, true);
  o = t.view(14.5);
  CHECK(o.mark[0] == OkMark::Pressed);
  CHECK(o.seconds < 0.6f);
  // the screen goes: inactive, and a new screen starts from scratch
  r.w32(v22::kScenePending, 0x16);
  t.update(v22::read_ok(r.p(), r.n()), v22::OkMode::Room, 15.0, false);
  CHECK(!t.view(15.0).active);
  FakeRam r2 = results_room(0x0B, 0x00, 0, false);
  t.update(v22::read_ok(r2.p(), r2.n()), v22::OkMode::Room, 20.0, false);
  CHECK(t.view(20.0).mark[3] == OkMark::Waiting && t.view(20.0).seconds < 0.01f);
}

TEST(v22_ok_tracker_party_and_single) {
  // party (Y1): the virtual players copy the host's bit; only P1 gets a mark
  v22::OkTracker p;
  FakeRam r = results_room(0x0F, 0x00, 0, false);
  p.update(v22::read_ok(r.p(), r.n()), v22::OkMode::Party, 1.0, false);
  UiOkWait o = p.view(1.0);
  CHECK(o.active && o.mark[0] == OkMark::Waiting && o.mark[1] == OkMark::None && o.mark[3] == OkMark::None);
  FakeRam r1 = results_room(0x0F, 0x0F, 0, true);
  p.update(v22::read_ok(r1.p(), r1.n()), v22::OkMode::Party, 1.5, true);
  CHECK(p.view(1.5).mark[0] == OkMark::Pressed);
  // single player: no WL session (phase 0); P1 waits until the screen goes
  v22::OkTracker s;
  FakeRam sp;
  sp.w32(v22::kSceneCur, 0x13);
  sp.w32(v22::kScenePending, 0x24);
  s.update(v22::read_ok(sp.p(), sp.n()), v22::OkMode::Single, 5.0, false);
  o = s.view(9.5);
  CHECK(o.active && o.mark[0] == OkMark::Waiting && o.mark[1] == OkMark::None);
  CHECK(o.seconds > 4.4f);
  // a room session that reads a Results screen outside the match session is not the screen we know
  v22::OkTracker q;
  q.update(v22::read_ok(sp.p(), sp.n()), v22::OkMode::Room, 5.0, false);
  CHECK(!q.view(5.0).active);
}

TEST(v22_guard_screens) {
  FakeRam r;
  r.w32(v22::kWlWorkPtr, kWl);
  CHECK(!v22::read_guard(r.p(), r.n()).active);   // phase 0: no wireless session
  r.w8(kWl + 0x136, 1), r.w8(kWl + 0x12F, 8), r.w8(kWl + 0x131, 10);
  v22::GuardScreen g = v22::read_guard(r.p(), r.n());
  CHECK(g.active && !g.host);                     // client, joined, "Join ... Please wait."
  r.w8(kWl + 0x131, 4);
  CHECK(!v22::read_guard(r.p(), r.n()).active);   // the room list before joining: B only goes back
  r.w8(kWl + 0x136, 0), r.w8(kWl + 0x12F, 3), r.w8(kWl + 0x131, 3);
  g = v22::read_guard(r.p(), r.n());
  CHECK(g.active && g.host);                      // host Recruiting
  r.w8(kWl + 0x131, 1);
  CHECK(!v22::read_guard(r.p(), r.n()).active);   // Recruiting still opening
  r.w8(kWl + 0x12F, 7), r.w8(kWl + 0x131, 8);
  CHECK(!v22::read_guard(r.p(), r.n()).active);   // the match session (Results, battle): never guarded
  r.w32(v22::kWlWorkPtr, 0x01FFFFF0);
  CHECK(!v22::read_guard(r.p(), r.n()).active);   // no WLWork
  CHECK(v22::guard_touch_is_back(40, 182));
  CHECK(v22::guard_touch_is_back(0, 191));
  CHECK(v22::guard_touch_is_back(110, 182));      // [v22-polish-1] V-1: the game's Back area reaches x ~110
  CHECK(!v22::guard_touch_is_back(112, 182));
  CHECK(!v22::guard_touch_is_back(200, 182));     // the host's "(A) OK" half of the bar
  CHECK(!v22::guard_touch_is_back(40, 120));      // the room's own buttons above the bar
}

TEST(v22_teams_from_ram) {
  FakeRam r;
  UiTeams t;
  v22::read_teams(r.p(), r.n(), t);
  CHECK(!t.on);   // before Set Players: no seat present
  const uint8_t kinds[8] = {1, 1, 4, 4, 1, 5, 1, 4};
  const uint8_t teams[8] = {2, 0, 3, 1, 2, 0, 3, 1};
  for (int s = 0; s < 8; ++s) r.w8(v22::kSlotKinds + uint32_t(s), kinds[s]), r.w8(v22::kSlotTeams + uint32_t(s), teams[s]);
  v22::read_teams(r.p(), r.n(), t);
  CHECK(t.on);
  CHECK_EQ(int(t.team[0]), 2);
  CHECK_EQ(int(t.team[7]), 1);
  r.w8(v22::kSlotTeams + 4, 4);   // slot 4 unassigned: still a team battle, that player alone
  v22::read_teams(r.p(), r.n(), t);
  CHECK(t.on && t.team[4] == -1);
  for (int s = 0; s < 8; ++s) r.w8(v22::kSlotTeams + uint32_t(s), 4);   // no teams
  v22::read_teams(r.p(), r.n(), t);
  CHECK(!t.on);
  for (int s = 0; s < 8; ++s) r.w8(v22::kSlotTeams + uint32_t(s), 1);   // everyone on one team: not a team battle
  v22::read_teams(r.p(), r.n(), t);
  CHECK(!t.on);
  r.w8(v22::kSlotTeams + 0, 0);   // two teams again
  v22::read_teams(r.p(), r.n(), t);
  CHECK(t.on);
  r.w8(v22::kSlotTeams + 3, 0x37);   // another overlay's bytes: never a team battle
  v22::read_teams(r.p(), r.n(), t);
  CHECK(!t.on);
  r.w8(v22::kSlotTeams + 3, 1);
  for (int s = 2; s < 8; ++s) r.w8(v22::kSlotKinds + uint32_t(s), 0);   // two players, teams 0 and 1
  v22::read_teams(r.p(), r.n(), t);
  CHECK(t.on && t.team[2] == -1);
  // ram_view::read reports the teams on a menu, where the battle snapshot is invalid
  UiRamSnapshot snap;
  CHECK(!session::ram_view::read(r.p(), r.n(), true, snap));
  CHECK(!snap.valid && snap.teams.on);
  CHECK(!session::ram_view::read(r.p(), r.n(), false, snap) && !snap.teams.on);   // unknown ROM: nothing
}

TEST(v22_profile_record_and_writes) {
  FakeRam r = profile_ram("SaveAaa", "SaveBbb", true, true);
  v22::ProfileRef p = v22::read_profile(r.p(), r.n());
  CHECK(p.valid && p.copy_b && p.crc_ok);
  CHECK_EQ(p.record, kS + 0x7F0);
  CHECK_EQ(v22::name_text(p.name), std::string("SaveBbb"));
  CHECK_EQ(p.wl_phase, 0);
  const auto w = v22::profile_name_writes(r.p(), r.n(), p, v22::name_units("Ayse"));
  // only the name field (R+0x6A..+0x7F) and the record's CRC (R+0x7DE) change
  for (const auto& x : w) CHECK((x.first >= p.record + 0x6A && x.first < p.record + 0x80) || x.first == p.record + 0x7DE);
  CHECK(!w.empty() && w.back().first == p.record + 0x7DE);
  const std::vector<uint8_t> before = r.b;
  r.apply(w);
  size_t changed = 0;
  for (size_t i = 0; i < r.b.size(); ++i) changed += r.b[i] != before[i] ? 1 : 0;
  CHECK(changed <= 22 + 2);
  p = v22::read_profile(r.p(), r.n());
  CHECK(p.crc_ok);
  CHECK_EQ(v22::name_text(p.name), std::string("Ayse"));
  CHECK_EQ(r.r16(kS + 0x10 + 0x6A), uint16_t('S'));   // copy A untouched (the game copies the active one on save)
  CHECK(v22::profile_name_writes(r.p(), r.n(), p, v22::name_units("Ayse")).empty());   // nothing left to change
  // guards: no profile, a wrong magic, an active pointer that is neither copy, a broken CRC
  FakeRam none;
  CHECK(!v22::read_profile(none.p(), none.n()).valid);
  FakeRam bad = profile_ram("A", "B", true, true);
  bad.w8(kS + 8, 'X');
  CHECK(!v22::read_profile(bad.p(), bad.n()).valid);
  FakeRam odd = profile_ram("A", "B", true, true);
  odd.w32(kS + 0xFD0, kS + 0x20);
  CHECK(!v22::read_profile(odd.p(), odd.n()).valid);
  FakeRam broken = profile_ram("SaveAaa", "SaveBbb", false, true);
  p = v22::read_profile(broken.p(), broken.n());
  CHECK(p.valid && !p.crc_ok);
  CHECK(v22::profile_name_writes(broken.p(), broken.n(), p, v22::name_units("Ayse")).empty());
}

// [v3.5 AUTOWALK REV-1] pending(): Waiting AND a fully valid record with another name is about to be written; a record
// that never becomes valid (a broken save) is Waiting for good but not pending, so the auto walk does not wait for it
TEST(v22_profile_namer_pending) {
  v22::ProfileNamer n;
  n.configure(v22::name_units("Ayse"), true);
  FakeRam none;   // no profile yet
  CHECK(!n.pending());
  n.step(none.p(), none.n());
  CHECK(n.state() == v22::ProfileNamer::State::Waiting && !n.pending());
  FakeRam broken = profile_ram("SaveAaa", "SaveBbb", false, true);   // a record whose CRC does not match: a broken save
  broken.w32(v22::kWlWorkPtr, kWl);
  for (int i = 0; i < 5; ++i) n.step(broken.p(), broken.n());
  CHECK(n.state() == v22::ProfileNamer::State::Waiting && !n.pending());
  FakeRam good = profile_ram("SaveAaa", "SaveBbb", true, true);
  good.w32(v22::kWlWorkPtr, kWl);
  CHECK(n.step(good.p(), good.n()).empty());   // first sight of the valid record
  CHECK(n.pending());
  const auto w = n.step(good.p(), good.n());
  CHECK(!w.empty());
  CHECK(!n.pending() && n.state() == v22::ProfileNamer::State::Done);
  // the same name already: never pending
  v22::ProfileNamer same;
  same.configure(v22::name_units("SaveBbb"), true);
  FakeRam s = profile_ram("x", "SaveBbb", true, true);
  same.step(s.p(), s.n());
  CHECK(!same.pending());
  // Recruiting already open: too late, not pending
  v22::ProfileNamer late;
  late.configure(v22::name_units("Ayse"), true);
  FakeRam room = profile_ram("Old", "Old", true, true);
  room.w32(v22::kWlWorkPtr, kWl);
  room.w8(kWl + 0x12F, 3);
  late.step(room.p(), room.n());
  CHECK(!late.pending());
}

TEST(v22_profile_namer_rule) {
  v22::ProfileNamer n;
  n.configure(v22::name_units("Ayse"), true);
  FakeRam r;   // boot: no profile yet
  CHECK(n.step(r.p(), r.n()).empty() && n.state() == v22::ProfileNamer::State::Waiting);
  r = profile_ram("SaveAaa", "SaveBbb", false, false);   // B broken -> A active
  r.w32(v22::kWlWorkPtr, kWl);                           // WLWork exists, phase 0
  CHECK(n.step(r.p(), r.n()).empty());                   // first sight: wait for a second, identical read
  const auto w = n.step(r.p(), r.n());
  CHECK(!w.empty());
  r.apply(w);
  CHECK(n.state() == v22::ProfileNamer::State::Done && n.writes() == 1);
  CHECK_EQ(v22::name_text(n.old_name()), std::string("SaveAaa"));
  CHECK_EQ(v22::name_text(v22::read_profile(r.p(), r.n()).name), std::string("Ayse"));
  CHECK(v22::read_profile(r.p(), r.n()).crc_ok);
  CHECK(n.step(r.p(), r.n()).empty());   // once per load
  // a new load (S cleared, then the save's old name again): the rule runs again
  FakeRam reload = profile_ram("SaveAaa", "SaveBbb", true, true);
  reload.w32(v22::kSaveWorkPtr, 0);
  CHECK(n.step(reload.p(), reload.n()).empty() && n.state() == v22::ProfileNamer::State::Waiting);
  reload.w32(v22::kSaveWorkPtr, kS);
  n.step(reload.p(), reload.n());
  CHECK(!n.step(reload.p(), reload.n()).empty());
  // too late: Recruiting / Join already open -> no write for this load
  v22::ProfileNamer late;
  late.configure(v22::name_units("Ayse"), true);
  FakeRam room = profile_ram("Old", "Old", true, true);
  room.w32(v22::kWlWorkPtr, kWl);
  room.w8(kWl + 0x12F, 3);
  CHECK(late.step(room.p(), room.n()).empty() && late.step(room.p(), room.n()).empty());
  CHECK(late.state() == v22::ProfileNamer::State::TooLate);
  // the same name already: nothing to write; off: never
  v22::ProfileNamer same;
  same.configure(v22::name_units("SaveBbb"), true);
  FakeRam s = profile_ram("x", "SaveBbb", true, true);
  CHECK(same.step(s.p(), s.n()).empty() && same.state() == v22::ProfileNamer::State::Done && same.writes() == 0);
  v22::ProfileNamer off;
  off.configure(v22::name_units("Ayse"), false);
  CHECK(off.step(s.p(), s.n()).empty() && off.step(s.p(), s.n()).empty() && off.state() == v22::ProfileNamer::State::Off);
  // a record that is still loading (CRC not valid yet) is never written
  v22::ProfileNamer loading;
  loading.configure(v22::name_units("Ayse"), true);
  FakeRam ld = profile_ram("SaveAaa", "SaveBbb", false, true);   // B active but its CRC does not match (yet)
  CHECK(loading.step(ld.p(), ld.n()).empty() && loading.step(ld.p(), ld.n()).empty() && loading.state() == v22::ProfileNamer::State::Waiting);
}

TEST(v22_save_profile_name) {
  v22::SaveProfile sp = v22::read_save_profile(save_image("SaveAaa", true, "SaveBbb", true));
  CHECK(sp.present && sp.copy_b && sp.crc_ok);
  CHECK_EQ(v22::name_text(sp.name), std::string("SaveBbb"));
  sp = v22::read_save_profile(save_image("SaveAaa", true, "SaveBbb", false));   // B broken -> A
  CHECK(sp.present && !sp.copy_b && sp.crc_ok);
  CHECK_EQ(v22::name_text(sp.name), std::string("SaveAaa"));
  std::vector<uint8_t> blank(0x2000, 0xFF);
  CHECK(!v22::read_save_profile(blank).present);   // a blank save: the game makes a profile from the firmware nickname
  CHECK(!v22::read_save_profile(std::vector<uint8_t>(100, 0)).present);
}

TEST(v22_save_backup_once) {
  test::Scratch dir("v22-backup");
  const fs::path save = dir.dir / "saves" / "blt2_slot0.sav";
  fs::create_directories(save.parent_path());
  const std::vector<uint8_t> img = save_image("SaveAaa", true, "SaveBbb", true);
  {
    std::ofstream f(save, std::ios::binary);
    f.write(reinterpret_cast<const char*>(img.data()), std::streamsize(img.size()));
  }
  std::string path, err;
  bool made = false;
  CHECK(v22::backup_save_once(test::S(save), &path, &made, &err));
  CHECK(made);
  CHECK(path.find("blt2_slot0-") != std::string::npos && path.find(".sav") != std::string::npos);
  CHECK(fs::path(path).parent_path() == save.parent_path() / "backup");
  CHECK_EQ(test::read_file(fs::path(path)), test::read_file(save));   // a byte copy
  // "once": a second run keeps the first backup and makes no other
  std::string path2;
  bool made2 = true;
  CHECK(v22::backup_save_once(test::S(save), &path2, &made2, &err));
  CHECK(!made2);
  CHECK_EQ(path2, path);
  size_t n = 0;
  for (const auto& e : fs::directory_iterator(save.parent_path() / "backup")) n += e.is_regular_file() ? 1 : 0;
  CHECK_EQ(n, size_t(1));
  // another slot gets its own backup; no save file: nothing to back up
  CHECK(!v22::backup_save_once(test::S(dir.dir / "saves" / "blt2_slot1.sav"), &path2, &made2, &err));
}

// The cartridge's own copies get the same name (and valid CRCs), so the game's later partial saves (the room start
// writes only the friend roster and the CRC) leave both copies valid -- the defect a RAM-only write had on the real game.
TEST(v22_card_copies_follow_the_name) {
  std::vector<uint8_t> sav = save_image("Bomber1", true, "Bomber1", true);
  const std::vector<uint8_t> before = sav;
  CHECK_EQ(v22::save_name_patch(sav.data(), uint32_t(sav.size()), v22::name_units("Ayse")), 2);
  v22::SaveProfile sp = v22::read_save_profile(sav);
  CHECK(sp.present && sp.copy_b && sp.crc_ok);
  CHECK_EQ(v22::name_text(sp.name), std::string("Ayse"));
  // only the two name fields and the two CRCs changed
  for (size_t i = 0; i < sav.size(); ++i) {
    if (sav[i] == before[i]) continue;
    const bool in_a = i >= 0x1008 + 0x6A && i < 0x1008 + 0x80, in_b = i >= 0x17E8 + 0x6A && i < 0x17E8 + 0x80;
    const bool crc = (i >= 0x1008 + 0x7DE && i < 0x1008 + 0x7E0) || (i >= 0x17E8 + 0x7DE && i < 0x17E8 + 0x7E0);
    CHECK(in_a || in_b || crc);
  }
  // copy A on its own is valid too (the fallback the game uses when B is broken)
  std::vector<uint8_t> a_only = sav;
  a_only[0x17E8 + 5] ^= 0xFF;   // break B
  sp = v22::read_save_profile(a_only);
  CHECK(sp.present && !sp.copy_b && sp.crc_ok);
  CHECK_EQ(v22::name_text(sp.name), std::string("Ayse"));
  // a "partial save" after the change: the game rewrites the roster area and the CRC from its RAM record, which now
  // holds the same name -> the copy stays valid (the RAM-only write would have left "Bomber1" under the new CRC)
  std::vector<uint8_t> ram_rec(sav.begin() + 0x17E8, sav.begin() + 0x17E8 + 0x7E0);
  ram_rec[0x130] = 0x42;                               // a friend-roster byte changes in RAM
  const uint16_t crc = v22::crc16_xmodem(ram_rec.data(), 0x7DE);
  sav[0x17E8 + 0x130] = 0x42;                          // the game writes the roster region ...
  sav[0x17E8 + 0x7DE] = uint8_t(crc), sav[0x17E8 + 0x7DF] = uint8_t(crc >> 8);   // ... and the CRC
  CHECK(v22::read_save_profile(sav).crc_ok);
  // unchanged: the same name, a broken copy, no profile, a short buffer
  CHECK_EQ(v22::save_name_patch(sav.data(), uint32_t(sav.size()), v22::name_units("Ayse")), 0);
  std::vector<uint8_t> broken = save_image("Bomber1", true, "Bomber1", false);
  CHECK_EQ(v22::save_name_patch(broken.data(), uint32_t(broken.size()), v22::name_units("Ayse")), 1);   // only A
  CHECK_EQ(v22::name_text(v22::read_save_profile(broken).name), std::string("Ayse"));
  std::vector<uint8_t> blank(0x2000, 0xFF);
  CHECK_EQ(v22::save_name_patch(blank.data(), uint32_t(blank.size()), v22::name_units("Ayse")), 0);
  CHECK(blank == std::vector<uint8_t>(0x2000, 0xFF));
  CHECK_EQ(v22::save_name_patch(sav.data(), 0x1000, v22::name_units("Ayse")), 0);
  CHECK_EQ(v22::save_name_patch(nullptr, 0x2000, v22::name_units("Ayse")), 0);
}

// ── [v3-t1] F1 (ruling 69): RoundOk, the round-start countdown (docs/V3_T1.md) ─────────────────────────────────────
namespace {

constexpr uint16_t kA = v22::kKeyA, kR = v22::kKeyRight, kL = v22::kKeyLeft;

// One client station on Results, after the E-ROUNDOK model (docs/V3_ROUNDOK_E.md, plan 11): every frame that consumes
// a set puts the keys it ran with into the station's own record; an A edge across consecutive own records is taken
// when the cursor is on OK and the screen takes A (`ignore_until`: the score count-up, or "lost for another reason");
// a LEFT or RIGHT edge toggles the cursor (evaluated after the A, so RIGHT+A in one set loses the A); the barrier
// follows at +L+4 and the own bit 2 at +2L+6 sets after the set that carried the taken A. aid 0's bit 2 rises at
// `rise` (consumed index).
struct ResultsModel {
  int L = 9;
  int own = 1;
  bool cursor_ok = true;
  uint64_t ignore_until = 0;
  uint64_t rise = 100;
  bool waiting = true;
  uint64_t consumed = 0;
  uint16_t prev_rec = 0;
  bool taken = false;
  uint64_t taken_at = 0;
  int a_edges = 0, right_edges = 0;
  struct Injected {
    uint64_t consumed;   // after the frame
    uint16_t press;      // the F1 press term of the frame (0 = release only)
    bool set;            // the frame consumed a set (its keys went into an own record)
  };
  std::vector<Injected> injected;   // every frame that ran with F1 terms

  void frame(uint16_t keys, bool set) {
    if (!set) return;
    ++consumed;
    const uint16_t rise_keys = uint16_t(keys & ~prev_rec);
    prev_rec = keys;
    if (rise_keys & kA) {
      ++a_edges;
      if (cursor_ok && consumed > ignore_until && !taken) {
        taken = true;
        taken_at = consumed;
      }
    }
    if (rise_keys & kR) ++right_edges;
    if (rise_keys & (kL | kR)) cursor_ok = !cursor_ok;
  }
  v22::RoundOkRead read() const {
    v22::RoundOkRead r;
    r.waiting = waiting;
    r.own_aid = own;
    r.aid0_flag = consumed >= rise ? 0x0F : 0x0B;
    r.barrier = taken && consumed >= taken_at + uint64_t(L) + 4;
    r.own_bit2 = taken && consumed >= taken_at + 2 * uint64_t(L) + 6;
    return r;
  }
};

// Runs `frames` frames: publish_input's rule (released wins, then pressed) on top of the human keys, the model, then
// RoundOk::frame. `stall(i)` = frame i consumes no set; `human(i)` = the human keys of frame i.
template <class Stall, class Human>
void run_rok(v22::RoundOk& ok, ResultsModel& m, int frames, Stall stall, Human human) {
  for (int i = 0; i < frames; ++i) {
    const v22::RoundOkTerms t = ok.terms();
    const uint16_t h = human(i);
    const uint16_t keys = uint16_t((h & ~t.release) | t.press);
    const bool set = !stall(i);
    m.frame(keys, set);
    if (t.any()) m.injected.push_back({m.consumed, t.press, set});
    v22::RoundOkFrame f;
    f.consumed = m.consumed;
    f.r = m.read();
    f.human = h;
    ok.frame(f);
  }
}
void run_rok(v22::RoundOk& ok, ResultsModel& m, int frames) {
  run_rok(ok, m, frames, [](int) { return false; }, [](int) { return uint16_t(0); });
}

v22::RoundOkFrame rok_frame(uint64_t consumed, bool waiting, uint8_t aid0_flag, int own = 1, uint16_t human = 0) {
  v22::RoundOkFrame f;
  f.consumed = consumed;
  f.r.waiting = waiting;
  f.r.own_aid = own;
  f.r.aid0_flag = aid0_flag;
  f.human = human;
  return f;
}

}  // namespace

TEST(v3_round_ok_read_ram) {
  FakeRam r = results_room(0x07, 0x01, 2, false);   // the host pressed; this station is aid 2
  v22::RoundOkRead v = v22::read_round_ok(r.p(), r.n());
  CHECK(v.waiting);
  CHECK_EQ(v.own_aid, 2);
  CHECK_EQ(int(v.aid0_flag), 0x0F);
  CHECK(!v.own_bit2 && !v.barrier);
  r.w8(kWl + 0x13A, 1);
  r.w8(kWl + 0x1CC + 0x40 + 0x0A, 0x0F);
  v = v22::read_round_ok(r.p(), r.n());
  CHECK(v.barrier && v.own_bit2);
  // the record flags are read on every screen (the bit-2 edge is followed in every consumed record)
  r.w32(v22::kSceneCur, 0x18);
  v = v22::read_round_ok(r.p(), r.n());
  CHECK(!v.waiting && v.aid0_flag == 0x0F);
  r.w8(kWl + 0x12F, 8);   // not the match session
  r.w32(v22::kSceneCur, 0x13);
  CHECK(!v22::read_round_ok(r.p(), r.n()).waiting);
  CHECK(!v22::read_round_ok(r.p(), 0x1000).waiting);
}

TEST(v3_round_ok_arms_on_the_bit2_rise) {
  v22::RoundOk ok;
  ok.configure(true);
  CHECK_EQ(ok.sets(), 598u);
  CHECK(ok.countdown_s() < 0);
  for (uint64_t c = 1; c <= 99; ++c) ok.frame(rok_frame(c, true, 0x0B));
  CHECK(!ok.armed() && !ok.have_rise() && ok.countdown_s() < 0);
  ok.frame(rok_frame(100, true, 0x0F));   // aid 0 pressed: the record of set 100 carries its bit 2
  CHECK(ok.armed() && ok.phase() == v22::RoundOk::Phase::Armed);
  CHECK_EQ(ok.n_rise(), 100u);
  CHECK_EQ(ok.deadline(), 698u);
  CHECK_EQ(ok.remaining_sets(), int64_t(598));
  CHECK(std::abs(ok.countdown_s() - float(598 / 59.8261)) < 1e-3f);
  ok.frame(rok_frame(160, true, 0x0F));
  CHECK_EQ(ok.remaining_sets(), int64_t(538));
  CHECK(!ok.terms().any());
  // the waiting ends (the round starts): everything of the episode goes, the countdown with it
  ok.frame(rok_frame(161, false, 0x0F));
  CHECK(!ok.armed() && ok.phase() == v22::RoundOk::Phase::Idle && ok.countdown_s() < 0);
  // BLT2_ROUND_OK_SETS
  v22::RoundOk t;
  t.configure(true, 300);
  t.frame(rok_frame(5, true, 0x0F));
  CHECK_EQ(t.deadline(), 305u);
}

TEST(v3_round_ok_rerise_moves_n_rise_only_before_arming) {
  v22::RoundOk ok;
  ok.configure(true, 300);
  // before this station waits: aid 0's bit 2 rises at 50, drops at 60, rises again at 80 (the latest rise counts)
  for (uint64_t c = 1; c <= 89; ++c) ok.frame(rok_frame(c, false, (c >= 50 && c < 60) || c >= 80 ? 0x0F : 0x0B));
  CHECK(ok.have_rise() && !ok.armed());
  CHECK_EQ(ok.n_rise(), 80u);
  ok.frame(rok_frame(90, true, 0x0F));
  CHECK(ok.armed());
  CHECK_EQ(ok.deadline(), 380u);
  // frozen once armed: aid 0's bit drops (an F2 mirror swap) and rises again; the deadline stays
  for (uint64_t c = 91; c <= 200; ++c) ok.frame(rok_frame(c, true, (c >= 120 && c < 150) ? 0x0B : 0x0F));
  CHECK(ok.armed());
  CHECK_EQ(ok.n_rise(), 80u);
  CHECK_EQ(ok.deadline(), 380u);
  // a stall frame shows the last record again: not a rise; a waiting screen without aid 0's bit 2 does not arm
  v22::RoundOk s;
  s.configure(true, 300);
  s.frame(rok_frame(10, true, 0x0B));
  s.frame(rok_frame(10, true, 0x0B));
  CHECK(!s.armed() && !s.have_rise());
  s.frame(rok_frame(11, true, 0x0F));
  s.frame(rok_frame(11, true, 0x0F));
  CHECK(s.armed());
  CHECK_EQ(s.n_rise(), 11u);
  // a count that goes backwards is a new session
  s.frame(rok_frame(3, true, 0x0B));
  CHECK(!s.armed() && !s.have_rise());
}

TEST(v3_round_ok_try1_accepted_and_stalls_do_not_advance) {
  // without stalls
  v22::RoundOk ok;
  ok.configure(true, 300);
  ResultsModel m;
  run_rok(ok, m, 1000);
  CHECK(m.taken);
  CHECK_EQ(ok.tries(), 1);
  CHECK(ok.phase() == v22::RoundOk::Phase::Done && ok.end() == v22::RoundOk::End::Pressed);
  CHECK_EQ(ok.deadline(), 400u);
  CHECK_EQ(ok.last_try_consumed(), 400u);
  // released for 2 sets (401, 402), then A for 2 sets (403, 404): the record of 403 carries the edge
  CHECK_EQ(m.injected.size(), size_t(4));
  CHECK(m.injected[0].consumed == 401 && m.injected[0].press == 0 && m.injected[1].press == 0);
  CHECK(m.injected[2].consumed == 403 && m.injected[2].press == kA);
  CHECK(m.injected[3].consumed == 404 && m.injected[3].press == kA);
  CHECK_EQ(m.taken_at, 403u);
  CHECK_EQ(m.right_edges, 0);
  CHECK_EQ(ok.presses(), 2u);
  CHECK(!ok.terms().any());
  CHECK_EQ(ok.remaining_sets(), int64_t(0));   // the countdown shows 0 until the round starts

  // the same set stream with stall frames (every 4th frame, 25 %; E-ROUNDOK run 2 had 27 %) and every other frame
  // around the press: the press lands on the same consumed sets; the countdown stands still on a stall frame
  v22::RoundOk ok2;
  ok2.configure(true, 300);
  ResultsModel m2;
  float before = -2, during = -3;
  auto stall = [&](int i) {
    if (i == 149) before = ok2.countdown_s();   // after frame 148 (a set)
    if (i == 150) during = ok2.countdown_s();   // after frame 149 (a stall)
    return (i % 4 == 1) || (m2.consumed >= 399 && m2.consumed <= 404 && i % 2 == 0);
  };
  run_rok(ok2, m2, 1500, stall, [](int) { return uint16_t(0); });
  CHECK(before >= 0 && before == during);
  CHECK(m2.taken);
  CHECK_EQ(m2.taken_at, 403u);
  CHECK_EQ(ok2.last_try_consumed(), 400u);
  size_t with_set = 0;
  for (const auto& x : m2.injected) with_set += x.set ? 1 : 0;
  CHECK(m2.injected.size() > with_set);   // some terms ran on stall frames ...
  CHECK_EQ(with_set, size_t(4));          // ... but exactly 4 own records carried them
}

TEST(v3_round_ok_try1_on_breakdown_then_try2) {
  v22::RoundOk ok;
  ok.configure(true, 300);
  ResultsModel m;
  m.cursor_ok = false;   // the player moved the cursor to Breakdown and left it there
  run_rok(ok, m, 1200);
  CHECK(m.taken);
  CHECK_EQ(ok.tries(), 2);
  CHECK(ok.end() == v22::RoundOk::End::Pressed);
  CHECK_EQ(m.a_edges, 2);
  CHECK_EQ(m.right_edges, 1);
  // try 1's first A set is 403: try 2 starts 240 sets later, RIGHT in 644, A from 645
  CHECK_EQ(ok.last_try_consumed(), 643u);
  CHECK_EQ(m.taken_at, 645u);
  CHECK(m.cursor_ok);
}

TEST(v3_round_ok_try1_lost_on_ok_then_try3) {
  v22::RoundOk ok;
  ok.configure(true, 300);
  ResultsModel m;
  m.ignore_until = 500;   // try 1's A is lost on OK for another reason; try 2 toggles to Breakdown, try 3 back
  run_rok(ok, m, 1500);
  CHECK(m.taken);
  CHECK_EQ(ok.tries(), 3);
  CHECK(ok.end() == v22::RoundOk::End::Pressed);
  CHECK_EQ(m.right_edges, 2);
  CHECK_EQ(m.a_edges, 3);
  CHECK_EQ(m.taken_at, 887u);   // try 3: due 645 + 240 = 885, RIGHT in 886, A from 887
  // never taken: 3 tries, then it gives up and presses nothing more
  v22::RoundOk g;
  g.configure(true, 300);
  ResultsModel n;
  n.ignore_until = 1u << 30;
  run_rok(g, n, 3000);
  CHECK(!n.taken);
  CHECK_EQ(g.tries(), 3);
  CHECK(g.phase() == v22::RoundOk::Phase::Done && g.end() == v22::RoundOk::End::GaveUp);
  CHECK_EQ(n.a_edges, 3);
  CHECK(!g.terms().any());
}

TEST(v3_round_ok_human_a_defers_once) {
  v22::RoundOk ok;
  ok.configure(true, 300);
  ResultsModel m;
  m.cursor_ok = false;   // the human's A goes nowhere (Breakdown), so the injection is still needed
  // the human taps A at frame 389 (set 390, 10 sets before D = 400) and again at frame 619 (set 620)
  auto human = [](int i) { return uint16_t((i == 389 || i == 619) ? kA : 0); };
  run_rok(ok, m, 1600, [](int) { return false; }, human);
  CHECK(ok.deferred());
  CHECK(!m.injected.empty());
  CHECK_EQ(m.injected.front().consumed, 631u);   // postponed to 390 + 240 = 630; the first term runs in the next frame
  CHECK_EQ(ok.tries(), 2);   // try 1 on Breakdown (not deferred again by the A at 620), try 2 after 240 sets
  CHECK(m.taken);
  // an A edge long before the deadline does not defer; a held A is not an edge (E-ROUNDOK E7: an A held from the
  // score count-up, which ignores it, is never taken)
  v22::RoundOk o2;
  o2.configure(true, 300);
  ResultsModel m2;
  m2.ignore_until = 150;
  run_rok(o2, m2, 1000, [](int) { return false; }, [](int i) { return uint16_t(i >= 100 ? kA : 0); });
  CHECK(!o2.deferred());
  CHECK_EQ(m2.injected.front().consumed, 401u);
  CHECK(m2.taken);   // the forced release beat the held A, so the injected A was an edge
  CHECK_EQ(m2.taken_at, 403u);
}

TEST(v3_round_ok_aid0_and_flag_off_never_press) {
  v22::RoundOk host;
  host.configure(true, 300);
  ResultsModel m;
  m.own = 0;
  run_rok(host, m, 1500);
  CHECK(host.armed());   // the host shows the countdown too
  CHECK(m.injected.empty() && !m.taken);
  CHECK(host.end() == v22::RoundOk::End::Host);
  CHECK_EQ(host.remaining_sets(), int64_t(0));

  v22::RoundOk off;
  off.configure(false);
  ResultsModel m2;
  run_rok(off, m2, 1500);
  CHECK(m2.injected.empty() && !m2.taken);
  CHECK(!off.armed() && off.countdown_s() < 0 && !off.terms().any());

  // everyone pressed before the deadline: no injection
  v22::RoundOk early;
  early.configure(true, 300);
  ResultsModel m3;
  run_rok(early, m3, 1000, [](int) { return false; }, [](int i) { return uint16_t(i == 200 ? kA : 0); });
  CHECK(m3.taken);
  CHECK_EQ(m3.taken_at, 201u);
  CHECK(m3.injected.empty());
  CHECK(early.end() == v22::RoundOk::End::Pressed);
}

// ── [v3 T2] ruling 69 F2: the match goes on after its host left, to its first host-driven screen ────────────────────
TEST(v3_t2_host_gone_watch_scene_list_and_watchdog) {
  CHECK(v22::host_gone_plays_on(0x13) && v22::host_gone_plays_on(0x16) && v22::host_gone_plays_on(0x17) &&
        v22::host_gone_plays_on(0x18));
  CHECK(!v22::host_gone_plays_on(0x14) && !v22::host_gone_plays_on(0x12) && !v22::host_gone_plays_on(0x01));
  v22::HostGoneWatch w;
  CHECK(!w.step(0x14, 0, 0.0).end);   // not armed: nothing, whatever the scene
  w.arm(true, 10.0);
  CHECK(w.armed());
  // battle with sets consumed, Results, the round loader, the round end: plays on (a long battle is progress)
  double t = 10.0;
  for (int i = 0; i < 6000; ++i, t += 1.0 / 60) CHECK(!w.step(0x18, 1, t).end);   // 100 s of battle
  CHECK(!w.step(0x13, 0, t).end);
  CHECK(!w.step(0x16, 0, t + 1).end);
  CHECK(!w.step(0x17, 0, t + 2).end);
  CHECK(!w.step(0x18, 1, t + 3).end);
  // The Result: host-driven, the session ends at once, once
  const v22::HostGoneVerdict v = w.step(0x14, 0, t + 4);
  CHECK(v.end && std::string(v.why) == "scene" && v.scene == 0x14u);
  CHECK(w.ended() && !w.step(0x14, 0, t + 5).end);
  // the watchdog: 60 s on Results without a scene change; a battle without a consumed set (a stopped sequencer, RF-1)
  v22::HostGoneWatch r;
  r.arm(true, 0.0);
  CHECK(!r.step(0x13, 0, 1.0).end);
  CHECK(!r.step(0x13, 1, 60.9).end);   // sets alone are no progress outside a battle
  const v22::HostGoneVerdict rv = r.step(0x13, 0, 61.0);
  CHECK(rv.end && std::string(rv.why) == "watchdog");
  v22::HostGoneWatch b;
  b.arm(true, 0.0);
  CHECK(!b.step(0x18, 1, 1.0).end);
  CHECK(!b.step(0x18, 0, 60.9).end);
  CHECK(b.step(0x18, 0, 61.0).end);
  // disarmed and armed again (a new match): starts over
  b.arm(false, 70.0);
  b.arm(true, 70.0);
  CHECK(!b.ended() && !b.step(0x18, 1, 71.0).end);
  // a battle-setup screen right away (the host left in the setup, inside DataSharing): ends at once
  v22::HostGoneWatch s;
  s.arm(true, 0.0);
  CHECK(s.step(0x01, 0, 0.1).end);
}
