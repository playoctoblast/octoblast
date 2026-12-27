// app20/session/spect_own_check.h -- the rebuild's own-record check (SEY-8 / REJOIN-1; REJOIN-L2, docs/v35/REJOIN-L2.md).
//
// A rebuilding station (a spectator, or a returning player before its seat is live) plays the HOST seat: its game makes
// the host's record of every input i, and the real host's record of the same input is aid 0's slot of set L + i in the
// room's stream. The two must be equal (bits 1-2 of the flag byte +0x0A and every byte from +0x0B on; the keys at
// +0x08 and flag bit 0 are not compared): a difference means the rebuild is not the host's game (ruling 133) and the view
// ends "diverged".
//
// REJOIN-L2: a record the RELAY built is not the host's record. With late fill on (B15, `--late-fill on`, live since 3.1)
// a host whose input misses its set's deadline gets a SUBSTITUTE in that set (net/blt2-net/src/dsseq_late.rs
// late_substitute); the real record arrives late and never enters the stream. Every station consumes the substitute (the
// stream is one), so the rebuild still equals the host, but this seat's own record of that input is the real one:
// comparing the two ended the view with a false "diverged" (REV-TK5-1: an L = 2 room, the host's first non-empty record
// substituted). The stream does not mark a substitute (flag bit 3 is the game's own too: a measured 14,016 of 14,016 host
// records carry it), so a differing record is accepted only when it is BYTE FOR BYTE the substitute the relay builds from
// one of this seat's own records of the last kSubBack inputs (the relay's staleness cap, `--late-stale` <= 60) or the next
// kSubAhead (a newer input that reached the relay first): that record's TP block (+0x00..+0x07) and flag2 (+0x0B), flag
// 0x08 | its bit 0, NO message (+0x10..+0x1F zero), and the RNG word (+0x0C) of this very input (the substitute carries a
// real record's of the same set: every station's equals). The keys (+0x08) stay uncompared, as before. Any other
// difference is a divergence, as before; when the candidates ahead are not pushed yet the verdict waits for them.
//
// REJOIN-L2, second cause (measured on the L = 2 restart and watch gates with the rule above: `diverged at input 2`, the
// two records equal but for the RNG word, 0 in the host's and the game's RNG in this seat's, after inputs 0 and 1 had
// matched): during a session's first frames the game builds its records in its FRAME-driven battle setup (WLWork phases
// 4..7, about 25 frames), so the first inputs carry whatever the station's frames had done by the step that read them; the
// real host (waiting for its first sets) and the rebuild (its sets buffered) step them at different frames. The game state
// is one stream either way (every station consumes the host's record, never its own; the gates' digests equal the host's
// from set 0). So the check starts at input kCheckFrom (2 s of sets, well past the setup's frames: a station makes at most
// one input per step); the earlier inputs are counted (cold_skipped), not compared. A real divergence does not end inside
// that window (the game state differs from then on), so every later input still shows it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace blt2::session::spect_rt {

constexpr uint64_t kSubBack = 60;   // blt2-server clamps --late-stale to 1..60
constexpr uint64_t kSubAhead = 8;
constexpr uint64_t kCheckFrom = 120;   // the first input compared (second cause above)

// `host` is exactly late_substitute(`newest`, RNG word of `own`) (dsseq_late.rs), keys aside
inline bool is_substitute_of(const std::vector<uint8_t>& host, const std::vector<uint8_t>& own,
                             const std::vector<uint8_t>& newest) {
  if (host.size() != 32 || own.size() != 32 || newest.size() != 32) return false;
  for (size_t k = 0; k < 8; ++k)
    if (host[k] != newest[k]) return false;
  if (host[10] != uint8_t(0x08u | (newest[10] & 0x01u)) || host[11] != newest[11]) return false;
  for (size_t k = 12; k < 16; ++k)
    if (host[k] != own[k]) return false;
  for (size_t k = 16; k < 32; ++k)
    if (host[k] != 0) return false;
  return true;
}

// the comparison of one input's two records (unchanged since SEY-8)
inline bool same_own_record(const std::vector<uint8_t>& own, const std::vector<uint8_t>& host) {
  const size_t n = own.size() < host.size() ? own.size() : host.size();
  bool same = n >= 11 && (own[10] & 0x06) == (host[10] & 0x06);
  for (size_t k = 11; same && k < n; ++k) same = own[k] == host[k];
  return same;
}

class OwnRecordCheck {
 public:
  explicit OwnRecordCheck(uint32_t l = 0) : l_(l) {}

