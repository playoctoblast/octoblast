// app20/session/v22_ram.cpp -- see v22_ram.h (track A). Read-only RAM decoding plus the profile-name rule.
#include "session/v22_ram.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <system_error>

// SW-A1: on the Switch the profile-name backup copies with plain reads and writes (session/switch/save_file_switch.h)
// and ignores a backup file that is not the save's size; the desktop keeps std::filesystem::copy_file unchanged. The
// Switch host tests define BLT2_V22_SWITCH_BACKUP=1 to run that branch on the host.
#if defined(__SWITCH__) && !defined(BLT2_V22_SWITCH_BACKUP)
#define BLT2_V22_SWITCH_BACKUP 1
#endif
#if defined(BLT2_V22_SWITCH_BACKUP) && BLT2_V22_SWITCH_BACKUP
#include "session/switch/save_file_switch.h"
#endif

namespace blt2::session::v22 {

namespace {

struct Ram {
  const uint8_t* p;
  uint32_t mask;
  uint8_t u8(uint32_t a) const { return p[a & mask]; }
  uint16_t u16(uint32_t a) const { return uint16_t(u8(a) | (u8(a + 1) << 8)); }
  uint32_t u32(uint32_t a) const { return uint32_t(u16(a)) | (uint32_t(u16(a + 2)) << 16); }
};

bool ram_ok(const uint8_t* ram, uint32_t size) { return ram != nullptr && size == kRamSize; }

constexpr char kProfileMagic[8] = {'H', 'u', 'B', 'B', 'P', '2', '0', '7'};

bool magic_at(const Ram& r, uint32_t a) {
  for (uint32_t i = 0; i < 8; ++i) {
    if (r.u8(a + i) != uint8_t(kProfileMagic[i])) return false;
  }
  return true;
}

uint16_t crc16_update(uint16_t crc, uint8_t b) {
  crc = uint16_t(crc ^ (uint16_t(b) << 8));
  for (int k = 0; k < 8; ++k) crc = (crc & 0x8000u) ? uint16_t((crc << 1) ^ 0x1021u) : uint16_t(crc << 1);
  return crc;
}

NameUnits name_from(const uint8_t* rec) {
  NameUnits n{};
  for (int i = 0; i < kNameUnits; ++i) n[size_t(i)] = uint16_t(rec[kRecordName + 2 * i] | (rec[kRecordName + 2 * i + 1] << 8));
  return n;
}

bool record_crc_ok(const uint8_t* rec) {
  return crc16_xmodem(rec, kRecordCrc) == uint16_t(rec[kRecordCrc] | (rec[kRecordCrc + 1] << 8));
}

}  // namespace

bool ram_pointer(uint32_t p) { return p >= 0x02000000u && p < 0x02400000u && (p & 3u) == 0; }

// ── [3.7 T-CILA6 TURBO-FIRLATMA, ruling 357] ──────────────────────────────────────────────────────────────────────────────────
TurboSeat read_turbo_seat(const uint8_t* ram, uint32_t size, int seat) {
  TurboSeat t;
  if (!ram_ok(ram, size) || seat < 0 || seat > 7) return t;
  const Ram r{ram, size - 1};
  const uint32_t o = r.u32(kTbSlotTable + 4u * uint32_t(seat));
  if (!ram_pointer(o)) return t;
  t.valid = true;
  t.col = int16_t(r.u16(o + 0x04)) >> 4;
  t.row = int16_t(r.u16(o + 0x06)) >> 4;
  if (r.u32(kTbBlockPtr) == kTbBlockSelf) {
    t.counter_ok = true;
    t.placed = r.u16(kTbBombsSet + 2u * uint32_t(seat));
  }
  for (int i = 0; i < kTbBombSlots; ++i) {
    const uint32_t b = r.u32(kTbBombTable + 4u * uint32_t(i));
    if (!ram_pointer(b)) continue;
    const uint8_t st = r.u8(b + 0x42);
    if (st == 4) {   // held: by this seat?
      if (r.u8(b + 0x189) == uint8_t(seat + 1)) t.carry = true;
      continue;
    }
    if (st == 2 || st == 3 || st == 5 || st == 8) continue;   // kicked, in flame, thrown, revenge: not a bomb to lift
    const int bc = int32_t(r.u32(b + 0x10)) >> 12, br = int32_t(r.u32(b + 0x14)) >> 12;
    if (bc == t.col && br == t.row) t.stand = true;
  }
  return t;
}

int read_own_seat(const uint8_t* ram, uint32_t size) {
  if (!ram_ok(ram, size)) return 0;
  const Ram r{ram, size - 1};
  const uint32_t wl = r.u32(kWlWorkPtr);
  if (!ram_pointer(wl) || r.u8(wl + 0x12F) != 7) return 0;
  return r.u8(wl + 0x12E) & 7;
}

void BombTurboRule::begin_press(const TurboSeat& s) {
  ph_ = Ph::Press;
  n_ = 0;
  since_ = 0;
  open_ = true;
  counter0_ = s.counter_ok;
  placed0_ = s.placed;
}

BombTurboRule::Out BombTurboRule::step(bool held, bool active, int half, const TurboSeat& s, bool rejoin_seat) {
  const Out o = step_(held, active, half, s, rejoin_seat);
  last_ = o;
  return o;
}

BombTurboRule::Out BombTurboRule::step_(bool held, bool active, int half, const TurboSeat& s, bool rejoin_seat) {
  if (!held || !active || half < 1 || half > 4) {   // not acting: A as it is, the next hold starts with a press
    ph_ = Ph::Idle;
    n_ = 0;
    open_ = false;
    pass_prev_ = false;
    up_latch_ = false;
    return {};
  }
  // a press whose bomb shows now (this frame's RAM): the frames it took (also after the press was let up: it took longer than `wait`)
  if (open_) {
    const bool seen = (counter0_ && s.counter_ok && s.placed > placed0_) || (s.stand && ph_ != Ph::Idle);
    if (seen) {
      open_ = false;
      ++placed_seen_;
      if (since_ > learned_) learned_ = since_ > kWaitMax ? kWaitMax : since_;
    }
  }
  if (s.stand || s.carry) {   // on a bomb / carrying one: the real key (ruling 357)
    if (!pass_prev_) up_latch_ = last_.on && !last_.a;   // the turbo had A up: it stays up until the key is let go
    ph_ = Ph::Idle;
    n_ = 0;
    open_ = false;
    pass_prev_ = true;
    ++pass_frames_;
    if (s.stand) ++stand_frames_;
    if (s.carry) ++carry_frames_;
    if (up_latch_) return {true, false};
    return {};
  }
  up_latch_ = false;
  if (ph_ == Ph::Idle) {
    if (pass_prev_) {   // back from the real key with A down: up first, so the first turbo press is a new press on an empty tile
      ph_ = Ph::Release;
      n_ = 0;
    } else {
      begin_press(s);
    }
    pass_prev_ = false;
  }
  ++since_;
  if (ph_ == Ph::Press) {
    const uint32_t wait = learned_ ? (learned_ + kWaitSlack > kWaitMax ? kWaitMax : learned_ + kWaitSlack)
                                   : (rejoin_seat ? kWaitUnknownRejoin : kWaitUnknown);
    if (n_ >= uint32_t(half) && (!open_ || n_ >= wait)) {
      if (open_) ++timeouts_;
      ph_ = Ph::Release;
      n_ = 0;
    } else {
      ++n_;
      return {true, true};
    }
  }
  // Release
  if (n_ < uint32_t(half)) {
    ++n_;
    return {true, false};
  }
  begin_press(s);
  ++since_;
  ++n_;
  return {true, true};
}

// ─────────────────────────────────────────────────── V21-OK ───────────────────────────────────────────────────────

OkFrame read_ok(const uint8_t* ram, uint32_t size) {
  OkFrame v;
  if (!ram_ok(ram, size)) return v;
  const Ram r{ram, size - 1u};
  v.waiting = r.u32(kSceneCur) == kSceneResults && r.u32(kScenePending) == kSceneNone;
  if (!v.waiting) return v;
  const uint32_t wl = r.u32(kWlWorkPtr);
  if (!ram_pointer(wl)) return v;
  v.room = r.u8(wl + 0x12F) == 7;
  if (!v.room) return v;
  v.members = uint8_t(r.u8(wl + 0x000) | 1u);
  v.own_aid = r.u8(wl + 0x12E) & 7;
  for (int aid = 0; aid < kMaxPlayers; ++aid) {
    if (((v.members >> aid) & 1u) && (r.u8(wl + 0x1CC + 0x20u * uint32_t(aid) + 0x0A) & 0x04u)) v.pressed = uint8_t(v.pressed | (1u << aid));
  }
  v.local_pressed = r.u8(wl + 0x13A) != 0 || r.u8(wl + 0x131) == 9;
  return v;
}

void OkTracker::update(const OkFrame& f, OkMode mode, double now_s, bool local_a) {
  // a room's Results always run in the match session (phase 7); anything else is not the screen we know
  const bool waiting = f.waiting && (mode != OkMode::Room || f.room);
  if (!waiting) {
    active_ = false;
    sticky_ = 0;
    f_ = OkFrame();
    return;
  }
  if (!active_) {
    active_ = true;
    since_ = now_s;
    sticky_ = 0;
  }
  if (local_a) since_ = now_s;   // the reminder is for "has not pressed for a few seconds"
  f_ = f;
  mode_ = mode;
  if (f.room) sticky_ = uint8_t(sticky_ | f.pressed | (f.local_pressed ? (1u << f.own_aid) : 0u));
}

UiOkWait OkTracker::view(double now_s) const {
  UiOkWait o;
  if (!active_) return o;
  o.active = true;
  o.seconds = float(std::max(0.0, now_s - since_));
  if (mode_ == OkMode::Room && f_.room) {
    for (int aid = 0; aid < kMaxPlayers; ++aid) {
      if ((f_.members >> aid) & 1u) o.mark[size_t(aid)] = ((sticky_ >> aid) & 1u) ? OkMark::Pressed : OkMark::Waiting;
    }
  } else if (mode_ == OkMode::Party && f_.room) {
    o.mark[0] = (sticky_ & 1u) ? OkMark::Pressed : OkMark::Waiting;   // P1 = the console = aid 0
  } else {
    o.mark[0] = OkMark::Waiting;   // single player: the screen goes 2-4 frames after P1's A (pending 0x24 -> 0x16/0x14)
  }
  return o;
}

// ─────────────────────────────────────────── [v3-t1] F1: the round-start countdown ─────────────────────────────────

RoundOkRead read_round_ok(const uint8_t* ram, uint32_t size) {
  RoundOkRead v;
  if (!ram_ok(ram, size)) return v;
  const Ram r{ram, size - 1u};
  const uint32_t wl = r.u32(kWlWorkPtr);
  if (!ram_pointer(wl)) return v;
  v.own_aid = r.u8(wl + 0x12E) & 7;
  v.aid0_flag = r.u8(wl + 0x1CC + 0x0A);
  v.own_bit2 = (r.u8(wl + 0x1CC + 0x20u * uint32_t(v.own_aid) + 0x0A) & 0x04u) != 0;
  v.barrier = r.u8(wl + 0x13A) != 0;
  v.waiting = r.u32(kSceneCur) == kSceneResults && r.u32(kScenePending) == kSceneNone && r.u8(wl + 0x12F) == 7;
  return v;
}

void RoundOk::configure(bool on, uint32_t sets) {
  *this = RoundOk();
  on_ = on;
  sets_ = sets ? sets : kRoundOkSets;
}

void RoundOk::end_episode() {
  armed_ = false;
  phase_ = Phase::Idle;
  end_ = End::None;
  deadline_ = due_ = 0;
  cnt_ = 0;
  tries_ = 0;
  deferred_ = false;
  have_human_a_ = false;
  human_a_at_ = 0;
  have_first_a_ = false;
  first_a_ = 0;
}

void RoundOk::start_try(uint64_t consumed) {
  ++tries_;
  last_try_ = tries_;
  last_try_at_ = consumed;
  cnt_ = 0;
  have_first_a_ = false;
  phase_ = tries_ == 1 ? Phase::Release : Phase::Right;
}

// Armed or Check, consumed >= due_: stop, postpone once for a recent human A, or start the next try
void RoundOk::due_reached(const RoundOkFrame& f) {
  if (!may_act(f.r)) {
    end_ = f.r.own_aid == 0 ? End::Host : End::Pressed;
    phase_ = Phase::Done;
    return;
  }
  if (tries_ >= kRoundOkMaxTries) {
    end_ = End::GaveUp;
    phase_ = Phase::Done;
    return;
  }
  if (!deferred_ && have_human_a_ && f.consumed - human_a_at_ < kRoundOkDeferSets) {
    deferred_ = true;
    due_ = human_a_at_ + kRoundOkDeferSets;
    return;
  }
  start_try(f.consumed);
}

void RoundOk::frame(const RoundOkFrame& f) {
  if (!on_) return;
  if (f.consumed < consumed_) configure(on_, sets_);   // the count went backwards: a new session, from the start
  const bool consumed_set = f.consumed > consumed_;
  consumed_ = f.consumed;
  const bool human_a = (f.human & kKeyA) != 0 && (human_prev_ & kKeyA) == 0;
  human_prev_ = f.human;
  // aid 0's bit 2 in the consumed records (a stall frame shows the last record again: not a new record)
  if (consumed_set) {
    const bool b = (f.r.aid0_flag & 0x04u) != 0;
    if (b && !aid0_prev_ && !armed_) {
      n_rise_ = f.consumed;
      have_rise_ = true;
    }
    aid0_prev_ = b;
  }
  if (!f.r.waiting) {
    if (armed_ || phase_ != Phase::Idle) end_episode();
    return;
  }
  if (human_a) {
    have_human_a_ = true;
    human_a_at_ = f.consumed;
  }
  if (!armed_) {
    if (!have_rise_ || (f.r.aid0_flag & 0x04u) == 0) return;
    armed_ = true;
    deadline_ = due_ = n_rise_ + sets_;
    phase_ = Phase::Armed;
    ++episodes_;
  }
  switch (phase_) {
    case Phase::Check:
      if (f.r.own_bit2 || f.r.barrier) {   // the game took the try's A
        end_ = End::Pressed;
        phase_ = Phase::Done;
        break;
      }
      [[fallthrough]];
    case Phase::Armed:
      if (f.consumed >= due_) due_reached(f);
      break;
    case Phase::Release:
    case Phase::Right:
    case Phase::Press:
      if (!may_act(f.r)) {   // the game took an A meanwhile (a human one): nothing more to press
        end_ = End::Pressed;
        phase_ = Phase::Done;
        break;
      }
      if (!consumed_set) break;   // only frames that consumed a set put the keys into an own record
      ++cnt_;
      if (phase_ == Phase::Release || phase_ == Phase::Right) {
        if (cnt_ >= (phase_ == Phase::Release ? kRoundOkReleaseSets : kRoundOkRightSets)) {
          phase_ = Phase::Press;   // A from the very next consumed set
          cnt_ = 0;
        }
      } else {
        if (!have_first_a_) {
          have_first_a_ = true;
          first_a_ = f.consumed;
        }
        ++presses_;
        if (cnt_ >= kRoundOkPressSets) {
          phase_ = Phase::Check;
          due_ = first_a_ + kRoundOkRetrySets;
        }
      }
      break;
    case Phase::Idle:
    case Phase::Done:
      break;
  }
}

RoundOkTerms RoundOk::terms() const {
  RoundOkTerms t;
  if (!on_) return t;
  switch (phase_) {
    case Phase::Release: t.release = uint16_t(kKeyA | kKeyLeft | kKeyRight); break;
    case Phase::Right:
      t.release = uint16_t(kKeyA | kKeyLeft);
      t.press = kKeyRight;
      break;
    case Phase::Press:
      t.release = uint16_t(kKeyLeft | kKeyRight);
      t.press = kKeyA;
      break;
    default: break;
  }
  return t;
}

int64_t RoundOk::remaining_sets() const {
  if (!on_ || !armed_) return -1;
  return deadline_ > consumed_ ? int64_t(deadline_ - consumed_) : 0;
}

float RoundOk::countdown_s() const {
  const int64_t r = remaining_sets();
  return r < 0 ? -1.0f : float(double(r) / kDsSetsPerSecond);
}

const char* to_string(RoundOk::Phase p) {
  switch (p) {
    case RoundOk::Phase::Idle: return "idle";
    case RoundOk::Phase::Armed: return "armed";
    case RoundOk::Phase::Release: return "release";
    case RoundOk::Phase::Right: return "right";
    case RoundOk::Phase::Press: return "press";
    case RoundOk::Phase::Check: return "check";
    case RoundOk::Phase::Done: return "done";
  }
  return "?";
}

const char* to_string(RoundOk::End e) {
  switch (e) {
    case RoundOk::End::None: return "none";
    case RoundOk::End::Host: return "host";
    case RoundOk::End::Pressed: return "pressed";
    case RoundOk::End::GaveUp: return "gave_up";
  }
  return "?";
}

// ─────────────────────────────────────────────────── V22-BGUARD ───────────────────────────────────────────────────

GuardScreen read_guard(const uint8_t* ram, uint32_t size) {
  GuardScreen g;
  if (!ram_ok(ram, size)) return g;
  const Ram r{ram, size - 1u};
  const uint32_t wl = r.u32(kWlWorkPtr);
  if (!ram_pointer(wl)) return g;
  const uint8_t role = r.u8(wl + 0x136), phase = r.u8(wl + 0x12F), comm = r.u8(wl + 0x131);
  if (role == 1 && phase == 8 && comm == 10) g.active = true;                 // client: joined, waiting for the start
  else if (role == 0 && phase == 3 && comm == 3) g.active = g.host = true;    // host: Recruiting
  return g;
}

bool guard_touch_is_back(int x, int y) {
  // the bottom bar is the last 16 rows of the lower screen; "(B) Back" is its left part (x ~28..88), with a margin.
  // [v22-polish-1] V-1: the game's own touch area reaches x ~110 (W3-MERGE verification): x < 112, was x < 100
  return x >= 0 && x < 112 && y >= 170 && y < 192;
}

// ─────────────────────────────────────────────────── V22-TEAMS ────────────────────────────────────────────────────

void read_teams(const uint8_t* ram, uint32_t size, UiTeams& out) {
  out = UiTeams{};
  if (!ram_ok(ram, size)) return;
  const Ram r{ram, size - 1u};
  std::array<int8_t, kMaxPlayers> team{{-1, -1, -1, -1, -1, -1, -1, -1}};
  int present = 0, assigned = 0, alone = 0;
  int first = -1;
  bool two_teams = false;
  for (int s = 0; s < kMaxPlayers; ++s) {
    const uint8_t kind = r.u8(kSlotKinds + uint32_t(s));
    const uint8_t t = r.u8(kSlotTeams + uint32_t(s));
    if (kind > 8 || t > 4) return;   // not the battle settings (another overlay's data): no teams
    if (kind == 0) continue;
    ++present;
    if (t < 4) {
      team[size_t(s)] = int8_t(t);
      ++assigned;
      if (first < 0) first = t;
      else if (t != first) two_teams = true;
    } else {
      ++alone;
    }
  }
  // the game refuses "everyone on one team" and caps a team at players - 1: a real team battle has >= 2 groups
  if (present < 2 || assigned == 0 || (!two_teams && alone == 0)) return;
  out.on = true;
  out.team = team;
}

// ─────────────────────────────────────────────────── U3I-5: the profile name ─────────────────────────────────────

NameUnits name_units(const std::string& ascii) {
  NameUnits n{};
  int k = 0;
  for (char ch : ascii) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || c > 0x7E) continue;
    if (k >= kNameUnits - 1) break;
    n[size_t(k++)] = uint16_t(c);
  }
  return n;
}

