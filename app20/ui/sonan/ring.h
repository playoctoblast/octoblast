// app20/ui/sonan/ring.h -- the Son An prototype's memory (V3_SONRASI B12, PLAN 8.1 rulings 101-102; docs/v31/w1_SONAN.md).
//
// Per player of the round: a ring of crops that follow the bomber, cut from the DS picture the host presented (the CPU
// pixels it hands over with ui::sonan_feed; the stacked 256x384 picture), recorded at 59.8261 / step frames per second
// (step 2 = 29.9 fps, the owner's 30). Death and position come from the RAM snapshot the UI already gets
// (UiFrameInput::match.ram, session/ram_view: read only), so nothing here reads or writes emulated state and the
// lockstep never sees it. The emulator is never rewound: what the board shows is what this ring kept.
//
//  * alive player   [SONAN-35, ruling 169] EVERY player alive when the round is DECIDED (UiRamSnapshot::decided: the game's
//                   end-of-round sequence starts, the key is delivered, time is up; ~6 s of victory pose and banners
//                   follow) gets the same clip: the recorder keeps going for post_ms (1 s) after that round-ending frame
//                   and then stops, so the clip is the round-ending frame, the 1 s after it and the seconds before,
//                   alive_ms (8 s) in all (7 s + the frame + 1 s, the same shape as a death clip). All survivors record
//                   on the same DS frames and stop on the same one, and the clips are cut to one common length, so they
//                   cover the same span (the same first and last crop) and play in sync on the board. A survivor killed
//                   within kDecideGrace frames after the rise (the word read early) is a death clip instead. Without the
//                   signal (never seen undecided, or never set) it keeps recording until the battle view ends. A track
//                   starts at the first frame the bomber is seen alive, so a stale screen with dead bombers allocates
//                   nothing;
//  * dead player    recording goes on for post_ms (1 s) after the death edge (alive true -> false), then the ring is
//                   frozen: it holds pre_ms + post_ms (7 s + 1 s) around the death. A respawn (alive again) thaws it,
//                   so the clip is always the player's last death.
//  * memory only    the rings are allocated when a round's battle view starts and freed when the next round starts,
//                   when the match ends (the state leaves Match / MatchMenu) or 10 s after the round-end screen went
//                   without a new round (The Result, menus).
//
// Plain C++17, std only (no ImGui): the board (sonan.cpp) decodes frames into ImGui RGBA bytes.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "ui/ui_input.h"

namespace blt2::ui::sonan {

// How a crop is kept. Rgba: 4 B/px as ImGui wants it (reference). Rgb565: 2 B/px (the DS 2D picture is RGB555, so this
// is lossless for it). Pal8: 1 B/px + a 256-entry RGB565 palette per frame; lossless up to 256 colours, else the colour
// key is coarsened (one bit per channel at a time) for that frame and counted in Stats::pal_coarse.
enum class Fmt : uint8_t { Rgba, Rgb565, Pal8 };
const char* to_string(Fmt f);

constexpr double kDsFps = 59.8261;

struct Knobs {
  int tile = 128;     // crop edge in DS pixels (32..192, a multiple of 8); the owner's draft 128x128
  int step = 2;       // record every step-th DS frame (1 = 59.8 fps, 2 = 29.9, 3 = 19.9, 4 = 15.0)
  Fmt fmt = Fmt::Rgb565;
  int pre_ms = 7000;  // before the death (owner: 7 s)
  int post_ms = 1000; // after the death (owner: 1 s)
  int alive_ms = 8000;  // a survivor's last seconds (owner: 8 s)

  double fps() const { return kDsFps / double(step < 1 ? 1 : step); }
  int frames(int ms) const;      // ms at the record rate, rounded
  int pre() const { return frames(pre_ms); }
  int post() const { return frames(post_ms); }
  int cap() const;               // ring frames per player: max(pre + post, alive)
  size_t slot_bytes() const;     // bytes of one kept crop in `fmt`
};
// BLT2_SONAN_TILE (pixels), BLT2_SONAN_FPS (60 / 30 / 20 / 15 -> step 1 / 2 / 3 / 4), BLT2_SONAN_FMT (rgba | rgb565 |
// pal8); unknown or out-of-range values keep the defaults. TEST knobs only (the host gates the whole feature).
Knobs knobs_from_env();

struct ClipInfo {
  int slot = -1;
  bool died = false;     // the clip is a death clip (pre + post around the death)
  int frames = 0;        // frames in the clip (<= cap)
  int death_at = -1;     // index of the first frame recorded after the death edge (-1: alive at the end)
  int end_at = -1;       // [SONAN-35] a survivor's clip: index of the round-ending frame (the first crop written once the round
                         // was decided; the 1 s after it follows); -1: a death clip, or no decision seen
  bool cpu = false;      // the game's COM (RamKind::Cpu in the last battle frame)
};

struct Stats {
  uint64_t rec_frames = 0;       // recorded DS frames (all players at once) this round
  uint64_t tile_frames = 0;      // crops encoded this round
  double enc_us_sum = 0;         // CPU time of one recorded DS frame (all players): sum and max
  double enc_us_max = 0;
  uint64_t decided_at = 0;       // rec_frames when the round was decided (0: no decision seen; survivors cut at the end screen)
  uint64_t tail_frames = 0;      // [SONAN-35] recorded frames after the decision (the survivors' +1 s, a late death's +1 s)
  uint64_t enc_max_at = 0;       // the recorded frame (1-based, this round) of that max
  uint64_t enc_over_1ms = 0;     // recorded frames whose encode took over 1 ms / over 4 ms (the tail)
  uint64_t enc_over_4ms = 0;
  uint64_t pal_coarse = 0;       // Pal8: crops that needed a coarser colour key
  int pal_max_colours = 0;       // the most distinct RGB565 colours seen in one crop (every format counts them)
  uint64_t blocks_same = 0;      // 8x8 blocks equal to the same track's previous crop at the same origin (codec study)
  uint64_t blocks_total = 0;
  uint64_t origin_moves = 0;     // crops whose origin differs from the track's previous crop
  size_t bytes = 0;              // ring bytes allocated now
  size_t bytes_peak = 0;         // the most allocated at once (this process)
  int rounds = 0;                // rounds recorded (resets) since the process started
};

class Recorder {
 public:
  void configure(const Knobs& k);
  const Knobs& knobs() const { return k_; }

