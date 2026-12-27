// app20/voice/jitter.h -- the per-speaker jitter buffer of the voice playout (V3-VOICE). Pure logic (no codec, no
// clock of its own), so tests drive it frame by frame.
//
// [v3/voice-fix] (AIR30-V1, PLAN 8.1 ruling 89; docs/V3_VOICEFIX.md) pop() is one tick of the engine's own 20 ms
// playout clock (voice/playout.h), not a request from the output device: the buffer decides on its own schedule, so a
// device that pulls 31 ms at once (the game's callback in a match) no longer makes a frame "urgent" 36 ms before it
// is played.
//
// A speaker's talk spurt: the first frame (or a START frame) opens it; playout begins at the first tick where
// `prefill` frames are buffered or the oldest one waited prefill*20 + 20 ms; then one frame per tick, in frame_seq
// order. Per tick:
//   Frame    the next frame is here: it plays.
//   slip     the next frame is not here and no later one is either: on the in-order relay path it is late, not lost.
//            Opus PLC fills this tick WITHOUT moving on, and the late frame plays at the next tick (the speaker's delay
//            grows by one frame). At most kMaxSlip frames above the spurt's start; beyond that, a conceal.
//   Conceal  the next frame is missing and later ones are here (lost), or the slips are used up: PLC, move on.
// The delay shrinks by one frame (one frame skipped, a quiet one when one comes within 2 s) when every frame played
// over the last 1-2 s was here at least 20 ms + kHeadroomUs before its tick: then it would still be in time one tick
// earlier. The spurt ends on END once drained, or after 200 ms with nothing arriving. The prefill adapts to the
// measured arrival jitter (RFC 3550 estimator): 2 frames on a quiet link, up to 6. Frames more than kSlots ahead push
// the oldest out (overflow): the buffer never holds more than kSlots frames.
//
// [3.6 J-SESLI] (VOICE8-4, RV-VOICE8-B, VF-R1; docs/v36/J-SESLI.md) the decode cap's pre-roll and the catch-up:
//   * after each pop the engine says whether the stream was decoded (note_heard) or skipped by the decode cap
//     (note_unheard, voice/stream_pick.h). A skipped stream keeps the frames it popped, up to kPreroll (500 ms, the
//     picker's swap window), so when it gets a place rewind() puts them back: a newly heard talker starts from the first
//     frame of its spurt (or 500 ms back), not from the middle of a word;
//   * the delay a rewind added (and the ticks the playout clock held because the device stopped pulling: add_catchup)
//     is taken back at the next quiet frames (level <= kQuietLevel), one per tick, while the frame after the skipped one
//     is here; the shrink above stays the fallback. A rewound frame's margin is not a measure of the link, so the shrink
//     ignores it.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace blt2::voice {

class JitterBuffer {
 public:
  static constexpr int kSlots = 32;                   // 640 ms of frames
  static constexpr int kMaxSlip = 8;                  // frames of delay a spurt may add by waiting (160 ms)
  static constexpr int kShrinkBlock = 25;             // frames per margin block; the shrink looks at the last two (1 s)
  static constexpr int64_t kHeadroomUs = 6000;        // what a frame must still have after a shrink
  static constexpr int kShrinkCooldown = 5;           // frames between two shrinks (one per 100 ms at most)
  static constexpr uint8_t kQuietLevel = 64;          // the sender's level byte below ~-45 dBFS: a frame to skip
  static constexpr int kLoudWait = 100;               // ticks a due shrink waits for a quiet frame (2 s)
  static constexpr uint64_t kIdleUs = 200000;         // nothing arrived for this long: the spurt is over
  static constexpr int kPreroll = 25;                 // [3.6 J-SESLI] frames a skipped stream keeps for a rewind (500 ms)

  enum class Out : uint8_t { None, Frame, Conceal };
  struct Pop {
    Out out = Out::None;
    const std::vector<uint8_t>* opus = nullptr;   // valid until the next push/pop (Out::Frame)
    // a frame skipped right before this one (a shrink): decode it and discard the samples, so the decoder's state
    // follows the stream (valid until the next push/pop)
    const std::vector<uint8_t>* skipped = nullptr;
    bool reset_decoder = false;                   // a new spurt starts with this frame
    bool slip = false;                            // Out::Conceal that waits for a late frame (no frame given up)
    uint8_t level = 0;
  };