std::string name_text(const NameUnits& n) {
  std::string s;
  for (uint16_t u : n) {
    if (u == 0) break;
    s.push_back((u >= 0x20 && u <= 0x7E) ? char(u) : '?');
  }
  return s;
}

bool same_name(const NameUnits& a, const NameUnits& b) {
  for (int i = 0; i < kNameUnits; ++i) {
    if (a[size_t(i)] != b[size_t(i)]) return false;
    if (a[size_t(i)] == 0) return true;
  }
  return true;
}

uint16_t crc16_xmodem(const uint8_t* p, size_t n) {
  uint16_t crc = 0;
  for (size_t i = 0; i < n; ++i) crc = crc16_update(crc, p[i]);
  return crc;
}

ProfileRef read_profile(const uint8_t* ram, uint32_t size) {
  ProfileRef p;
  if (!ram_ok(ram, size)) return p;
  const Ram r{ram, size - 1u};
  const uint32_t s = r.u32(kSaveWorkPtr);
  if (!ram_pointer(s) || !magic_at(r, s + 8)) return p;
  const uint32_t rec = r.u32(s + 0xFD0);
  if (rec != s + 0x10u && rec != s + 0x7F0u) return p;
  p.valid = true;
  p.save_work = s;
  p.record = rec;
  p.copy_b = rec == s + 0x7F0u;
  std::array<uint8_t, kRecordSize> b{};
  for (uint32_t i = 0; i < kRecordSize; ++i) b[i] = r.u8(rec + i);
  p.crc_ok = record_crc_ok(b.data());
  p.name = name_from(b.data());
  const uint32_t wl = r.u32(kWlWorkPtr);
  p.wl_phase = ram_pointer(wl) ? r.u8(wl + 0x12F) : 0;
  return p;
}

