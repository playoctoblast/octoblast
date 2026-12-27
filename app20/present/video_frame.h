// app20/present/video_frame.h -- [3.5 VIDEO-CERCEVE] the picture of one exported video frame, on the CPU (rulings 204, 207;
// docs/v35/VIDEO-CERCEVE.md; the approved mockup docs/v35/tasarim/video_anahtar_tasarim.html, variant A1).
//
// "Videoya çevir" runs on a thread of its own with no GL context (host/desktop/video_export.h), so the display filters and the
// frame are drawn here in plain C++:
//   * filter_screen(): one 256x192 DS screen into a w x h rect with one of the app's display filters ("Filtresiz" = the app's
//     Standart, nearest; xBRZ and HQx = the CPU forms of present/xbrz.h and present/hqx.h at the factor the GPU chain picks for
//     that rect, then the same bilinear draw; CRT = present/filter_chain.cpp's CRT shader, line for line). The filter touches
//     the game picture only.
//   * Renderer: the whole frame. Bare (Çerçeve "Yok"): the two screens stacked, 4x (1024x1536), as before. Framed (A1): 1920x1080,
//     the two screens stacked in the middle at x2.75 (704x1056), on the left the "Oyuncular" panel (seat order, the game's
//     colour dot, the name, round wins, eliminated, the key carrier as the in-match list draws it), on the right the Octoblast
//     mark, the room, "Tur n / N", the match clock, the mode line and "Tekrar · <date>". The app's theme colours (ui/theme.h,
//     copied below and checked by video_frame_tests), the app's fonts (assets/fonts, stb_truetype), no game art outside the
//     two DS screens.
//   * PanelTracker: the panel's values from the replay as it plays: read-only views the session already gives every host
//     (UiRamSnapshot, UiKarne) and the replay's progress. Nothing here reads or writes emulated state itself.
// Nothing here is a network or simulation identity input (present/ is outside both lists).
#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ui/ui_input.h"   // DisplayFilter, UiRamSnapshot, UiKarne

namespace blt2::present::video {

inline constexpr int kDsW = 256, kDsH = 192;
inline constexpr int kBareScale = 4;                       // Çerçeve "Yok": 1024x1536 (unchanged)
inline constexpr int kFramedW = 1920, kFramedH = 1080;     // Çerçeve A1
inline constexpr int kFramedDsX = 608, kFramedDsY = 12;    // the stacked screens' top-left corner in A1
inline constexpr int kFramedDsW = 704, kFramedDsH = 528;   // one screen at x2.75
// [3.7 P-VIDEO2] «Kalite: Yüksek»: A1 drawn at twice the size (3840x2160, a screen at x5.5; text and shapes drawn at that size), the bare
// picture 6x (1536x2304: xBRZ's largest factor, so every pixel is the filter's own)
inline constexpr int kFramedHigh = 2;
inline constexpr int kBareScaleHigh = 6;

// One DS screen `src` (256x192 words 0x??RRGGBB) with filter `f` into the w x h rect at `dst` (words 0xFFRRGGBB = BGRA bytes,
// `stride` words per row), output rows [row0, row1) only (the bands of a parallel run; the result does not depend on the
// banding). `mask_x0` = the rect's x in the whole picture (the CRT grille follows the picture's columns, as gl_FragCoord.x).
// DisplayFilter::Standard = "Filtresiz".
void filter_screen(DisplayFilter f, const uint32_t* src, int w, int h, uint32_t* dst, size_t stride, int row0, int row1,
                   int mask_x0 = 0);
inline void filter_screen(DisplayFilter f, const uint32_t* src, int w, int h, uint32_t* dst, size_t stride) {
  filter_screen(f, src, w, h, dst, stride, 0, h, 0);
}
// The k-times factor the filter uses for a w x h rect (the GPU chain's auto rule): xBRZ 2..6, HQx 2..4, else 0.
int filter_factor(DisplayFilter f, int w, int h);

// The texts of the frame, resolved by the app in the player's language (app_state.cpp builds them; English proposals for the
// owner in docs/v35/VIDEO-CERCEVE.md). `{n}` in players_fmt is the player count.
struct FrameText {
  std::string players = "Oyuncular";
  std::string room_label = "Oda";
  std::string round_label = "Tur";
  std::string clock_label = "Süre";
  std::string eliminated = "elendi";
  std::string mode_battle = "Savaş";
  std::string mode_teams = "Takım savaşı";
  std::string mode_key = "Anahtar oyunu";
  std::string players_fmt = "{n} oyuncu";
  std::string cpu = "CPU";
  std::string room;          // the room's name ("Tek oyunculu" / "Adsız oda" when the recording has none)
  std::string replay_line;   // "Tekrar · 26 Kas 20:35"
  // who sat at each seat (= DS aid, bomber colour), as the replay player's list shows them (app_state.cpp: the recording's seat
  // map, else the header's players by slot); "" = not named. seat_map: the recording carries the room's seat map (a named
  // seat is that player's even when the RAM kind byte says "computer": KARNE-CPU)
  std::array<std::string, kMaxPlayers> names{};
  bool seat_map = false;
  int rounds = 0;            // the rounds of the recording (round_start marks); 0 = not known ("Tur n")
};

struct SeatView {
  bool present = false;
  bool dead = false;         // eliminated in the round being played (shown only while a battle is on)
  bool key = false;          // carries the key (key rule, a round open)
  bool cpu = false;
  uint16_t wins = 0;         // rounds won in the current game (the game's own winners mask of each closed round)
  std::string name;
  bool operator==(const SeatView& o) const {
    return present == o.present && dead == o.dead && key == o.key && cpu == o.cpu && wins == o.wins && name == o.name;
  }
};
struct PanelState {
  std::array<SeatView, kMaxPlayers> seat{};
  int players = 0;           // seats in the game (0 = not known yet: the rows of the named seats)
  int round = 0;             // 1-based, 0 = before the first round
  uint32_t clock_s = 0;      // the match clock: seconds since the replay's first frame
  uint8_t mode = 0;          // 0 battle, 1 teams, 2 key
  bool operator==(const PanelState& o) const {
    return seat == o.seat && players == o.players && round == o.round && clock_s == o.clock_s && mode == o.mode;
  }
};

// Follows the replay frame by frame (export thread). `update` after every emulated frame; `state()` is the frame's panel (a new
// object only when something shown changed, so the writer's queue and the renderer's cache share the unchanged ones).
class PanelTracker {
 public:
  explicit PanelTracker(const FrameText& t);
  void update(const UiRamSnapshot& ram, const UiKarne& karne, int round, uint32_t t_ms);
  std::shared_ptr<const PanelState> state() const { return cur_; }