  // this seat's own record of input `index` (layer C's push). `view` = pushed under the returning child's view (route A of
  // REJOIN-1: not the host's record, never checked)
  void own(uint64_t index, std::vector<uint8_t> data, bool view) {
    if (!view) hist_[index] = data;
    if (view) {
      ++view_skipped_;
      pend_.erase(index);
      skip_.insert(index);
      while (skip_.size() > 2000) skip_.erase(skip_.begin());
      return;
    }
    while (!hist_.empty() && hist_.begin()->first + kSubBack + kSubAhead + 8 < index) hist_.erase(hist_.begin());
    auto it = pend_.find(index);
    if (it != pend_.end()) {
      check(index, data, it->second);
      pend_.erase(it);
    } else if (own_.size() < 1400) {
      own_.emplace(index, std::move(data));
    }
    resolve(index);
  }

  // aid 0's record of input `i` as the stream carries it (set L + i)
  void host(uint64_t i, std::vector<uint8_t> rec) {
    auto it = own_.find(i);
    if (skip_.count(i)) {   // that input was pushed under the returning child's view
      skip_.erase(i);
    } else if (it != own_.end()) {
      check(i, it->second, rec);
      own_.erase(it);
    } else if (pend_.size() < 64) {
      pend_.emplace(i, std::move(rec));
    }
  }

  // own records older than the last 1200 consumed inputs are dropped (unchanged)
  void trim(uint64_t consumed) {
    while (!own_.empty() && own_.begin()->first + 1200 < consumed) own_.erase(own_.begin());
  }

  const std::map<uint64_t, std::vector<uint8_t>>& own_records() const { return own_; }
  const std::string& bad() const { return bad_; }
  uint64_t checks() const { return checks_; }
  uint64_t view_skipped() const { return view_skipped_; }
  uint64_t relay_skipped() const { return relay_skipped_; }   // inputs whose stream record was the relay's substitute
  size_t waiting() const { return sus_.size(); }
  uint64_t cold_skipped() const { return cold_skipped_; }   // inputs of the session's start (< kCheckFrom), not compared

 private:
  struct Suspect {
    std::vector<uint8_t> own, host;
  };
  // a substitute of one of this seat's own records from i - kSubBack .. i + kSubAhead (not i itself)
  bool substitute_found(uint64_t i, const Suspect& s) const {
    for (auto it = hist_.lower_bound(i > kSubBack ? i - kSubBack : 0); it != hist_.end() && it->first <= i + kSubAhead; ++it)
      if (it->first != i && is_substitute_of(s.host, s.own, it->second)) return true;
    return false;
  }
  void check(uint64_t i, const std::vector<uint8_t>& own, const std::vector<uint8_t>& host) {
    if (i < kCheckFrom) {   // the session's start (second cause above)
      ++cold_skipped_;
      return;
    }
    ++checks_;
    if (!bad_.empty() || same_own_record(own, host)) return;
    Suspect s{own, host};
    if (substitute_found(i, s)) {
      ++relay_skipped_;
      return;
    }
    sus_.emplace(i, std::move(s));   // the newer own records may still show it: decided in resolve()
    resolve(hist_.empty() ? 0 : hist_.rbegin()->first);
  }
  void resolve(uint64_t pushed) {
    for (auto it = sus_.begin(); it != sus_.end();) {
      if (substitute_found(it->first, it->second)) {
        ++relay_skipped_;
        it = sus_.erase(it);
      } else if (pushed >= it->first + kSubAhead) {
        if (bad_.empty()) diverge(it->first, it->second);
        it = sus_.erase(it);
      } else {
        ++it;
      }
    }
  }
  void diverge(uint64_t i, const Suspect& s) {
    char b[200];
    std::snprintf(b, sizeof b, "this seat's record of input %llu is not the host's (set %llu)", (unsigned long long)i,
                  (unsigned long long)(i + l_));
    bad_ = b;
    // both records in the log (the card keeps the short text): which bytes differ
    std::string h1, h2;
    for (uint8_t v : s.own) { char x[4]; std::snprintf(x, sizeof x, "%02x", v); h1 += x; }
    for (uint8_t v : s.host) { char x[4]; std::snprintf(x, sizeof x, "%02x", v); h2 += x; }
    std::fprintf(stderr, "[spect] diverged at input %llu: here %s / host %s\n", (unsigned long long)i, h1.c_str(), h2.c_str());
  }

  uint32_t l_ = 0;
  std::map<uint64_t, std::vector<uint8_t>> own_, pend_;
  std::map<uint64_t, std::vector<uint8_t>> hist_;   // this seat's own records of the recent inputs (the substitutes' sources)
  std::map<uint64_t, Suspect> sus_;                 // differing inputs whose verdict waits for the next own records
  std::set<uint64_t> skip_;    // inputs pushed under the returning child's view (their check is skipped)
  std::string bad_;
  uint64_t checks_ = 0, view_skipped_ = 0, relay_skipped_ = 0, cold_skipped_ = 0;
};

}  // namespace blt2::session::spect_rt