std::vector<std::pair<uint32_t, uint16_t>> profile_name_writes(const uint8_t* ram, uint32_t size, const ProfileRef& p,
                                                               const NameUnits& want) {
  std::vector<std::pair<uint32_t, uint16_t>> w;
  if (!ram_ok(ram, size) || !p.valid || !p.crc_ok || want[0] == 0) return w;
  const Ram r{ram, size - 1u};
  std::array<uint8_t, kRecordSize> b{};
  for (uint32_t i = 0; i < kRecordSize; ++i) b[i] = r.u8(p.record + i);
  for (int i = 0; i < kNameUnits; ++i) {
    const uint32_t off = kRecordName + 2u * uint32_t(i);
    const uint16_t cur = uint16_t(b[off] | (b[off + 1] << 8));
    const uint16_t nu = want[size_t(i)];
    if (cur != nu) w.emplace_back(p.record + off, nu);
    b[off] = uint8_t(nu);
    b[off + 1] = uint8_t(nu >> 8);
  }
  if (w.empty()) return w;
  const uint16_t crc = crc16_xmodem(b.data(), kRecordCrc);
  w.emplace_back(p.record + kRecordCrc, crc);
  return w;
}

SaveProfile read_save_profile(const std::vector<uint8_t>& sav) {
  SaveProfile sp;
  if (sav.size() < 0x17E8u + kRecordSize) return sp;
  if (std::memcmp(sav.data() + 0x1000, kProfileMagic, 8) != 0) return sp;
  const uint8_t* a = sav.data() + 0x1008;
  const uint8_t* b = sav.data() + 0x17E8;
  sp.present = true;
  if (record_crc_ok(b)) {
    sp.copy_b = true;
    sp.crc_ok = true;
    sp.name = name_from(b);
  } else {
    sp.crc_ok = record_crc_ok(a);
    sp.name = name_from(a);
  }
  return sp;
}