 private:
  FrameText t_;
  std::shared_ptr<const PanelState> cur_;
  std::array<uint16_t, kMaxPlayers> wins_{};
  std::array<bool, kMaxPlayers> cpu_{};
  std::array<uint8_t, kMaxPlayers> reads_{};   // [3.7 Z-FILM] battle reads in a row that say otherwise than cpu_ (a seat with a name)
  uint32_t game_ = 0;
  uint32_t results_seen_ = 0;
  bool results_init_ = false;
  int players_ = 0;
};

// A few worker threads for the bands of one frame (the export thread waits for them; nothing outlives run()).
class Workers {
 public:
  explicit Workers(int threads);
  ~Workers();
  int size() const { return int(threads_.size()) + 1; }
  // fn(i) for i in [0, n), on the workers and the calling thread; returns when all are done
  void run(int n, const std::function<void(int)>& fn);

 private:
  void loop();
  std::vector<std::thread> threads_;
  std::mutex mu_;
  std::condition_variable cv_, done_cv_;
  const std::function<void(int)>* fn_ = nullptr;
  int n_ = 0, next_ = 0, busy_ = 0;
  uint64_t gen_ = 0;
  bool quit_ = false;
};

class Renderer {
 public:
  // `fonts_dir` = <assets>/fonts (the app's four faces); a face that does not load leaves its texts out (fonts_ok() false, the
  // job logs it) and the frame is drawn without them. `threads` = workers for the filter bands (0 = none).
  // [3.7 P-VIDEO2] `high` = «Kalite: Yüksek» (kFramedHigh / kBareScaleHigh)
  Renderer(bool framed, DisplayFilter filter, FrameText text, const std::string& fonts_dir, int threads, bool high = false);
  ~Renderer();
  int width() const;
  int height() const;
  bool fonts_ok() const;
  std::string fonts_error() const;
  // The whole picture into `dst` (BGRA bytes, `stride` bytes per row, width() x height()): `stacked` = the top screen over the
  // bottom one (256x384 words), `st` = the panel of that frame (nullptr = the last one / none; ignored when bare).
  void render(const uint32_t* stacked, const PanelState* st, uint8_t* dst, size_t stride);
  // The panels alone (the DS rect left as it is in `dst`): the tests and the evidence stills.
  void render_panels(const PanelState* st, uint8_t* dst, size_t stride);

