// app20/lansrv/src/dsseq.h -- the server-side DataSharing sequencer of the in-process LAN server, one per room
// and ds_epoch (ruling 69 F4; docs/V3_LANSRV.md commit 2).
//
// Port of net/blt2-net/src/dsseq.rs at 77c6eb5 (bomberman-lt2 PLAN §3.6), decision for decision:
//   * open: sets 0..L-1 are composed empty; members at open K = 0, J = L; a late joiner K = newest + 1,
//     J = K + L; input i of station s lands in set J_s + i;
//   * set n is composed only when every member with J_s <= n has its input (no partial set, I2); losing a
//     member halts; the last RESEND_WINDOW (64) sets are kept; invariants I1-I3 counted, a violation halts
//     the stream (Rust's strict panics; here strict only logs: no abort inside the host's game, R-2);
//   * K1 (2.0 ruling 29): a lost CHILD member becomes a statue whose records the sequencer builds from the
//     recipe source's record of the same set (8 released-touch records, then the neutral one);
//   * V22 party: a member driven by an owner (a virtual station) gets party_record(source record, the owner's
//     PARTY_INPUT keys for its input of the same set); an owner's statue takes its driven members along;
//   * U3I-7: raise_l (all-absent sets at an idle point) and the round-mode one-step lowering (arm_lower).
// vectors/dsseq.txt (operations and results of the Rust sequencer, deterministic and fuzzed scenarios) is
// replayed by ctest lansrv_dsseq.
//
// V3-HOSTMIG F2 (stage 2, net/blt2-net dsseq.rs at v3/s2-net 1d57e4c, docs/V3_HOST_ROUNDOK_PLAN.md §3 F2, §11):
// set_host_statue() turns the parent (aid 0) into a host statue when the relay has lost it while the session runs.
// Aid 0 stays a member; its contiguous received inputs are still composed, inputs past a gap are dropped, and from
// then on its record of set n is host_statue_record(lead_n, released, flag2): the K1 recipe from the record of the
// lead of set n with +0x0B (flag2) frozen at the member set | 1. The lead of set n is the lowest-aid member that is
// neither a statue nor driven and is due in n (J_s <= n). K1 child statues and V22 driven members take their recipe
// from the same lead (with aid 0 real the lead is always aid 0: byte for byte the rule before F2). The parent's own
// driven stations become statues in the same step. Under a host statue the last live member cannot become a K1
// statue. Checked against stage 2's golden vectors (net/blt2-net/tests/golden/lansrv/seq_vectors.json) by ctest
// lansrv_dsseq.
//
// 3.6 C-LAN-GEC (owner decision P6, H-094): B15 late fill, port of net/blt2-net/src/dsseq_late.rs at v36/int a142996a
// (C-DOKUNMA's rule included: a touching newest record is repeated; bit 1 / bit 2 records and busy sets are refused).
// Off unless enable_late() is called (RelayConfig::late_fill, the relay's `--late-fill on`): with it off every hook below
// does nothing and the sequencer is byte-identical to the one before. The implementation is in dsseq_late.cpp; the drift
// contract is vectors/dsseq_late.txt (gen dsseq_vec.rs gen_late), replayed by ctest lansrv_dsseq.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace lansrv {

constexpr uint64_t RESEND_WINDOW = 64;
constexpr uint64_t INPUT_WINDOW = 64;  // inputs further ahead of composition are refused
constexpr uint32_t L_MIN = 2;          // native DataSharing lag
constexpr uint32_t L_MAX = 9;          // protocol bound: 150 ms (PLAN §8 Q2); --l N and --l-max N stay within it
constexpr uint32_t L_AUTO_MAX_DEFAULT = 5;  // default automatic-L ceiling: 83 ms (ruling 92; dsseq.rs L_AUTO_MAX_DEFAULT)
constexpr size_t K1_RECORD_LEN = 32;   // BLT2's BLWirelessPlayer record
constexpr uint32_t K1_RELEASE_RECORDS = 8;
extern const uint8_t K1_TP_RELEASED[8];   // TP block of an idle DS: x 0, y 0, touch 0, validity 3
constexpr uint16_t PARTY_KEY_MASK = 0x2FFF;
constexpr uint8_t SEQ_MAX_AID = 7;
constexpr uint8_t SEQ_NO_AID = 0xFF;
constexpr size_t SEQ_DS_DATA_MAX = 508;