int save_name_patch(uint8_t* sav, uint32_t len, const NameUnits& want) {
  if (sav == nullptr || len < 0x17E8u + kRecordSize || want[0] == 0) return 0;
  if (std::memcmp(sav + 0x1000, kProfileMagic, 8) != 0) return 0;
  int changed = 0;
  for (const uint32_t off : {0x1008u, 0x17E8u}) {
    uint8_t* rec = sav + off;
    if (!record_crc_ok(rec) || same_name(name_from(rec), want)) continue;
    for (int i = 0; i < kNameUnits; ++i) {
      rec[kRecordName + 2 * i] = uint8_t(want[size_t(i)]);
      rec[kRecordName + 2 * i + 1] = uint8_t(want[size_t(i)] >> 8);
    }
    const uint16_t crc = crc16_xmodem(rec, kRecordCrc);
    rec[kRecordCrc] = uint8_t(crc);
    rec[kRecordCrc + 1] = uint8_t(crc >> 8);
    ++changed;
  }
  return changed;
}

bool backup_save_once(const std::string& save_path, std::string* backup_path, bool* made, std::string* error) {
  namespace fs = std::filesystem;
  if (made) *made = false;
  std::error_code ec;
  const fs::path src(save_path);
  if (!fs::is_regular_file(src, ec)) {
    if (error) *error = "no save file at " + save_path;
    return false;
  }
  const fs::path dir = src.parent_path() / "backup";
  const std::string stem = src.stem().string();
  if (fs::is_directory(dir, ec)) {
    for (const auto& e : fs::directory_iterator(dir, ec)) {
      const std::string n = e.path().filename().string();
      if (n.size() > stem.size() + 5 && n.compare(0, stem.size() + 1, stem + "-") == 0 &&
          n.compare(n.size() - 4, 4, ".sav") == 0) {
#if defined(BLT2_V22_SWITCH_BACKUP) && BLT2_V22_SWITCH_BACKUP
        // SW-A1: the empty file the failed copy_file left on the console (22 Oct) is not a backup: keep looking, or
        // make a real one below
        if (!blt2_backup_usable(e.path().string(), save_path)) {
          std::fprintf(stderr, "[v22] profile name: %s is not a usable backup (empty or not the save's size): ignored\n",
                       e.path().string().c_str());
          continue;
        }
#else
        // [3.5 CILA-ORTAK PART-LEFT / B1-F1d-OLD] a "<stem>-*.sav" that is not a whole copy of the save (a cut-short copy a
        // build before B1-F1d left on a full disk) is no backup either: keep looking, or make a real one below. The save
        // image has a fixed size, so "not the save's size" is "cut short". The cut copy itself is left where it is.
        {
          std::error_code sz_ec;
          const auto want_sz = fs::file_size(src, sz_ec);
          const auto have_sz = sz_ec ? std::uintmax_t(0) : fs::file_size(e.path(), sz_ec);
          if (sz_ec || have_sz == 0 || have_sz != want_sz) {
            std::fprintf(stderr, "[v22] profile name: %s is not a usable backup (empty or not the save's size): ignored\n",
                         e.path().string().c_str());
            continue;
          }
        }
#endif
        if (backup_path) *backup_path = e.path().string();
        return true;   // "once": an earlier run already kept the original
      }
    }
  }
  fs::create_directories(dir, ec);
  if (ec) {
    if (error) *error = "cannot create " + dir.string() + ": " + ec.message();
    return false;
  }
  const std::time_t t = std::time(nullptr);
  char stamp[32] = "00000000-000000";
  if (const std::tm* lt = std::localtime(&t)) std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", lt);
  const fs::path dst = dir / (stem + "-" + stamp + ".sav");
#if defined(BLT2_V22_SWITCH_BACKUP) && BLT2_V22_SWITCH_BACKUP
  // SW-A1: std::filesystem::copy_file is "Function not implemented" on Horizon (and leaves an empty target behind)
  std::string copy_error;
  if (!blt2_file_copy_plain(src.string(), dst.string(), &copy_error)) {
    if (error) *error = "cannot copy " + save_path + " to " + dst.string() + ": " + copy_error;
    return false;
  }
#else
  // [v3.1 CILA2 B1-F1d] a copy cut short (a full disk) must never stand as the backup: the scan above takes any
  // "<stem>-*.sav" as made. Copy to "<dst>.part" (not a ".sav" name), check its size against the save, then rename;
  // on any error the .part goes and nothing counts as made (the next start tries again)
  fs::path part = dst;
  part += ".part";
  const auto fail = [&](const std::string& why) {
    std::error_code rm_ec;
    fs::remove(part, rm_ec);
    if (error) *error = "cannot copy " + save_path + " to " + dst.string() + ": " + why;
    return false;
  };
  fs::remove(part, ec);   // a .part an interrupted run left behind
  ec.clear();
  fs::copy_file(src, part, fs::copy_options::none, ec);
  if (ec) return fail(ec.message());
  const auto want = fs::file_size(src, ec);
  if (ec) return fail(ec.message());
  const auto have = fs::file_size(part, ec);
  if (ec) return fail(ec.message());
  if (have != want) return fail("short copy (" + std::to_string(have) + " of " + std::to_string(want) + " bytes)");
  if (fs::exists(dst, ec)) return fail("file exists");   // as copy_file(none) refused before
  fs::rename(part, dst, ec);
  if (ec) return fail(ec.message());
#endif
  if (backup_path) *backup_path = dst.string();
  if (made) *made = true;
  return true;
}