  // One host frame. top/bottom: the DS screens (0xAARRGGBB, 256x192 each) or nullptr (nothing to record this frame);
  // ds_frame: the session's frame count of those pixels (the same number again = no new frame: paused, stalled);
  // round_end: the round-end waiting screen is up (UiOkWait::active); in_match: the state is Match / MatchMenu.
  void observe(const uint32_t* top, const uint32_t* bottom, uint64_t ds_frame, const UiRamSnapshot& ram, bool round_end,
               bool in_match, double now_s);

  // The clips of the last round, in slot order (valid until the next reset).
  int clips() const { return n_clips_; }
  const ClipInfo& clip(int i) const { return clip_[size_t(i)]; }
  bool has_clips() const { return n_clips_ > 0; }
  int own_slot() const { return own_slot_; }   // this device's seat in the last battle frame (UiRamSnapshot::own_slot)
  // Frame `i` of clip `c` (0 <= i < frames) as tile x tile pixels in ImGui RGBA32 byte order (R, G, B, A).
  void decode(int c, int i, uint32_t* rgba) const;

  void reset();   // frees every ring (also the destructor's work)
  const Stats& stats() const { return st_; }
  std::string summary() const;   // one log line: knobs, clips, bytes, encode cost, colours, codec study

 private:
  // Tail: alive at the decision, recording its last second (the round-ending frame and post_ms after it); Cut: that ended
  enum class St : uint8_t { Off, Alive, Dying, Frozen, Tail, Cut };
  struct Track {
    St st = St::Off;
    std::unique_ptr<uint8_t[]> buf;   // cap * slot_bytes
    uint64_t count = 0;               // crops written this round (ring index = count % cap)
    int64_t death_count = -1;         // `count` at the death edge
    int64_t end_count = -1;           // [SONAN-35] `count` at the decision (the round-ending frame's crop is this index)
    int post_left = 0;
    int cx = 128, cy = 192;           // last crop centre (stacked picture)
    int ox = -1, oy = -1;             // origin of the previous crop (codec study)
    std::unique_ptr<uint16_t[]> prev; // previous crop as RGB565 (codec study)
    bool cpu = false;
  };
  void begin_round();
  void record(const uint32_t* top, const uint32_t* bottom);
  void encode(Track& t, int s, const uint32_t* top, const uint32_t* bottom);
  void finish_clips();

  Knobs k_;
  int cap_ = 0;
  size_t slot_ = 0;
  std::array<Track, kMaxPlayers> tr_{};
  std::array<ClipInfo, kMaxPlayers> clip_{};
  int n_clips_ = 0;
  bool recording_ = false;            // a round's battle view is being recorded
  bool saw_round_end_ = false;        // the round-end screen showed since the battle view
  bool saw_undecided_ = false;        // a valid frame of this round had decided == false (a stale word is not a decision)
  uint64_t decided_frame_ = 0;        // DS frame of the rise
  static constexpr uint64_t kDecideGrace = 4;   // DS frames after the rise in which a death edge still counts
  bool decided_ = false;              // the decision was seen this round: survivors' tracks are cut
  double round_end_gone_at_ = -1;     // wall clock when that screen went (the 10 s free rule)
  uint64_t last_frame_ = 0;
  uint64_t last_rec_ = 0;
  bool have_frame_ = false;
  bool have_rec_ = false;
  int invalid_frames_ = 0;            // DS frames without a valid RAM snapshot since the last valid one
  int own_slot_ = 0;
  Stats st_;
  std::unique_ptr<uint16_t[]> scratch_;   // one crop as RGB565
};

}  // namespace blt2::ui::sonan