// V22: a virtual station's record (the Y1 recipe): the K1 released-touch record from `host` with the keys at
// +0x08 (little endian, mask 0x2FFF).
std::vector<uint8_t> party_record(const std::vector<uint8_t>& host, uint16_t keys);
// 3.7 M-DONUS (RJ-TOUCH, H-102; dsseq.rs REJOIN_TOUCH_NONE / rejoin_touch_point / apply_rejoin_touch): a returning station's touch
// for one set is REJOIN_TOUCH_NONE or the bottom-screen point x | y << 8 (y < 192); apply_rejoin_touch writes the touching TP
// block a real station sends (x, y, touch 1, validity 0, flag bit 0) into a driven seat's record, true if it touched.
constexpr uint16_t REJOIN_TOUCH_NONE = 0xFFFF;
bool rejoin_touch_point(uint16_t t, uint16_t* x, uint16_t* y);
bool apply_rejoin_touch(std::vector<uint8_t>& r, uint16_t t);
// U3I-7: a 32-byte record that asks nothing of the game when repeated (no key, no message bit1, no RNG-sync
// bit2, TP block not touching when written).
bool record_is_idle(const uint8_t* r, size_t len);
// K1: the statue record built from the source record of the same set.
std::vector<uint8_t> k1_statue_record(const std::vector<uint8_t>& host, bool released);
// V3-HOSTMIG F2: the host statue's record (aid 0) for one set, from the lead's record of the same set: the K1
// recipe with +0x0B flag2 = `flag2` (the member set | 1, frozen when the statue was made).
std::vector<uint8_t> host_statue_record(const std::vector<uint8_t>& src, bool released, uint8_t flag2);

struct HaltReason {
  enum class Kind : uint8_t { MemberLost, Closed, Assert };
  Kind kind = Kind::Closed;
  uint8_t aid = 0;           // MemberLost
  const char* what = "";     // Assert
};

struct SeqAsserts {
  uint64_t i1 = 0, i2 = 0, i3 = 0;
  uint64_t total() const { return i1 + i2 + i3; }
};

struct SeqStats {
  uint64_t inputs_rx = 0, inputs_dup = 0, inputs_buffered_ooo = 0, inputs_refused = 0;
  uint64_t sets_composed = 0, late_joins = 0;
  uint64_t statues = 0, statue_records = 0, statue_released = 0;
  uint64_t party_driven = 0, party_records = 0, party_keys_rx = 0, party_keys_missing = 0, party_keys_late = 0,
           party_keys_refused = 0;
  uint64_t l_raises = 0, l_raise_sets = 0;
  uint64_t l_lowers = 0, l_lower_inputs = 0, l_lower_cancelled = 0;
  // V3-HOSTMIG F2: aid 0 made a host statue (0 or 1 per session), the records built for it, lead changes seen
  // while composing under it (serde: absent while 0)
  uint64_t host_statues = 0, host_statue_records = 0, host_lead_changes = 0;
  // 3.5 BOT-2 (dsseq.rs SeqStats, BOT-1): seats taken by newcomers (take_seat) and records built with TAKEOVER_MARK
  uint64_t take_seats = 0, take_marked = 0;
};

enum class SeqError : uint8_t {
  Ok = 0,
  Halted,
  NotMember,
  NotInBitmap,
  AlreadyMember,
  BadLength,
  OutOfWindow,
  StatueNotSupported,  // K1: never aid 0 (F2: set_host_statue), never a non-BLT2 record length
  RaiseRefused,
  LowerRefused,
};
const char* seq_error_name(SeqError e);

struct LowerOutcome {
  bool done = false;  // false = cancelled at n
  uint64_t n = 0;
  uint32_t from = 0, to = 0, dropped = 0;
};

struct ComposedSet {
  uint64_t n = 0;
  uint16_t recv_bitmap = 0;
  std::vector<uint8_t> data;
  uint64_t hash = 0;
};