void ProfileNamer::configure(const NameUnits& want, bool enabled) {
  *this = ProfileNamer();
  want_ = want;
  state_ = enabled && want[0] != 0 ? State::Waiting : State::Off;
}

std::vector<std::pair<uint32_t, uint16_t>> ProfileNamer::step(const uint8_t* ram, uint32_t size) {
  std::vector<std::pair<uint32_t, uint16_t>> none;
  if (state_ == State::Off) return none;
  if (state_ != State::Waiting) {
    ready_ = false;
    // done for this load (one u32 per frame): the next load -- the save work pointer gone and back -- gets the rule again
    if (!ram_ok(ram, size) || !ram_pointer(Ram{ram, size - 1u}.u32(kSaveWorkPtr))) {
      state_ = State::Waiting;
      stable_ = 0;
    }
    return none;
  }
  const ProfileRef p = read_profile(ram, size);
  ready_ = false;
  if (!p.valid) {
    stable_ = 0;
    return none;
  }
  if (p.wl_phase != 0) {
    state_ = State::TooLate;   // Recruiting / Join already took their copies of the name; this load keeps the save's
    return none;
  }
  if (!p.crc_ok) {
    stable_ = 0;
    return none;
  }
  if (same_name(p.name, want_)) {
    state_ = State::Done;
    last_record_ = p.record;
    return none;
  }
  ready_ = true;   // [v3.5 AUTOWALK REV-1] a valid record with another name: the write follows
  if (stable_ > 0 && seen_record_ == p.record && same_name(seen_, p.name)) ++stable_;
  else stable_ = 1;
  seen_record_ = p.record;
  seen_ = p.name;
  if (stable_ < 2) return none;
  auto w = profile_name_writes(ram, size, p, want_);
  old_ = p.name;
  last_record_ = p.record;
  writes_ += w.empty() ? 0 : 1;
  state_ = State::Done;
  ready_ = false;
  return w;
}

