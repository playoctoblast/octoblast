// app20/voice/jitter.cpp -- see jitter.h.
#include "voice/jitter.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "voice/wire.h"

namespace blt2::voice {

namespace {
constexpr int64_t kNoMargin = std::numeric_limits<int64_t>::max();
constexpr int64_t kFrameUs = int64_t(kFrameMs) * 1000;
}  // namespace

int JitterBuffer::depth() const {
  int n = 0;
  for (const Slot& s : slots_) n += s.full ? 1 : 0;
  return n;
}

bool JitterBuffer::lowest(uint32_t* seq) const {
  bool any = false;
  uint32_t best = 0;
  for (const Slot& s : slots_) {
    if (!s.full) continue;
    if (!any || int32_t(s.seq - best) < 0) best = s.seq;
    any = true;
  }
  if (any) *seq = best;
  return any;
}

bool JitterBuffer::has(uint32_t seq) const {
  const Slot& s = slots_[seq % kSlots];
  return s.full && s.seq == seq;
}

void JitterBuffer::clear() {
  for (Slot& s : slots_) s.full = false;
  end_seen_ = false;
  conceal_run_ = 0;
  slip_ = 0;
  reset_margins();
  // [3.6 J-SESLI] the pre-roll and the catch-up belong to one spurt
  kept_head_ = kept_n_ = 0;
  catchup_ = 0;
  last_frame_ = last_skip_ = false;
}

// [3.6 J-SESLI] the shrink's skip (and the catch-up's): the next frame is handed over for decoding only, and every frame
// after it plays one tick earlier (20 ms less margin each)
void JitterBuffer::skip_next(Pop* r) {
  Slot& q = slots_[next_ % kSlots];
  last_skip_ = true;
  last_skip_seq_ = next_;
  last_skip_level_ = q.level;
  last_skip_start_ = fresh_;
  skipped_.swap(q.opus);
  q.full = false;
  r->skipped = &skipped_;
  ++next_;
  if (cur_min_us_ != kNoMargin) cur_min_us_ -= kFrameUs;
  if (prev_min_us_ != kNoMargin) prev_min_us_ -= kFrameUs;
}

void JitterBuffer::keep(uint32_t seq, uint8_t level, bool start, std::vector<uint8_t>* opus) {
  if (kept_n_ == kPreroll) {   // the oldest goes: the pre-roll holds the last kPreroll frames
    kept_head_ = (kept_head_ + 1) % kPreroll;
    --kept_n_;
  }
  Kept& k = kept_[size_t((kept_head_ + kept_n_) % kPreroll)];
  k.seq = seq;
  k.level = level;
  k.start = start;
  k.opus.swap(*opus);
  ++kept_n_;
}

void JitterBuffer::note_heard() {
  kept_head_ = kept_n_ = 0;
  last_frame_ = last_skip_ = false;
}

void JitterBuffer::note_unheard() {
  if (last_skip_) keep(last_skip_seq_, last_skip_level_, last_skip_start_, &skipped_);
  if (last_frame_) keep(last_seq_out_, last_level_, last_start_, &out_);
  last_frame_ = last_skip_ = false;
}

int JitterBuffer::rewind(int* added_out) {
  if (added_out) *added_out = 0;
  last_frame_ = last_skip_ = false;
  if (kept_n_ == 0 || state_ != State::Playing) {
    kept_head_ = kept_n_ = 0;
    return 0;
  }
  // the window: every buffered frame and every restored one inside [first, first + kSlots) (one slot per seq % kSlots)
  uint32_t hi = kept_[size_t((kept_head_ + kept_n_ - 1) % kPreroll)].seq;
  for (const Slot& q : slots_) {
    if (q.full && int32_t(q.seq - hi) > 0) hi = q.seq;
  }
  while (kept_n_ > 0 && int32_t(hi - kept_[size_t(kept_head_)].seq) >= kSlots) {
    kept_head_ = (kept_head_ + 1) % kPreroll;
    --kept_n_;
  }
  if (kept_n_ == 0) {
    kept_head_ = 0;
    return 0;
  }
  const uint32_t first = kept_[size_t(kept_head_)].seq;
  int n = 0;
  for (int i = 0; i < kept_n_; ++i) {
    Kept& k = kept_[size_t((kept_head_ + i) % kPreroll)];
    Slot& q = slots_[k.seq % kSlots];
    if (q.full) continue;   // (never inside the window) a buffered frame is never overwritten
    q.full = true;
    q.seq = k.seq;
    q.level = k.level;
    q.arrival_us = 0;
    q.rewound = true;
    q.opus.swap(k.opus);
    ++n;
  }
  // the next tick would have played next_; after the second pop of this tick it plays first + 1
  const int added = std::max(0, int(int32_t(next_ - first)) - 1);
  fresh_ = kept_[size_t(kept_head_)].start;
  next_ = first;
  kept_head_ = kept_n_ = 0;
  conceal_run_ = 0;
  if (added > 0) {
    catchup_ = std::min(kSlots, catchup_ + added);
    reset_margins();   // every later frame plays `added` ticks later: no shrink before a fresh 1 s of margins
    ++rewinds;
    rewound += uint64_t(added);
  }
  if (added_out) *added_out = added;
  return n;
}

void JitterBuffer::add_catchup(int frames) {
  if (state_ == State::Playing && frames > 0) catchup_ = std::min(kSlots, catchup_ + frames);
}

void JitterBuffer::reset_margins() {
  cur_min_us_ = prev_min_us_ = kNoMargin;
  cur_n_ = prev_n_ = 0;
  cooldown_ = 0;
  loud_wait_ = 0;
}

bool JitterBuffer::start_due(uint64_t now_us) const {
  const int d = depth();
  return d >= prefill_ || (d > 0 && now_us - first_us_ >= uint64_t(prefill_ * kFrameMs + kFrameMs) * 1000);
}

bool JitterBuffer::ready(uint64_t now_us) const {
  return state_ == State::Playing || (state_ == State::Buffering && start_due(now_us));
}

void JitterBuffer::push(uint64_t now_us, uint32_t seq, uint8_t flags, uint8_t level, const uint8_t* opus, size_t n) {
  if (flags & frame_flag::End) {
    end_seen_ = true;
    last_arrival_us_ = now_us;
    return;
  }
  const bool in_window = state_ != State::Idle && int32_t(seq - next_) >= 0 && int32_t(seq - next_) < kSlots;
  const bool new_spurt = state_ == State::Idle || end_seen_ || ((flags & frame_flag::Start) && !in_window);
  if (new_spurt) {
    clear();
    state_ = State::Buffering;
    next_ = seq;
    first_us_ = now_us;
    fresh_ = true;
    have_transit_ = false;   // jitter is measured inside a spurt (the frame counter may jump between spurts)
  }
  // arrival jitter (RFC 3550): transit = arrival - send time, the send time being seq * 20 ms
  const double transit = double(now_us) / 1000.0 - double(seq) * kFrameMs;
  if (have_transit_ && int32_t(seq - last_seq_) > 0) {
    const double d = std::fabs(transit - last_transit_ms_);
    jitter_ms_ += (d - jitter_ms_) / 16.0;
  }
  if (!have_transit_ || int32_t(seq - last_seq_) > 0) {
    have_transit_ = true;
    last_transit_ms_ = transit;
    last_seq_ = seq;
  }
  // one frame of slack on any link, plus 2.5 x the jitter (the start of a spurt; the slips and shrinks adapt it after)
  const int p = 1 + int(std::ceil(2.5 * jitter_ms_ / kFrameMs));
  prefill_ = p < 2 ? 2 : (p > 6 ? 6 : p);
  last_arrival_us_ = now_us;
  if (int32_t(seq - next_) < 0) {
    ++late_drops;
    return;
  }
  if (int32_t(seq - next_) >= kSlots) {   // far ahead: give up the oldest positions
    const uint32_t new_next = seq - kSlots + 1;
    for (Slot& s : slots_) {
      if (s.full && int32_t(s.seq - new_next) < 0) {
        s.full = false;
        ++overflow_drops;
      }
    }
    next_ = new_next;
  }
  Slot& s = slots_[seq % kSlots];
  if (s.full && s.seq == seq) return;   // a duplicate keeps the first arrival
  s.full = true;
  s.seq = seq;
  s.level = level;
  s.arrival_us = now_us;
  s.rewound = false;
  s.opus.assign(opus, opus + n);
}

JitterBuffer::Pop JitterBuffer::pop(uint64_t now_us) {
  Pop r;
  last_frame_ = last_skip_ = false;   // [3.6 J-SESLI] note_unheard() keeps only what this pop hands out
  if (state_ == State::Idle) return r;
  if (state_ == State::Buffering) {
    if (!start_due(now_us)) {
      if (depth() == 0 && now_us - last_arrival_us_ > 400000) {   // nothing ever came
        clear();
        state_ = State::Idle;
      }
      return r;
    }
    uint32_t lo = 0;
    if (lowest(&lo)) next_ = lo;
    state_ = State::Playing;
    slip_ = 0;
    reset_margins();
  }
  // the shrink: every frame of the last 1-2 s was here 20 ms + headroom before its tick, so one tick less delay keeps
  // them in time. Skip the next frame (when the one after it is here too), a quiet one if one comes within kLoudWait.
  const int64_t window_min = std::min(cur_min_us_, prev_min_us_);
  // [3.6 J-SESLI] the catch-up first: the delay a rewind (or a stopped device) added goes at the next quiet frames, one per
  // tick and only while the frame after the skipped one is here (catchup_ counts exactly the ticks that were added)
  if (catchup_ > 0 && has(next_) && has(next_ + 1) && slots_[next_ % kSlots].level <= kQuietLevel) {
    skip_next(&r);
    --catchup_;
    ++catchups;
  } else if (prev_n_ >= kShrinkBlock && cooldown_ == 0 && window_min != kNoMargin && window_min >= kFrameUs + kHeadroomUs &&
             has(next_) && has(next_ + 1)) {
    Slot& q = slots_[next_ % kSlots];
    if (q.level <= kQuietLevel || ++loud_wait_ >= kLoudWait) {
      skip_next(&r);
      ++shrinks;
      slip_ = std::max(0, slip_ - 1);
      catchup_ = std::max(0, catchup_ - 1);
      cooldown_ = kShrinkCooldown;
      loud_wait_ = 0;
    }
  }
  Slot& s = slots_[next_ % kSlots];
  if (s.full && s.seq == next_) {
    if (!s.rewound) {   // [3.6 J-SESLI] a rewound frame's margin is the rewind's, not the link's
      const int64_t margin = int64_t(now_us) - int64_t(s.arrival_us);
      cur_min_us_ = std::min(cur_min_us_, margin);
      if (++cur_n_ >= kShrinkBlock) {
        prev_min_us_ = cur_min_us_;
        prev_n_ = cur_n_;
        cur_min_us_ = kNoMargin;
        cur_n_ = 0;
      }
    }
    if (cooldown_ > 0) --cooldown_;
    out_.swap(s.opus);
    s.full = false;
    r.out = Out::Frame;
    r.opus = &out_;
    r.level = s.level;
    r.reset_decoder = fresh_;
    last_frame_ = true;   // [3.6 J-SESLI]
    last_seq_out_ = next_;
    last_level_ = s.level;
    last_start_ = fresh_;
    fresh_ = false;
    ++next_;
    ++played;
    conceal_run_ = 0;
    return r;
  }
  if (depth() > 0) {   // a hole with later frames: lost, conceal it
    r.out = Out::Conceal;
    ++next_;
    ++concealed;
    if (++conceal_run_ > 5) {
      uint32_t lo = 0;
      if (lowest(&lo)) next_ = lo;
      conceal_run_ = 0;
    }
    return r;
  }
  // nothing buffered
  if (end_seen_ || now_us - last_arrival_us_ > kIdleUs) {
    clear();
    state_ = State::Idle;
    return r;
  }
  r.out = Out::Conceal;
  if (slip_ < kMaxSlip) {   // late, not lost (in-order path): PLC now, the frame at the next tick
    ++slip_;
    ++slips;
    r.slip = true;
    reset_margins();   // the delay grew because a frame came late: no shrink before a fresh 1 s of margins
    return r;
  }
  ++next_;   // waited long enough: give the frame up (it is dropped as late if it still comes)
  ++concealed;
  return r;
}

}  // namespace blt2::voice