// 3.5 LANSRV-PAR, REJOIN-1 (dsseq.rs Rejoin): the statue seat `aid` driven by the returning station's session `owner`
// from set `from` on (party recipe with the station's keys; a child: party_record(src, keys), aid 0 under a host statue:
// host_statue_record(src, true, flag2) with the keys at +0x08). Missing keys = 0: the stream never waits.
struct Rejoin {
  uint8_t aid = 0;
  uint64_t owner = 0, from = 0;
  std::map<uint64_t, uint16_t> keys;
  uint64_t rx = 0, late = 0, refused = 0, records = 0, records_keys = 0;
  std::optional<uint64_t> first_keys_n, last_n;
  // 3.6 A-YERINE-GEC (H-108; dsseq.rs Rejoin): records built with no keys of the station for their set, and of those the
  // ones that repeated its previous keys (REJOIN_REPEAT_MAX); the keys of the newest record built from its own keys and
  // the missing records since it
  uint64_t missing = 0, repeated = 0;
  uint16_t last_key = 0;
  uint64_t gap = 0;
  // 3.5 BOT-2 (dsseq.rs Rejoin, BOT-1): a newcomer takes this computer player's seat (take_seat); its records carry
  // TAKEOVER_MARK at +0x0B until `done` (the parent's flag2 names the seat), then for `tail` more records
  bool takeover = false, done = false;
  uint8_t tail = 0;
  // 3.7 M-DONUS (RJ-TOUCH; dsseq.rs Rejoin): the station's touch per set (taken like the keys), the touch of the newest record
  // built with its own input (none = released), touch values taken and records built touching
  std::map<uint64_t, uint16_t> touch;
  std::optional<uint16_t> last_touch;
  uint64_t touch_rx = 0, records_touch = 0;
};
// 3.5 BOT-2 (dsseq.rs TAKEOVER_TAIL / TAKEOVER_MARK, BOT-1): marked records after the first set whose parent flag2 names
// the seat; the mark at +0x0B of a computer player's seat record while a newcomer waits for it (a child's record always
// has 0 there; every station makes the seat a human one at a round's Results screen when it reads it: docs/v35/BOT-1.md)
constexpr uint8_t TAKEOVER_TAIL = 8;
constexpr uint8_t TAKEOVER_MARK = 0xB1;
// REJOIN-1: keys for sets more than this ahead of the next statue record to build are refused.
constexpr uint64_t REJOIN_KEYS_AHEAD = INPUT_WINDOW * 4;
// 3.6 A-YERINE-GEC (H-108; dsseq.rs REJOIN_REPEAT_MAX): a driven seat's record whose set got no keys of the station in
// time repeats its previous keys for at most this many records in a row (200 ms), then 0.
constexpr uint64_t REJOIN_REPEAT_MAX = 12;

// ---- 3.6 C-LAN-GEC: B15 late fill (dsseq_late.rs)
// Staleness cap (design §2.2): a missing station is replaced only while its newest real input is at most this many inputs
// older than the one replaced (0.5 s); then the set waits as before.
constexpr uint64_t LATE_STALE_DEFAULT = 30;
constexpr size_t LATE_AGE_BUCKETS = 32;   // dsseq_late.rs AGE_BUCKETS
// Why close_late() did not compose (the set waits); Ok = it composed (dsseq_late.rs LateRefusal, plus Ok).
enum class LateRefusal : uint8_t { Ok = 0, Off, Halted, Shape, Complete, NoRealInput, SetBusy, NoRecord, NotIdle, Stale };
const char* late_refusal_name(LateRefusal r);   // the Rust log names ("no_input", "set_busy", "not_idle", ...)
// A record may stand in for a late station's next one only when it asks nothing of the game that a repeat could invent:
// no message (flag bit 1), no start barrier / RNG-sync (bit 2). C-DOKUNMA (P5): a touching record is repeatable too.
bool late_idle(const uint8_t* r, size_t len);
// The substitute of a late station's record: `last`'s TP block and flag2, `last`'s keys (mask 0x2FFF), flag 0x08 |
// `last`'s bit 0, the RNG word `seed` (4 bytes), no message.
std::vector<uint8_t> late_substitute(const std::vector<uint8_t>& last, const uint8_t* seed, size_t seed_len);
// The full carry: the keys of a record (`base`) after the carry of the pending presses, given the keys of the member's
// previous record (`last`).
uint16_t carry_full(uint16_t base, uint16_t last, uint16_t* pending);