// ── [v3 T2] ruling 69 F2: HostGoneWatch ────────────────────────────────────────────────────────────────────────────
bool host_gone_plays_on(uint32_t scene) {
  return scene == kSceneResults || scene == kSceneRoundLoad || scene == kSceneRoundEnd || scene == kSceneBattle;
}

void HostGoneWatch::arm(bool on, double now_s) {
  if (on == armed_) return;
  armed_ = on;
  ended_ = false;
  scene_ = 0xFFFFFFFFu;
  progress_s_ = now_s;
}

HostGoneVerdict HostGoneWatch::step(uint32_t scene, uint64_t consumed_this_frame, double now_s) {
  HostGoneVerdict v;
  v.scene = scene;
  if (!armed_ || ended_) return v;
  if (scene != scene_ || (scene == kSceneBattle && consumed_this_frame > 0)) progress_s_ = now_s;
  scene_ = scene;
  if (!host_gone_plays_on(scene)) {
    v.end = true;
    v.why = "scene";
  } else if (now_s - progress_s_ >= kHostGoneWatchdogS) {
    v.end = true;
    v.why = "watchdog";
  }
  if (v.end) ended_ = true;
  return v;
}

const char* to_string(ProfileNamer::State s) {
  switch (s) {
    case ProfileNamer::State::Off: return "off";
    case ProfileNamer::State::Waiting: return "waiting";
    case ProfileNamer::State::Done: return "done";
    case ProfileNamer::State::TooLate: return "too_late";
  }
  return "?";
}

}  // namespace blt2::session::v22