 private:
  struct Impl;
  std::unique_ptr<Impl> d_;
};

// [3.7 P-VIDEO1] the caption of a moment in a video ("Tur 3 · Çoklu öldürme" over "Ali → Veli, Can"), drawn over a finished picture of the
// Renderer's size: framed (A1) as a card in the right panel under the match clock, never on the two game screens; bare as a band on
// the seam of the two screens (in a battle: the wall between the halves of the arena). The app's font; the letters shrink and the lines wrap until both texts fit. Any job may use it.
struct CaptionText {
  std::string title, names;   // names may be empty
  int edge = 0;   // bare summary: -1 top, +1 bottom, 0 divider
  bool operator==(const CaptionText& o) const { return title == o.title && names == o.names && edge == o.edge; }
};
struct CaptionBox {
  int x = 0, y = 0, w = 0, h = 0;
};
class CaptionPainter {
 public:
  CaptionPainter(bool framed, const std::string& fonts_dir, bool high = false);   // [3.7 P-VIDEO2] high: as the Renderer's
  ~CaptionPainter();
  bool fonts_ok() const;
  // the card this text gets and the letters' size in it (the tests), in the Normal picture's pixels: the same layout in both qualities
  CaptionBox box(const CaptionText& t);
  float title_em(const CaptionText& t);
  bool whole(const CaptionText& t);   // nothing was cut with "…"
  void draw(const CaptionText& t, float alpha, uint8_t* dst, size_t stride);   // alpha 0..1

 private:
  struct Impl;
  std::unique_ptr<Impl> d_;
};

// [3.7 Z-FILM] the match commentator (docs/v37/Z-FILM.md, ruling 456): a small bomb with headphones in the lower left corner of the GAME picture
// (`upper`: the upper left one) and a speech bubble to its right with one line. The same place in the framed and the bare video; drawn as the
// caption is: vector shapes and the app's font, over a finished picture of the Renderer's size
struct BubbleText {
  std::string text;
  bool upper = false;
  std::string who;   // [3.7 Z-ANAHTAR] the player whose own words they are: a yellow tag on the bubble's upper edge ("" = the commentator's words, no tag)
  bool operator==(const BubbleText& o) const { return text == o.text && upper == o.upper && who == o.who; }
};
class BubblePainter {
 public:
  BubblePainter(bool framed, const std::string& fonts_dir, bool high = false);
  ~BubblePainter();
  bool fonts_ok() const;
  // the app's font has every letter of it (a line it cannot show is not shown at all)
  bool can(const std::string& text) const;
  bool can_name(const std::string& who) const;   // [3.7 Z-ANAHTAR] a name the tag's font cannot write is not shown, its line is
  // everything it takes, the bomb and the bubble, in the Normal picture's pixels
  CaptionBox box(const BubbleText& t);
  int lines(const BubbleText& t);
  float em(const BubbleText& t);
  bool whole(const BubbleText& t);   // the line fits with nothing cut out of a word
  void draw(const BubbleText& t, float alpha, uint8_t* dst, size_t stride);

 private:
  struct Impl;
  std::unique_ptr<Impl> d_;
};

// [3.7 P-OZET] «Maç özeti» (docs/v37/P-OZET.md): the zoom of the slow part and the end card.
// zoom_screens: the game screens' area of a finished picture (screens_box: framed, the stacked screens of A1; bare, the whole picture)
// shows the rectangle `v` of the stacked 256x384 picture, bilinear; the panels and anything outside that area stay as they are.
struct ZoomRect {
  float x = 0, y = 0, w = float(kDsW), h = float(kDsH * 2);
  bool whole() const { return w >= float(kDsW) - 0.01f && h >= float(kDsH * 2) - 0.01f; }
};
CaptionBox screens_box(bool framed, bool high);   // in the picture's own pixels
void zoom_screens(bool framed, bool high, const ZoomRect& v, uint8_t* dst, size_t stride, std::vector<uint32_t>& scratch);
// The end card over the whole picture: the title ("Kazanan"), the winners' names, each with its bomber's colour dot (a team battle: the team's
// colour), up to three karne lines and a footer (the room and the date). The app's fonts; alpha 0..1 fades it in over the picture under it.
struct CardName {
  std::string name;
  int colour = 0;            // a bomber colour, 0..7 (the panel's dots)
  bool operator==(const CardName& o) const { return name == o.name && colour == o.colour; }
};
struct CardText {
  std::string title;
  std::vector<CardName> names;
  std::vector<std::string> lines;
  std::string footer;
  bool operator==(const CardText& o) const { return title == o.title && names == o.names && lines == o.lines && footer == o.footer; }
};
class CardPainter {
 public:
  CardPainter(bool framed, const std::string& fonts_dir, bool high = false);
  ~CardPainter();
  bool fonts_ok() const;
  void draw(const CardText& t, float alpha, uint8_t* dst, size_t stride);

 private:
  struct Impl;
  std::unique_ptr<Impl> d_;
};

}  // namespace blt2::present::video