// Per member, over the session (dsseq_late.rs LateMemberStats).
struct LateMemberStats {
  uint64_t substituted = 0, late_inputs = 0, carried = 0, run_max = 0;
  uint64_t run = 0;   // not serialised in Rust (the current run)
  std::array<uint32_t, LATE_AGE_BUCKETS> age_hist{};
};
// The sequencer's late-fill counters (session totals; dsseq_late.rs LateStats).
struct LateStats {
  uint64_t sets_filled = 0, substituted = 0, late_inputs = 0, carried = 0, carry_unknown = 0;
};

class Sequencer {
 public:
  // Open with lag `l` (1..16). `aid_bitmap` is the DataSharing aidBitmap (the parent bit is added); `initial`
  // are the aids associated now. `*start` receives the L empty start sets.
  Sequencer(uint32_t l, uint16_t aid_bitmap, size_t data_len, const std::vector<uint8_t>& initial, bool strict,
            std::vector<ComposedSet>* start);

  uint32_t l;
  size_t data_len;
  uint16_t aid_bitmap;
  bool strict;  // log I1-I3 violations to stderr (never aborts, R-2); the relay core keeps it off
  SeqAsserts asserts;
  SeqStats stats;

  bool is_halted() const { return halted_.has_value(); }
  const std::optional<HaltReason>& halt_reason() const { return halted_; }
  void halt(const HaltReason& r);
  std::optional<uint64_t> newest() const;
  uint64_t next_n() const { return next_n_; }
  uint16_t members_bitmap() const;
  std::optional<std::pair<uint64_t, uint64_t>> member_kj(uint8_t aid) const;
  std::optional<uint64_t> input_ack(uint8_t aid) const;  // next input index needed from aid
  const ComposedSet* get(uint64_t n) const;
  std::optional<uint64_t> oldest_kept() const;

  bool newest_is_idle() const;
  SeqError raise_l(uint32_t k, std::vector<ComposedSet>* out);
  bool inputs_pending() const;
  SeqError arm_lower(uint64_t* armed);
  std::optional<uint64_t> lower_armed() const { return lower_at_; }
  std::optional<LowerOutcome> take_lower_outcome();

  SeqError join(uint8_t aid, uint64_t* k, uint64_t* j);
  void leave(uint8_t aid);
  SeqError set_statue(uint8_t aid, std::vector<ComposedSet>* out);
  void set_party_owner(uint8_t owner, uint8_t nv);
  SeqError set_driven(uint8_t aid, uint8_t owner, uint8_t idx, std::vector<ComposedSet>* out);
  bool is_driven(uint8_t aid) const;
  uint16_t driven_bitmap() const;
  // Returns the number of inputs whose keys were taken in *took.
  SeqError add_party_keys(uint8_t owner, uint64_t first_i, uint8_t nv, const std::vector<uint16_t>& keys,
                          size_t* took);
  bool is_statue(uint8_t aid) const;
  uint16_t statues_bitmap() const;
  // Inputs first_i .. first_i+count-1 from `aid`, each `item_len` bytes, back to back in `data`.
  SeqError add_inputs(uint8_t aid, uint64_t first_i, const uint8_t* data, size_t count, size_t item_len,
                      std::vector<ComposedSet>* out);

  // ---- V3-HOSTMIG F2 (file header)
  // Aid 0 is gone while the session runs: keep it as a host statue. Refused, with nothing changed, when halted
  // (Halted), the records are not 32 bytes (StatueNotSupported), aid 0 is not a member (NotMember), or fewer than
  // max(min_live, 1) live players remain (QC-PARTY: real children plus the virtual stations of a live real child) or no
  // live real child is left to lead (StatueNotSupported). Returns the sets this unblocks in *out and the frozen
  // flag2 (member set | 1) in *flag2; a second call returns no sets and the same flag2.
  SeqError set_host_statue(size_t min_live, std::vector<ComposedSet>* out, uint8_t* flag2);
  // The lead of set n: the lowest-aid member that is neither a statue nor driven and is due in n (J_s <= n).
  std::optional<uint8_t> lead_of(uint64_t n) const;
  // The lead of the next set to compose (aid 0 while it is real).
  std::optional<uint8_t> lead_aid() const { return lead_of(next_n_); }
  // Some(frozen flag2) while aid 0 is a host statue.
  std::optional<uint8_t> host_statue_flag2() const { return host_flag2_; }
  // QC-PARTY (3.5): the owner aid of a V22 virtual station, if `aid` is one.
  std::optional<uint8_t> driven_owner(uint8_t aid) const {
    if (aid > SEQ_MAX_AID || !members_[aid] || !members_[aid]->driven) return std::nullopt;
    return members_[aid]->driven->first;
  }
  // flag2 (+0x0B) of aid 0's newest real record: a received, not yet composed contiguous input, else its slot in
  // the newest composed set that holds it (diagnostics for the relay's flag2_mismatch counter).
  std::optional<uint8_t> parent_last_flag2() const;

