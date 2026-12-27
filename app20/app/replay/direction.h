// app20/app/replay/direction.h -- [3.7 P-OZET2, P-OZET3] a story's pictures into the film (docs/v37/P-OZET3.md; rulings 399, 406, 407).
//
// Pure logic: the pictures' sets and the emulated seats' positions in, one entry per picture of the video out. Distances are DS pixels of the
// stacked 256x384 picture, times are pictures (one picture = 1/59.8261 s, of the recording or of the video).
//   * time: 1x, down to 1/3 around every Act beat over a 0.36 s ramp; two takes of a story meet in a short dissolve;
//   * camera: a row of shots, each one an aim (a place, a seat followed, the whole field) the camera eases to. The approach to a story's first
//     subject starts wide, takes 2.0..2.5 s and is over before the event; a close shot keeps creeping in, it never stands still;
//   * sound: the game's own, read at the same speed as the pictures, so its pitch falls with them (ruling 406).
#pragma once

#include <functional>

#include "app/replay/summary.h"

namespace blt2::replay::summary {

struct Source {              // one picture of the recording
  uint32_t set = 0;
  UiRamSnapshot ram;
  uint8_t holders = 0;       // who has the key (bit = seat)
  int doorX = -1, doorY = -1;   // the exit's centre (-1: none)
  std::array<uint16_t, 8> goals{};
};
struct Film {                // a story's pictures, take after take
  std::vector<Source> src;
  std::vector<int> start;    // the first picture of every take
};
struct Box {
  double left = 256, top = 384, right = 0, bottom = 0;
  uint8_t mask = 0;
  void add(int seat, double x, double y);
  void include(const Box& b);
  double x() const { return (left + right) / 2; }
  double y() const { return (top + bottom) / 2; }
};
struct Pose {
  double x = 128, y = 192, z = 1;
};
struct Frame : Pose {        // one picture of the video
  int source = 0;            // index into Film::src
  int under = -1;            // a dissolve: the picture of the take before, still visible under this one ...
  double mix = 1;            // ... and how much of `source` is there
  double light = 1;          // 0 = black (the fades at the story's ends)
  double speed = 1;
  const char* role = "field";   // what the camera looks at: fall key actor carrier death goal survivor field
  uint8_t mask = 0;          // the seats in `box`
  Box box;
};
struct Hit {                 // an Act beat in the film
  int beat = 0;              // index into Story::beats
  int source = 0, video = 0;
  hl::Kind kind = hl::Kind::DoubleDeath;
  const char* shot = "field";
  double zoom = 1;
};
struct Cut {                 // a take in the film
  int video = 0;                 // its first picture
  std::vector<double> clock;     // per picture: the exact place in the take's own pictures
  int from = 0, count = 0;       // its pictures in Film::src
  int take = 0;                  // [3.7 Q-CILA2 SES-SIRA] its number in Film::start: a take without pictures has no Cut
};
// how a story opens and closes. Two stories in a row never have the same look (look_of)
struct Look {
  enum Open : uint8_t { Wide, Sweep } open = Wide;     // the whole field at rest, or a wide shot already on the move
  enum Close : uint8_t { Pull, Rest } close = Pull;    // back to the whole field, or the close shot into the black
  double approach = 2.2;                               // seconds
};
const char* name(const Look& l);
Look look_of(size_t index, size_t count, const Story& s);

struct Edit {
  std::vector<Frame> frames;
  std::vector<Hit> hits;
  std::vector<Cut> cuts;
  std::vector<int> titles;       // per Story::moments: the picture its caption can come up at
  Look look;
  int approach_from = -1, approach_to = -1;   // pictures (-1: nothing to go to, the whole field stays)
};
// [3.7 P-CILA4] (IKINCI-TUR, BIRLESIK-KAPSAM) does the directed film show this event of the story's moments? One the camera is at (an Act beat it
// kept), or one whose seats are inside a close picture at the time. What passes out of the picture, between two takes or far away in the wide
// opening of a story that then goes elsewhere, is not shown: the caption does not name it
bool shows(const Film& film, const Story& story, const Edit& edit, const hl::Event& e);

// ── [3.7 Z-FILM] the commentator's bubble ──────────────────────────────────────────────────────────────────────────
// When the line of a moment can be up in its story's film, and in which corner of the game picture. It comes right after the moment's last event
// (a line that comes earlier gives the scene away) and stays to the end of its part: the story's, or where the next moment's part begins; at least
// kBubbleMin lit pictures or not at all
constexpr int kBubbleMin = 120;      // 2 s to read it
constexpr int kBubbleAfter = 6;      // 0.1 s after the event (the film the owner liked, 24 Dec 2026, had it at the event)
struct About {                       // what the line speaks about
  int moment = 0;                    // index into Story::moments
  uint32_t last = 0;                 // the set of its last event
  uint8_t fallen = 0;                // who dies in it: the place it happens at
  uint8_t seats = 0;                 // everybody in it, the one at the exit too
};
struct Area {                        // in the picture's own DS pixels (0..256 x 0..384), as it stands on the screen
  double left = 0, top = 0, right = 0, bottom = 0;
  bool hits(const Area& o) const { return left < o.right && o.left < right && top < o.bottom && o.top < bottom; }
};
struct Bubble {
  int from = 0, to = 0;              // pictures of the film [from, to)
  int lit = 0;                       // to here at the most the picture is not dark yet
  bool upper = false;                // the upper left corner instead of the lower left one
  bool event = false, who = false;   // it lies over the place it is about / over somebody it is about (the better corner was taken)
  bool on() const { return to > from; }
};
// the story's moments the film really tells (an Act beat the camera kept), the one that tells the most first
std::vector<int> told(const Story& story, const Edit& edit);
// `box(upper)` = the area the bubble of this line takes in that corner
Bubble bubble(const Film& film, const Story& story, const Edit& edit, const About& a, const std::function<Area(bool)>& box);
// several moments of one story: `b[i]` = the bubble of `about[i]` (told() order, the one that tells the most first; one that is off stays off). None
// is up while another one is: a bubble goes where the next moment's part begins, and where both cannot be read the one that tells less is taken off
void share(const Edit& edit, const std::vector<About>& about, std::vector<Bubble>* b);
// the same choice of the corner without a camera («Video oluştur»): `event` and `who` = where they are; upper = true when the lower corner is worse
bool upper_corner(const std::vector<Area>& event, const std::vector<Area>& who, const std::function<Area(bool)>& box, bool* over_event, bool* over_who);
Area seat_area(double x, double y, const Pose& p = Pose{});   // a bomber at (x, y) (UiRamSlot's place) as the camera shows it

Edit direct(const Film& film, const Story& story, const Look& look, bool fade_in = true, bool fade_out = true);

// the story's sound, one stereo pair per 1/hz of the film. pcm[i] = the sound of take i, from its first picture on
std::vector<int16_t> sound(const Edit& edit, const std::vector<std::vector<int16_t>>& pcm, int hz);

// The stories still to come and what fits. The film is written story by story (nothing waits in memory), so what a story really takes is
// known one at a time; when the rest no longer fits, the lowest-scored of what is left goes, whole.
class Ledger {
 public:
  Ledger(const std::vector<Story>& stories, int room);
  bool wanted(size_t i) const { return i < left_.size() && left_[i].in; }
  bool take(size_t i, int frames);   // story i takes `frames` pictures: false = it is dropped
  int used() const { return used_; }
  int dropped() const { return dropped_; }

 private:
  struct Entry {
    bool in = true, done = false, star = false;
    double score = 0;
    int frames = 0;
  };
  std::vector<Entry> left_;
  int room_ = 0, used_ = 0, dropped_ = 0;
};
}  // namespace blt2::replay::summary