  // A received frame. now_us = arrival time (any monotonic clock, the same as pop's).
  void push(uint64_t now_us, uint32_t seq, uint8_t flags, uint8_t level, const uint8_t* opus, size_t n);
  // One 20 ms tick of the playout clock.
  Pop pop(uint64_t now_us);
  // A buffering spurt would start playing at a tick now (the clock starts on it).
  bool ready(uint64_t now_us) const;

  // [3.6 J-SESLI] right after pop(): the popped audio was decoded (forget the pre-roll) / was skipped by the decode cap
  // (keep this tick's frames, the skipped one of a shrink included, for a rewind)
  void note_heard();
  void note_unheard();
  // [3.6 J-SESLI] put the kept frames back (oldest first, as many as fit the window). Call it right after this tick's
  // pop() and note_unheard(), then pop() again in the same tick: that pop plays the oldest kept frame (reset_decoder when
  // it is the spurt's first). Returns the frames restored (0: nothing kept, no second pop); *added = the ticks of delay
  // it adds (audio from before this tick), taken back as catch-up.
  int rewind(int* added = nullptr);
  // [3.6 J-SESLI] frames of delay to take back at the next quiet frames (the playout clock held a tick: the device
  // stopped pulling); bounded by kSlots
  void add_catchup(int frames);
  int catchup() const { return catchup_; }

  bool playing() const { return state_ == State::Playing; }
  bool active() const { return state_ != State::Idle; }
  int depth() const;
  int prefill() const { return prefill_; }
  int slip_frames() const { return slip_; }   // frames of delay the slips of this spurt added (net of shrinks)
  double jitter_ms() const { return jitter_ms_; }
  uint64_t late_drops = 0, overflow_drops = 0, concealed = 0, played = 0, slips = 0, shrinks = 0;
  uint64_t rewinds = 0, rewound = 0, catchups = 0;   // [3.6 J-SESLI] rewinds that added delay, ticks they added, catch-up skips

 private:
  enum class State : uint8_t { Idle, Buffering, Playing };
  struct Slot {
    bool full = false;
    uint32_t seq = 0;
    uint8_t level = 0;
    uint64_t arrival_us = 0;
    bool rewound = false;   // [3.6 J-SESLI] put back by rewind(): its margin says nothing about the link
    std::vector<uint8_t> opus;
  };
  // [3.6 J-SESLI] a frame a skipped stream popped (the pre-roll)
  struct Kept {
    uint32_t seq = 0;
    uint8_t level = 0;
    bool start = false;   // the spurt's first frame
    std::vector<uint8_t> opus;
  };
  bool lowest(uint32_t* seq) const;
  bool has(uint32_t seq) const;
  bool start_due(uint64_t now_us) const;
  void clear();
  void reset_margins();
  void skip_next(Pop* r);              // [3.6 J-SESLI] the shrink's skip (also the catch-up's)
  void keep(uint32_t seq, uint8_t level, bool start, std::vector<uint8_t>* opus);

  std::array<Slot, kSlots> slots_{};
  State state_ = State::Idle;
  uint32_t next_ = 0;
  bool end_seen_ = false;
  bool fresh_ = true;                // the next played frame starts a spurt (decoder reset)
  uint64_t first_us_ = 0, last_arrival_us_ = 0;
  int conceal_run_ = 0;
  int prefill_ = 2;
  double jitter_ms_ = 0;
  bool have_transit_ = false;
  double last_transit_ms_ = 0;
  uint32_t last_seq_ = 0;
  // the shrink: how early the played frames were here (arrival -> their tick), the minimum of the current block and of
  // the previous one
  int slip_ = 0;
  int64_t cur_min_us_ = 0, prev_min_us_ = 0;
  int cur_n_ = 0, prev_n_ = 0;
  int cooldown_ = 0, loud_wait_ = 0;
  std::vector<uint8_t> out_, skipped_;
  // [3.6 J-SESLI] what the last pop() handed out (for note_unheard), the pre-roll ring, the catch-up
  bool last_frame_ = false, last_skip_ = false, last_start_ = false, last_skip_start_ = false;
  uint32_t last_seq_out_ = 0, last_skip_seq_ = 0;
  uint8_t last_level_ = 0, last_skip_level_ = 0;
  std::array<Kept, kPreroll> kept_{};
  int kept_head_ = 0, kept_n_ = 0;   // oldest at kept_head_
  int catchup_ = 0;
};

}  // namespace blt2::voice