  // ---- 3.5 LANSRV-PAR: REJOIN-1 (dsseq.rs rejoin_start / rejoin_keys / rejoin_stop). Empty map = the sequencer before.
  // rejoin_start: the seat takes the owner's keys from max(from, the first set whose statue record is not built); a
  // child must be a K1 statue, aid 0 the host statue; the same owner gets its set back; another owner: AlreadyMember.
  SeqError rejoin_start(uint8_t aid, uint64_t owner, uint64_t from, uint64_t* first);
  bool rejoin_keys(uint64_t owner, uint64_t n, uint16_t keys);
  bool rejoin_touch(uint64_t owner, uint64_t n, uint16_t touch);   // 3.7 M-DONUS (RJ-TOUCH): as rejoin_keys
  std::optional<Rejoin> rejoin_stop(uint64_t owner);
  const std::map<uint8_t, Rejoin>& rejoins() const { return rejoin_; }
  // 3.5 BOT-2 (dsseq.rs take_seat / take_done, BOT-1): the newcomer's session `owner` takes the lowest computer
  // player's seat of `com_mask` (aids 1..7) that is in the bitmap and not a member: the aid joins (late join), becomes a
  // K1 statue at once and is driven by `owner` from max(from, its first statue record) on, its records marked until the
  // parent's flag2 names it. Refused under a host statue / another record length / no parent (StatueNotSupported), for
  // an owner that already drives a seat (AlreadyMember), with no free seat (NotInBitmap), halted (Halted).
  SeqError take_seat(uint8_t com_mask, uint64_t owner, uint64_t from, uint8_t* aid, uint64_t* first,
                     std::vector<ComposedSet>* out);
  // the takeovers that became done since the last call: (aid, owner)
  std::vector<std::pair<uint8_t, uint64_t>> take_done();
  const Rejoin* rejoin_of(uint8_t aid) const {
    auto it = rejoin_.find(aid);
    return it == rejoin_.end() ? nullptr : &it->second;
  }

  // ---- 3.6 C-LAN-GEC: B15 late fill (dsseq_late.rs; file header). enable_late: the relay's `--late-fill on`, `stale` the
  // staleness cap (LATE_STALE_DEFAULT). close_late: the deadline of the next set (next_n) has passed: compose it with
  // substitutes for its missing members; Ok with the sets composed in *out (the filled one and any that its inputs
  // complete) and the number of substitutes in *count, or why the set waits (nothing changed).
  void enable_late(uint64_t stale);
  bool late_enabled() const { return late_ != nullptr; }
  const LateStats* late_stats() const;
  const LateMemberStats* late_member(uint8_t aid) const;   // nullptr with late fill off
  LateRefusal close_late(std::vector<ComposedSet>* out, uint32_t* count);

 private:
  struct MemberDs {
    uint64_t k = 0, j = 0;
    uint64_t composed = 0;   // inputs composed so far (= next input index to compose)
    uint64_t recv_next = 0;  // smallest input index not yet received (contiguous)
    std::map<uint64_t, std::vector<uint8_t>> pending;
    std::deque<std::pair<uint64_t, uint64_t>> recent;  // (index, hash64) of recently composed inputs (I3)
    std::optional<uint32_t> statue;                    // K1: released-touch records still to send
    std::optional<std::pair<uint8_t, uint8_t>> driven; // V22: (owner aid, key index)
  };
  struct PartyOwner {
    uint8_t nv = 0;
    std::map<uint64_t, std::vector<uint16_t>> keys;
    std::map<uint64_t, std::vector<uint16_t>> fixed;
  };

