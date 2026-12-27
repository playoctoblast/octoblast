// app20/app/replay/highlight_list.cpp -- see highlight_list.h ([3.6 G-ONE-CIKAN-2]).
#include "app/replay/highlight_list.h"

#include <algorithm>

#include "app/replay/analysis.h"   // [3.7 P-ANALIZ] rank_events
#include "app/replay/replay_format.h"

namespace blt2::replay::hl {

namespace {

// the forward step between two reads of one segment that still counts as "played through" (an unpaced run of «Sonraki tur» or a
// fast-forward reads the card about every present: a few hundred sets at most); a longer step is a jump the playback did
// without a state load (never seen; the safe side)
constexpr uint32_t kSegmentStepMax = 4096;
constexpr int kSettleReads = 3;   // after a segment starts: reads that only set the counts (a card read of the frame before the jump)

bool key_le(const Key& a, const Key& b) { return !key_less(b, a); }

}  // namespace

HlPrim to_stored(const PrimEv& e) {
  HlPrim s;
  s.what = uint8_t(e.what);
  s.ds_epoch = e.at.epoch;
  s.n = e.at.n;
  s.seat = e.seat;
  s.other = e.other;
  return s;
}

// [3.7 P-ANLAR] the recorder and the file reader take exactly what the detector can write
static_assert(fmt::kHlWhatLast == uint8_t(kPrimLast), "HLEV: a new Prim needs kHlWhatLast (and a new HLEV version)");

PrimEv from_stored(const HlPrim& s) {
  PrimEv e;
  e.what = Prim(s.what <= uint8_t(kAnalysisPrimLast) ? s.what : 0);
  e.at = Key{s.ds_epoch, s.n};
  e.seat = s.seat;
  e.other = s.other;
  return e;
}

int List::round_of(const Key& k, Key* start) const {
  int r = 0;
  for (const Key& s : round_keys_) {
    if (key_less(k, s)) break;
    ++r;
    if (start) *start = s;
  }
  return r;
}

void List::add_prim(PrimEv e) {
  if (prims_.size() >= kMaxEvents) return;
  e.game = 0;   // the player numbers rounds by the recording (one count over every game of the match)
  e.round = round_of(e.at);
  const auto it = std::upper_bound(prims_.begin(), prims_.end(), e, [](const PrimEv& a, const PrimEv& b) { return key_less(a.at, b.at); });
  prims_.insert(it, e);
  if (key_less(max_key_, e.at)) max_key_ = e.at;
  dirty_ = true;
}

void List::set_stored(std::vector<PrimEv> prims) {
  prims_.clear();
  for (PrimEv& e : prims) add_prim(e);
  complete_ = true;
  seg_on_ = false;
  dirty_ = true;
}

void List::set_talk(std::vector<TalkMark> marks) {
  talk_ = std::move(marks);
  if (!talk_.empty() && key_less(max_key_, Key{talk_.back().ds_epoch, talk_.back().n})) max_key_ = Key{talk_.back().ds_epoch, talk_.back().n};
  dirty_ = true;
}

void List::set_round_starts(std::vector<Key> keys, bool more) {
  std::sort(keys.begin(), keys.end(), key_less);
  keys.erase(std::unique(keys.begin(), keys.end(), [](const Key& a, const Key& b) { return a.epoch == b.epoch && a.n == b.n; }), keys.end());
  round_keys_ = std::move(keys);
  rounds_given_ = !round_keys_.empty() && !more;
  for (PrimEv& e : prims_) e.round = round_of(e.at);
  dirty_ = true;
}

bool List::covered(const Key& k) const {
  for (const auto& c : covered_)
    if (key_le(c.first, k) && key_le(k, c.second)) return true;
  return false;
}

void List::end_segment() {
  if (!seg_on_) return;
  seg_on_ = false;
  if (key_less(seg_last_, seg_first_)) return;
  covered_.emplace_back(seg_first_, seg_last_);
  std::sort(covered_.begin(), covered_.end(), [](const auto& a, const auto& b) { return key_less(a.first, b.first); });
  std::vector<std::pair<Key, Key>> m;
  for (const auto& c : covered_) {
    if (!m.empty() && m.back().second.epoch == c.first.epoch && key_le(c.first, Key{m.back().second.epoch, m.back().second.n + 1})) {
      if (key_less(m.back().second, c.second)) m.back().second = c.second;
    } else {
      m.push_back(c);
    }
  }
  covered_.swap(m);
}

void List::feed(const UiKarne& k, const Key& at, uint32_t loads, int round) {
  if (complete_) return;
  ++fed_;
  // a round start the playback reports (only when the recording gave none: a server replay without its points)
  if (!rounds_given_ && round > 0 && round > int(round_keys_.size())) {
    if (round == int(round_keys_.size()) + 1 && (round_keys_.empty() || key_less(round_keys_.back(), at))) {
      round_keys_.push_back(at);
      dirty_ = true;
    }
  }
  const bool jump = !seg_on_ || loads != seg_loads_ || key_less(at, seg_last_) || at.epoch != seg_last_.epoch ||
                    at.n - seg_last_.n > kSegmentStepMax || (k.tracker != 0 && k.tracker != seg_tracker_);
  if (jump) {
    end_segment();
    seg_ = Detector{};
    seg_.rebase(k);
    seg_on_ = true;
    seg_first_ = seg_last_ = at;
    seg_loads_ = loads;
    seg_tracker_ = k.tracker;
    seg_settle_ = kSettleReads;
    seg_round_ = round;
    ++segments_;
    return;
  }
  seg_last_ = at;
  seg_round_ = round;
  if (seg_settle_ > 0) {   // the first reads after a jump: only the counts (a read of the frame before the load is no event)
    --seg_settle_;
    seg_.rebase(k);
    seg_first_ = at;
    return;
  }
  const size_t before = seg_.prims().size();
  seg_.update(k, at);
  const std::vector<PrimEv>& p = seg_.prims();
  for (size_t i = before; i < p.size(); ++i) {
    if (covered(p[i].at)) {
      ++skipped_;
      continue;
    }
    add_prim(p[i]);
  }
  if (key_less(max_key_, at)) max_key_ = at;
}

// [3.7 P-OZET] see highlight_list.h
bool decisive_of(const std::vector<Event>& ev, const std::vector<int>& of, Key* at, uint8_t* focus) {
  int best = -1;
  for (int i : of) {
    if (i < 0 || size_t(i) >= ev.size()) continue;
    if (best < 0 || ev[size_t(i)].score > ev[size_t(best)].score ||
        (ev[size_t(i)].score == ev[size_t(best)].score && !key_less(ev[size_t(i)].last, ev[size_t(best)].last)))
      best = i;
  }
  if (best < 0) return false;
  const moments::Who w = moments::who_of(ev[size_t(best)]);
  *at = ev[size_t(best)].last;
  *focus = uint8_t(w.victims | w.actors);   // the doer and the victims: the zoom shows what happened between them
  return true;
}

void List::recompute() {
  const std::vector<Event> ev = detect(prims_);
  // [3.7 P-ANALIZ] events only (talk-only rows dropped, H-426 option A); [3.7 P-ANLAR] in the match's order, also while the list grows
  const std::vector<Clip> clips = rank_events(ev, talk_, kMaxRowsComplete);
  std::vector<Row> out;
  out.reserve(clips.size());
  for (const Clip& c : clips) {
    Row r;
    r.start = c.start;
    r.end = c.end;
    Key rs;
    // the round the moment belongs to (the ranking's: its event or talk peak), as the scan tool says; a clip whose 10 s lead-in
    // starts in the round before shows "Tur k · 0:00" and plays from its start (the lead-in)
    if (c.round > 0 && size_t(c.round) <= round_keys_.size()) {
      r.round = c.round;
      rs = round_keys_[size_t(c.round) - 1];
    } else {
      r.round = round_of(c.start, &rs);
    }
    if (r.round == 0 && !round_keys_.empty() && key_less(c.start, round_keys_.front())) {
      // a clip starting in the lead-in before the first round (a talk peak right at its start) belongs to round 1
      r.round = 1;
      rs = round_keys_.front();
    }
    r.at_s = (r.round > 0 && rs.epoch == c.start.epoch && c.start.n > rs.n) ? uint32_t(double(c.start.n - rs.n) / kSetsPerSecond) : 0u;
    // Ruling 410: retain the underlying events for editing (including
    // LastStanding), but don't give the very same death a second title.
    for (size_t j = 0; j < c.kinds.size(); ++j) {
      bool show = false;
      for (int i : c.events) {
        const auto& e = ev[size_t(i)];
        if (e.kind != c.kinds[j]) continue;
        bool same = false;
        for (int k : c.events) {
          const auto& u = ev[size_t(k)];
          if (u.kind == Kind::Unlucky && u.last.n >= e.first.n && u.last.n <= e.last.n &&
              (e.kind == Kind::LastStanding || (u.seats & (e.victims ? e.victims : e.seats)))) same = true;
        }
        if (!same || e.kind == Kind::Unlucky || e.kind == Kind::KeyScramble) show = true;
      }
      if (show) {
        r.kinds.push_back(c.kinds[j]);
        r.counts.push_back(c.counts[j]);
      }
    }
    r.seats = c.seats;
    r.talk = c.talk;
    r.star = c.star;
    r.talkers = c.talkers;
    r.score = c.score;
    for (int i : c.events)   // [3.7 P-VIDEO1]
      if (i >= 0 && size_t(i) < ev.size()) {
        if (std::find(r.kinds.begin(),r.kinds.end(),ev[size_t(i)].kind) != r.kinds.end())
          r.who.push_back(moments::who_of(ev[size_t(i)]));
        r.events.push_back(ev[size_t(i)]);
      }
    decisive_of(ev, c.events, &r.at, &r.focus);   // [3.7 P-OZET]
    out.push_back(std::move(r));
  }
  rows_.swap(out);
  ++version_;
}

const std::vector<Row>& List::rows(double now_s, double min_gap_s) {
  if (dirty_ && (complete_ || version_ == 0 || now_s - last_s_ >= min_gap_s)) {
    dirty_ = false;
    last_s_ = now_s;
    recompute();
  }
  return rows_;
}

}  // namespace blt2::replay::hl