  void violation(int which, const char* what);
  void check_i1();
  bool try_lower(uint64_t n);
  void fix_party_keys(uint8_t owner, const std::vector<uint64_t>& accepted);
  // (aid, record) the statue / driven recipes copy for set n: aid 0's pending record of n (before F2, byte for
  // byte), or under a host statue the record of the lead of n.
  std::optional<std::pair<uint8_t, std::vector<uint8_t>>> recipe_src(uint64_t n) const;
  size_t live_count_except(uint8_t except) const;  // live real children other than `except` (aids 1..7)
  size_t live_players_except0() const;             // QC-PARTY: those plus the stations driven by one of them
  void fill_driven(uint64_t n);
  void fill_statues(uint64_t n);
  void compose(std::vector<ComposedSet>* out);
  static MemberDs fresh(uint64_t k, uint64_t j);

  // ---- 3.6 C-LAN-GEC: the late-fill state (dsseq_late.rs LateMember / LateFill; absent with late fill off)
  struct LateMember {
    std::map<uint64_t, bool> subst;        // substituted input indices of the recent window: true once the real input came
    std::map<uint64_t, uint16_t> real_keys;   // real keys by input index (recent window), for the press edges
    std::map<uint64_t, uint16_t> comp_keys;   // composed keys by input index (recent window)
    std::optional<std::pair<uint64_t, std::vector<uint8_t>>> newest;   // newest real input received: (index, record)
    uint16_t last_keys = 0;   // keys of the last record composed (after the carry)
    uint16_t pending = 0;     // presses waiting to be shown
    LateMemberStats stats;
    uint16_t shown_press(uint64_t i) const;
    void prune(uint64_t i);
  };
  struct LateFill {
    uint64_t stale = LATE_STALE_DEFAULT;
    std::array<LateMember, 8> m;
    std::array<std::map<uint64_t, std::vector<uint16_t>>, 8> party_real;
    std::array<std::optional<std::pair<uint64_t, std::vector<uint16_t>>>, 8> party_newest;
    LateStats stats;
    void reset(uint8_t aid);
    uint64_t ack(uint8_t aid, uint64_t recv_next) const;
    void learn(uint8_t aid, uint64_t i, const uint8_t* d, size_t n);
    bool take_late(uint8_t aid, uint64_t i, const uint8_t* d, size_t n, std::deque<std::pair<uint64_t, uint64_t>>* recent);
    std::vector<uint8_t> compose_record(uint8_t aid, uint64_t i, std::vector<uint8_t> d, bool carry);
    void party_learn(uint8_t owner, uint64_t i, const std::vector<uint16_t>& k);
    bool awaiting(uint8_t owner, uint64_t i) const;
    std::vector<uint16_t> party_fresh(uint8_t owner, size_t nv) const;
    void party_late(uint8_t owner, uint64_t i, const std::vector<uint16_t>& k,
                    const std::vector<std::tuple<uint8_t, uint8_t, uint64_t>>& driven);
    void note_driven_subst(uint8_t aid, uint64_t i);
  };
  void late_fix_party(uint8_t owner, uint64_t i, uint64_t n);
  void late_party_keys(uint8_t owner, const std::vector<std::pair<uint64_t, std::vector<uint16_t>>>& taken,
                       const std::vector<std::pair<uint64_t, std::vector<uint16_t>>>& late);

  std::array<std::optional<MemberDs>, 8> members_;
  uint64_t next_n_ = 0;
  std::deque<ComposedSet> ring_;
  std::optional<HaltReason> halted_;
  std::array<std::optional<PartyOwner>, 8> party_;
  std::optional<uint64_t> lower_at_;
  std::optional<LowerOutcome> lower_outcome_;
  std::optional<uint8_t> host_flag2_;  // F2: Some(frozen flag2) while aid 0 is a host statue
  std::optional<uint8_t> last_lead_;   // F2: the lead of the newest set built under a host statue
  std::map<uint8_t, Rejoin> rejoin_;   // 3.5 LANSRV-PAR (REJOIN-1): the driven statue seats, by aid
  std::vector<std::pair<uint8_t, uint64_t>> take_done_;   // 3.5 BOT-2: (aid, owner) done since the last take_done()
  std::unique_ptr<LateFill> late_;   // 3.6 C-LAN-GEC: Some = late fill on (dsseq_late.cpp)
};

// L from an RTT quantile (PLAN §3.6): ceil((RTT_q + 8 ms) / F), at least L_MIN; the clamped form caps at L_MAX.
uint32_t l_from_rtt_quantile_uncapped(double rtt_q_ms);
uint32_t l_from_rtt_quantile(double rtt_q_ms);

}  // namespace lansrv
