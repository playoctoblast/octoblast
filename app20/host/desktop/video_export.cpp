// app20/host/desktop/video_export.cpp -- [h265] see video_export.h.
#include "host/desktop/video_export.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <cstring>
#include <deque>
#include <future>
#include <vector>
#include <utility>

#include "app/replay/clip_window.h"   // [3.7 P-KLIP] the clip's window and capture gate
#include "app/replay/spiker.h"        // [3.7 Z-FILM]
#include "app/replay/moments.h"       // [3.7 P-VIDEO1] the marked moments' segments, captions and gate
#include "app/replay/summary.h"       // [3.7 P-OZET]
#include "host/common/server_replay_link.h"   // [3.7 P-ANLAR] a stored server replay
#include "host/desktop/audio_splice.h"   // [3.7 P-VIDEO1]
#include "host/desktop/video_out.h"       // [3.7 P-GALERI]
#include "present/video_frame.h"   // [3.5 VIDEO-CERCEVE] the filter and the A1 frame
#include "session/session_api.h"
#include "third_party/zstd/zstd.h"

namespace blt2::host {
namespace {

using Clock = std::chrono::steady_clock;

// The session's ReplaySource, seen through: the app's source (file reader) answers everything, but the controls are fixed
// (1x, never paused, no jump to a next round: the export plays the whole file) and the progress is kept for the loop.
class ExportSource final : public session::ReplaySource {
 public:
  explicit ExportSource(std::shared_ptr<session::ReplaySource> in) : in_(std::move(in)) {}
  const std::vector<session::ReplaySeedPoint>& seeds() const override { return in_->seeds(); }
  const std::vector<session::ReplayMark>& marks() const override { return in_->marks(); }
  bool load_seed(size_t k, std::vector<session::ReplayBlob>* b) override { return in_->load_seed(k, b); }
  bool next(session::ReplaySet* s) override { return in_->next(s); }
  session::ReplayControls controls() const override { return session::ReplayControls{}; }
  void report(const session::ReplayProgress& p) override { prog_ = p; }
  std::string error() const override { return in_->error(); }
  // [3.5 VIDEO-CERCEVE] fix (O5 x E3): a single-player recording (REPLAY-SP) was played as a room file ("seed 0 has no layer C
  // session") because the wrapper answered the default false here; every single-player export failed
  bool input_stream() const override { return in_->input_stream(); }
  const session::ReplayProgress& progress() const { return prog_; }

 private:
  std::shared_ptr<session::ReplaySource> in_;
  session::ReplayProgress prog_;
};

// The session's AvSink -> the VideoWriter: stacks the two screens into one 256x384 picture. [3.5 VIDEO-CERCEVE] With a frame
// (`deferred`) the pictures of a step wait in `pending_` until the job has read that frame's panel values (after step()) and
// hands them over with flush(); without one they go to the writer at once, as in 3.1.
class WriterSink final : public session::AvSink {
 public:
  WriterSink(VideoWriter* w, std::atomic<uint64_t>* frames, bool deferred)
      : w_(w), frames_(frames), deferred_(deferred), pic_(size_t(kExportW) * kExportH) {}
  void video(const uint32_t* top, const uint32_t* bottom) override {
    if (!on || failed_) return;
    const size_t half = size_t(kExportW) * (kExportH / 2);
    if (deferred_) {
      pending_.emplace_back(size_t(kExportW) * kExportH);
      std::memcpy(pending_.back().data(), top, half * 4);
      std::memcpy(pending_.back().data() + half, bottom, half * 4);
      return;
    }
    std::memcpy(pic_.data(), top, half * 4);
    std::memcpy(pic_.data() + half, bottom, half * 4);
    if (!w_->add_video(pic_.data())) {
      failed_ = true;
      return;
    }
    frames_->fetch_add(1, std::memory_order_relaxed);
  }
  bool has_pending() const { return !pending_.empty(); }
  void flush(const std::shared_ptr<const void>& meta) {
    for (const std::vector<uint32_t>& p : pending_) {
      if (failed_) break;
      if (!w_->add_video(p.data(), meta)) {
        failed_ = true;
        break;
      }
      frames_->fetch_add(1, std::memory_order_relaxed);
    }
    pending_.clear();
  }
  void audio(const int16_t* stereo, uint32_t frames) override {
    if (!on || failed_) return;
    if (!w_->add_audio(stereo, frames)) failed_ = true;
  }
  bool failed() const { return failed_; }
  bool on = true;   // [3.7 P-ANLAR] false while a server replay's rebuild boots (the job sets it between steps)

 private:
  VideoWriter* w_;
  std::atomic<uint64_t>* frames_;
  bool deferred_ = false;
  std::vector<uint32_t> pic_;
  std::vector<std::vector<uint32_t>> pending_;
  bool failed_ = false;
};

// [3.7 P-KLIP] the clip's ReplaySource, seen through like ExportSource, but its controls come from the clip gate: the jump to the
// window's start on a room / Party file (the «Öne çıkan anlar» path of replay.cpp: the latest round start / point at or before it,
// then unpaced to it), 1x and never paused otherwise. The progress is kept for the gate.
class ClipSource final : public session::ReplaySource {
 public:
  using Controls = std::function<session::ReplayControls()>;   // the gate's (the clip) or the reel's ([3.7 P-VIDEO1] the marked moments)
  ClipSource(std::shared_ptr<session::ReplaySource> in, Controls controls) : in_(std::move(in)), controls_(std::move(controls)) {}
  const std::vector<session::ReplaySeedPoint>& seeds() const override { return in_->seeds(); }
  const std::vector<session::ReplayMark>& marks() const override { return in_->marks(); }
  bool load_seed(size_t k, std::vector<session::ReplayBlob>* b) override { return in_->load_seed(k, b); }
  bool next(session::ReplaySet* s) override { return in_->next(s); }
  session::ReplayControls controls() const override { return controls_(); }   // the session's thread = the job's thread
  void report(const session::ReplayProgress& p) override { prog_ = p; }
  std::string error() const override { return in_->error(); }
  bool input_stream() const override { return in_->input_stream(); }
  // the round index of the app's source (its stored round starts make the jump instant; nothing is stored by a clip that the
  // playback would not store too)
  bool index_begin(const std::string& engine) override { return in_->index_begin(engine); }
  bool index_wants(const session::ReplayMark& at) const override { return in_->index_wants(at); }
  void index_store(const session::ReplayMark& at, int round, std::vector<session::ReplayBlob> b) override { in_->index_store(at, round, std::move(b)); }
  bool index_load(const session::ReplayMark& at, std::vector<session::ReplayBlob>* b) override { return in_->index_load(at, b); }
  void index_seek(const session::ReplayMark& at) override { in_->index_seek(at); }
  void index_drop(const session::ReplayMark& at) override { in_->index_drop(at); }
  const session::ReplayProgress& progress() const { return prog_; }

 private:
  std::shared_ptr<session::ReplaySource> in_;
  Controls controls_;
  session::ReplayProgress prog_;
};

// [3.7 P-KLIP] the clip's AvSink: what the session hands out goes to the writer only while the gate captures (the job sets `on`
// between steps: a step's audio and its frame are both in or both out)
class ClipSink final : public session::AvSink {
 public:
  ClipSink(VideoWriter* w, std::atomic<uint64_t>* frames, bool deferred)
      : w_(w), frames_(frames), deferred_(deferred), pic_(size_t(kExportW) * kExportH) {}
  void video(const uint32_t* top, const uint32_t* bottom) override {
    ++seen_;   // every frame the session hands out (the stall guard: a step that shows a frame is progress)
    if (!on || failed_) return;
    const size_t half = size_t(kExportW) * (kExportH / 2);
    if (deferred_) {   // [3.7 P-ANLAR] framed: the pictures of a step wait for its panel (flush), as WriterSink's
      pending_.emplace_back(size_t(kExportW) * kExportH);
      std::memcpy(pending_.back().data(), top, half * 4);
      std::memcpy(pending_.back().data() + half, bottom, half * 4);
      return;
    }
    std::memcpy(pic_.data(), top, half * 4);
    std::memcpy(pic_.data() + half, bottom, half * 4);
    if (!w_->add_video(pic_.data())) failed_ = true;
    else frames_->fetch_add(1, std::memory_order_relaxed);
  }
  void audio(const int16_t* stereo, uint32_t frames) override {
    if (!on || failed_ || frames == 0) return;
    if (record) {
      record->insert(record->end(),stereo,stereo+size_t(frames)*2);
      return;
    }
    if (!(splice ? splice->push(stereo, frames) : w_->add_audio(stereo, frames))) failed_ = true;
  }
  void flush(const std::shared_ptr<const void>& meta) {
    for (const auto& p : pending_) {
      if (!w_->add_video(p.data(),meta)) {
        failed_ = true;
        break;
      }
      frames_->fetch_add(1,std::memory_order_relaxed);
    }
    pending_.clear();
  }
  std::vector<std::vector<uint32_t>> take() { return std::exchange(pending_,{}); }
  std::vector<int16_t>* record = nullptr;
  bool failed() const { return failed_; }
  uint64_t seen() const { return seen_; }
  bool on = false;
  AudioSplice* splice = nullptr;   // [3.7 P-VIDEO1] several pieces in one file: the sound goes through it
 private:
  VideoWriter* w_;
  std::atomic<uint64_t>* frames_;
  bool deferred_ = false;
  std::vector<uint32_t> pic_;
  std::vector<std::vector<uint32_t>> pending_;
  bool failed_ = false;
  uint64_t seen_ = 0;
};

// [3.7 P-ANLAR] a job that shows nothing new: 3000 steps in a row AND, for a server replay, 30 s of them. Its rebuild holds still while a
// worker unpacks the round's state (~0.7 s, longer on a busy machine), and an unpaced job makes 3000 empty steps in an instant
class StallGuard {
 public:
  explicit StallGuard(bool server) : server_(server) {}
  bool step(bool idle) {   // true = stalled
    if (!idle) {
      steps_ = 0;
      return false;
    }
    if (++steps_ == 1) t0_ = std::chrono::steady_clock::now();
    if (server_ && steps_ > 200) std::this_thread::sleep_for(std::chrono::milliseconds(1));   // no spinning while it waits
    return steps_ > 3000 && (!server_ || std::chrono::steady_clock::now() - t0_ > std::chrono::seconds(30));
  }

 private:
  bool server_;
  uint32_t steps_ = 0;
  std::chrono::steady_clock::time_point t0_{};
};

// [3.7 P-ANLAR] the server replay's link ends with the job, after its session
struct LinkStop {
  std::shared_ptr<session::SpectatorLink> link;
  ~LinkStop() {
    if (link) link->stop();
  }
};

// [3.5 VIDEO-CERCEVE] the writer's composer over present/video_frame's Renderer
class RendererComposer final : public FrameComposer {
 public:
  explicit RendererComposer(std::unique_ptr<present::video::Renderer> r) : r_(std::move(r)) {}
  int width() const override { return r_->width(); }
  int height() const override { return r_->height(); }
  void compose(const uint32_t* stacked, const void* meta, uint8_t* dst, size_t stride) override {
    r_->render(stacked, static_cast<const present::video::PanelState*>(meta), dst, stride);
  }

 private:
  std::unique_ptr<present::video::Renderer> r_;
};

present::video::FrameText frame_text(const app::VideoExportRequest& q) {
  const app::VideoFrameText& t = q.text;
  present::video::FrameText f;
  auto put = [](std::string& dst, const std::string& v) {
    if (!v.empty()) dst = v;
  };
  put(f.players, t.players);
  put(f.room_label, t.room_label);
  put(f.round_label, t.round_label);
  put(f.clock_label, t.clock_label);
  put(f.eliminated, t.eliminated);
  put(f.mode_battle, t.mode_battle);
  put(f.mode_teams, t.mode_teams);
  put(f.mode_key, t.mode_key);
  put(f.players_fmt, t.players_fmt);
  put(f.cpu, t.cpu);
  f.room = t.room;
  f.replay_line = t.replay_line;
  f.names = t.names;
  f.seat_map = t.seat_map;
  f.rounds = t.rounds;
  return f;
}

// [3.5 VIDEO-CERCEVE] the request's picture into the writer's spec: Filtresiz + no frame = no composer (the bare picture at spec.scale);
// anything else: the Renderer builds every frame, framed with the panels the returned tracker follows (null: not framed)
namespace su = replay::summary;
struct Rushes {   // [3.7 P-OZET3] one story's material: written as soon as its last picture is there, so only one waits in memory
  su::Film film;
  // zstd at level 1: the mostly static 384 KiB pictures take about 25 KiB each
  std::vector<std::vector<uint8_t>> pictures;
  std::vector<std::shared_ptr<const present::video::PanelState>> panels;
  std::vector<std::vector<int16_t>> audio;   // per take
  size_t bytes = 0;
};

// the seats' names in a caption: the app's (names[q]), the panel's where it knows better: a computer bomber, or a seat the file does not name.
// [3.7 P-CILA4] (K-5) the app says "CPU" for a seat the file's seat map leaves out, so the panel's "P6" of the time before the first battle does
// not come up and change while the caption is read
void panel_names(const std::shared_ptr<const present::video::PanelState>& ps, std::array<std::string, kMaxPlayers>* names) {
  for (size_t q = 0; ps && q < size_t(kMaxPlayers); ++q) {
    const auto& v = ps->seat[q];
    if (v.present && !v.name.empty() && (v.cpu || (*names)[q].empty())) (*names)[q] = v.name;
  }
}

// [3.7 Z-FILM] (H-498) a seat's name at the moment: a computer then is "CPU", although a person took the seat later and the file names it
void computers(uint8_t cpu, const std::string& word, std::array<std::string, kMaxPlayers>* names) {
  for (size_t q = 0; q < size_t(kMaxPlayers); ++q)
    if ((cpu >> q) & 1u) (*names)[q] = word;
}

struct Title {
  int from = 0, to = 0;
  std::shared_ptr<present::video::CaptionText> text;
  bool hide = false;
};

// [3.7 P-CILA4] the caption of a moment says what its film shows: a kind none of whose events is in the picture goes, with its names
app::VideoExportRequest::Clip::Caption caption_shown(app::VideoExportRequest::Clip::Caption c, const su::Film& film, const su::Story& story, const su::Edit& edit) {
  if (c.kinds.size() < 2) return c;
  std::vector<std::pair<int, std::string>> kept;
  const auto has = [&](int kind) { return std::any_of(kept.begin(), kept.end(), [&](const auto& k) { return k.first == kind; }); };
  for (const auto& k : c.kinds)
    if (std::any_of(c.events.begin(), c.events.end(), [&](const auto& e) { return int(e.kind) == k.first && su::shows(film, story, edit, e); })) kept.push_back(k);
  if (kept.empty() || kept.size() == c.kinds.size()) return c;
  std::string left;
  for (const auto& k : c.kinds)
    if (!has(k.first)) left += (left.empty() ? "" : ", ") + std::string(replay::hl::kind_name(replay::hl::Kind(k.first)));
  std::fprintf(stderr, "[ozet] caption at set %u: not in the picture, not named: %s\n", c.at_n, left.c_str());
  c.title = c.lead;
  for (size_t i = 0; i < kept.size(); ++i) c.title += (i ? " + " : "") + kept[i].second;
  c.who.clear();
  for (const auto& e : c.events)
    if (has(int(e.kind))) {
      const replay::moments::Who w = replay::moments::who_of(e);
      c.who.emplace_back(w.actors, w.victims);
    }
  return c;
}

// when each moment's caption is up in its story's film, and where it covers nothing the camera shows (`measure`: the bare picture; the
// framed one has its place in the panel)
std::vector<Title> titles(const su::Edit& edit, const std::vector<app::VideoExportRequest::Clip::Caption>& captions, const Rushes& film,
                          const std::array<std::string,kMaxPlayers>& names, present::video::CaptionPainter* measure, const su::Story& story, const std::string& cpu) {
  std::vector<Title> out;
  const int n = int(edit.frames.size());
  for (size_t i = 0; i < captions.size() && i < edit.titles.size(); ++i) {
    const auto c = caption_shown(captions[i], film.film, story, edit);
    int from = edit.titles[i]+su::kFadeFrames;
    if (!out.empty() && (from < out.back().from + 132 || from + 132 > n)) {   // too close to be read apart: one text
      if (out.back().text->title != c.title) out.back().text->title += " · " + c.title;
      continue;
    }
    if (!out.empty()) out.back().to = std::min(out.back().to,from);
    auto text = std::make_shared<present::video::CaptionText>();
    text->title = c.title;
    text->names = c.names;
    const auto& panel = film.panels[edit.frames[std::min(from,n-1)].source];
    if (panel && !c.who.empty()) {
      auto seats = names;
      panel_names(panel, &seats);
      computers(c.cpu, cpu, &seats);
      std::vector<replay::moments::Who> who;
      for (const auto& w : c.who) who.push_back({w.first,w.second});
      text->names = replay::moments::who_text(who,seats);
    }
    out.push_back({from,std::min(n-su::kFadeFrames,from+168),text});
  }
  if (measure) for (auto& title : out) {
    auto safe = [&](int edge, bool hide) {
      title.text->edge = edge;
      auto box = measure->box(*title.text);
      for (int j = title.from; j < title.to; ++j) {
        const auto& f = edit.frames[j];
        if (!f.box.mask || (hide && f.speed < 1)) continue;
        const double top = 192+(f.box.top-f.y)*f.z, bottom = 192+(f.box.bottom-f.y)*f.z;
        if ((box.y+box.h)/4. + 8 > top && box.y/4. - 8 < bottom) return false;
      }
      return true;
    };
    if (safe(-1,false) || safe(1,false) || safe(0,false)) continue;
    title.text->names.clear();
    if (safe(-1,false) || safe(1,false) || safe(0,false)) continue;
    title.hide = true;
    if (!safe(-1,true) && !safe(1,true) && !safe(0,true)) title.to = title.from;
  }
  return out;
}

// [3.7 Z-FILM] the commentator's bubble in a story's film: whose line, when, where
struct Talk {
  su::Bubble b;
  int moment = -1;
  su::Area area;   // in the picture's DS pixels
  std::shared_ptr<present::video::BubbleText> text;
};
su::Area bubble_area(present::video::BubblePainter& p, bool framed, const present::video::BubbleText& t) {
  const present::video::CaptionBox b = p.box(t), g = present::video::screens_box(framed, false);
  const double k = double(present::video::kDsW) / g.w;
  return {(b.x - g.x) * k, (b.y - g.y) * k, (b.x + b.w - g.x) * k, (b.y + b.h - g.y) * k};
}
// the title and the bubble never lie over each other (the framed film's title is in the panel). The title that is up when the bubble comes goes
// first; one that comes later takes another place, or the bubble makes room. False: no room for the bubble, the film is as it would be without it
bool make_room(std::vector<Title>* ts, Talk* t, const su::Edit& edit, present::video::CaptionPainter* measure) {
  const std::vector<Title> as_it_was = *ts;
  const auto area = [&](const Title& x) {
    const present::video::CaptionBox b = measure->box(*x.text);
    return su::Area{b.x / 4., b.y / 4., (b.x + b.w) / 4., (b.y + b.h) / 4.};
  };
  const auto free = [&](const Title& x) {   // as titles(): over nothing the camera is at
    const su::Area a = area(x);
    for (int j = x.from; j < x.to; ++j) {
      const auto& f = edit.frames[size_t(j)];
      if (!f.box.mask || (x.hide && f.speed < 1)) continue;
      if (a.bottom + 8 > 192 + (f.box.top - f.y) * f.z && a.top - 8 < 192 + (f.box.bottom - f.y) * f.z) return false;
    }
    return true;
  };
  for (Title& x : *ts) {
    if (x.to <= t->b.from || x.from >= t->b.to || x.to <= x.from || !area(x).hits(t->area)) continue;
    if (x.from + su::kBubbleMin <= t->b.from) {
      x.to = t->b.from;
      continue;
    }
    auto moved = std::make_shared<present::video::CaptionText>(*x.text);
    Title y = x;
    y.text = moved;
    bool placed = false;
    for (int edge : {-1, 1, 0}) {
      moved->edge = edge;
      if (area(y).hits(t->area) || !free(y)) continue;
      placed = true;
      break;
    }
    if (placed) x = y;
    else if (x.from > t->b.from && x.from - t->b.from >= su::kBubbleMin) t->b.to = x.from;
    else if (x.from <= t->b.from && std::min(t->b.to, t->b.lit) - x.to >= su::kBubbleMin) t->b.from = x.to;
    else {
      *ts = as_it_was;
      return false;
    }
  }
  return true;
}
// the lines of the moments the story tells, each after its own event (direction.h share)
std::vector<Talk> talks_of(const app::VideoExportRequest::Clip::Spiker& sp, size_t k, const std::map<std::string, replay::spiker::Line>& lines, const su::Film& film,
                           const su::Story& story, const su::Edit& edit, bool framed, present::video::BubblePainter& painter, std::vector<Title>* ts,
                           present::video::CaptionPainter* measure) {
  std::vector<Talk> v;
  if (k >= sp.of.size() || lines.empty()) return v;
  std::vector<su::About> about;
  std::vector<su::Bubble> b;
  for (int m : su::told(story, edit)) {
    if (m < 0 || size_t(m) >= sp.of[k].size()) continue;
    const auto& of = sp.of[k][size_t(m)];
    const auto it = lines.find(of.key);
    if (it == lines.end()) continue;
    Talk t;
    t.moment = m;
    t.text = std::make_shared<present::video::BubbleText>();
    t.text->text = sp.en ? it->second.en : it->second.tr;
    if (!painter.can(t.text->text)) continue;
    if (const std::string who = sp.speaker(of, it->second.s); painter.can_name(who)) t.text->who = who;   // [3.7 Z-ANAHTAR]
    about.push_back({m, of.last, of.fallen, of.seats});
    b.push_back(su::bubble(film, story, edit, about.back(), [&](bool upper) { return bubble_area(painter, framed, present::video::BubbleText{t.text->text, upper, t.text->who}); }));
    v.push_back(std::move(t));
  }
  su::share(edit, about, &b);
  std::vector<Talk> out;
  for (size_t i = 0; i < v.size(); ++i) {
    v[i].b = b[i];
    if (!b[i].on()) continue;
    v[i].text->upper = b[i].upper;
    v[i].area = bubble_area(painter, framed, *v[i].text);
    if (measure && !make_room(ts, &v[i], edit, measure)) continue;
    out.push_back(v[i]);
  }
  return out;
}
float bubble_alpha(int j, int from, int to) { return j < from || j >= to ? 0.f : std::min(1.f, float(std::min(j - from + 1, to - j)) / 12); }

// BLT2_SUMMARY_AUDIT (tools/ozet_gate.py): one line per picture of the video. Seats as numbers: never a caption, a room, a name or raw RAM.
constexpr char kAuditHead[] =
    "part,video,time,set,source,under,mix,light,speed,shot,look,approach,role,mask,x,y,z,left,top,right,bottom,caption,card,kind,dying,goals,alive,title_y,title_h,"
    "bubble,bubble_moment,bubble_left,bubble_top,bubble_right,bubble_bottom,bubble_event,bubble_who\n";
struct AuditRow {
  size_t part = 0;
  uint64_t video = 0;
  uint32_t set = 0;
  int source = 0;
  float caption = 0, card = 0;
  int kind = -1;             // at an Act beat's picture: its hl::Kind
  const char *shot = "card", *look = "card";
  bool approach = false;     // the camera is on its first way in
  float bubble = 0;          // [3.7 Z-FILM] the commentator's
  const Talk* talk = nullptr;
};
void audit(FILE* log, const AuditRow& r, const su::Frame& f, const su::Source* raw = nullptr, const su::Source* prev = nullptr,
           present::video::CaptionBox box = {}) {
  if (!log) return;
  unsigned dying = 0, goals = 0, alive = 0;
  if (raw) for (int q = 0; q < kMaxPlayers; ++q) {
    const auto& p = raw->ram.slot[q];
    if (raw->ram.valid && q < raw->ram.n_players && p.valid && p.visible) (p.dying ? dying : alive) |= 1u << q;
    if (prev && raw->goals[q] > prev->goals[q]) goals |= 1u << q;
  }
  std::fprintf(log,"%zu,%llu,%.8f,%u,%d,%d,%.4f,%.4f,%.9f,%s,%s,%d,%s,%u,%.8f,%.8f,%.8f,%.2f,%.2f,%.2f,%.2f,%.5f,%.5f,%d,%u,%u,%u,%d,%d,%.5f,%d,%.2f,%.2f,%.2f,%.2f,%d,%d\n",
               r.part,(unsigned long long)r.video,r.video/session::kDsFrameHz,r.set,r.source,f.under,f.mix,f.light,f.speed,
               r.shot,r.look,int(r.approach),f.role,unsigned(f.mask),f.x,f.y,f.z,
               f.box.left,f.box.top,f.box.right,f.box.bottom,r.caption,r.card,r.kind,dying,goals,alive,box.y,box.h,
               r.bubble,r.talk ? r.talk->moment : -1,r.talk ? r.talk->area.left : 0.,r.talk ? r.talk->area.top : 0.,r.talk ? r.talk->area.right : 0.,
               r.talk ? r.talk->area.bottom : 0.,r.talk ? int(r.talk->b.event) : 0,r.talk ? int(r.talk->b.who) : 0);
}

int filter_threads();
// [3.7 P-VIDEO2] the size and the bit rate of the chosen quality: ui_input.h video_picture, the same numbers the window's file size comes from
void quality_of(const app::VideoExportRequest& q, bool captions, VideoSpec* spec) {
  if (q.high && !q.framed) spec->scale = present::video::kBareScaleHigh;
  if (q.clip.on || q.framed || q.high) spec->bitrate = video_picture(!q.clip.on, q.filter, q.framed, captions, q.high).bitrate;
}
std::unique_ptr<present::video::PanelTracker> picture_of(const app::VideoExportRequest& q, VideoSpec* spec) {
  quality_of(q, false, spec);
  if (!q.framed && q.filter == DisplayFilter::Standard) return nullptr;
  auto r = std::make_unique<present::video::Renderer>(q.framed, q.filter, frame_text(q), q.fonts_dir, filter_threads(), q.high);
  if (!r->fonts_ok()) std::fprintf(stderr, "[video] the frame's fonts did not load (%s): its texts are left out\n", r->fonts_error().c_str());
  spec->composer = std::make_shared<RendererComposer>(std::move(r));
  if (!q.framed) return nullptr;
  return std::make_unique<present::video::PanelTracker>(frame_text(q));
}
void track_panel(session::EngineSession& s, const session::ReplayProgress& pr, present::video::PanelTracker* t) {
  UiRamSnapshot ram;   // read-only views, as every host reads them
  UiKarne karne;
  s.read_ram(ram);
  s.read_karne(karne);
  t->update(ram, karne, pr.round, pr.t_ms);
}

// [3.7 P-VIDEO1] the marked moments' picture: the Renderer's, with the caption of that frame on it (present::video::CaptionPainter, the one
// place that draws it). One meta per frame: the panel it would have anyway and what the caption says now
struct MomentMeta {
  std::shared_ptr<const present::video::PanelState> panel;
  std::shared_ptr<const present::video::CaptionText> caption;
  float alpha = 0;
  present::video::ZoomRect zoom;                            // [3.7 P-OZET] the camera (whole = none)
  float light = 1;                                          // [3.7 P-OZET3] 0 = black: the fade between two stories
  std::shared_ptr<const present::video::CardText> card;     // [3.7 P-OZET] the end card
  float card_alpha = 0;
  std::shared_ptr<const present::video::BubbleText> bubble;   // [3.7 Z-FILM] the commentator
  float bubble_alpha = 0;
};
// [3.7 Z-FILM] BLT2_FILM_HASH=FILE (tools/spiker_film_gate.py): one line per picture, the hash of what goes to the encoder. The hardware encoder gives two
// different files for the same pictures, so only this says whether two films are the same
class PictureHash {
 public:
  PictureHash() {
    const char* f = std::getenv("BLT2_FILM_HASH");
    if (f != nullptr && *f) out_ = std::fopen(f, "w");
  }
  ~PictureHash() {
    if (out_) std::fclose(out_);
  }
  PictureHash(const PictureHash&) = delete;
  PictureHash& operator=(const PictureHash&) = delete;
  void add(const uint8_t* px, size_t stride, int w, int h) {
    if (!out_) return;
    uint64_t v = 1469598103934665603ull;
    for (int y = 0; y < h; ++y) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(px + size_t(y) * stride);
      for (int x = 0; x < w; ++x) v = (v ^ row[x]) * 1099511628211ull;
    }
    std::fprintf(out_, "%016llx\n", (unsigned long long)v);
  }

 private:
  std::FILE* out_ = nullptr;
};
class CaptionComposer final : public FrameComposer {
 public:
  CaptionComposer(std::unique_ptr<present::video::Renderer> r, std::unique_ptr<present::video::CaptionPainter> p) : r_(std::move(r)), p_(std::move(p)) {}
  // [3.7 P-OZET] «Maç özeti»: the zoom inside the game screens' area and the end card
  void summary(bool framed, bool high, std::unique_ptr<present::video::CardPainter> card) {
    framed_ = framed, high_ = high;
    card_ = std::move(card);
  }
  void commentator(std::unique_ptr<present::video::BubblePainter> b) { bubble_ = std::move(b); }   // [3.7 Z-FILM]
  int width() const override { return r_->width(); }
  int height() const override { return r_->height(); }
  void compose(const uint32_t* stacked, const void* meta, uint8_t* dst, size_t stride) override {
    const MomentMeta* m = static_cast<const MomentMeta*>(meta);
    r_->render(stacked, m ? m->panel.get() : nullptr, dst, stride);
    if (m && !m->zoom.whole()) present::video::zoom_screens(framed_, high_, m->zoom, dst, stride, scratch_);
    if (m && m->caption && m->alpha > 0) p_->draw(*m->caption, m->alpha, dst, stride);
    if (m && m->bubble && bubble_ && m->bubble_alpha > 0) bubble_->draw(*m->bubble, m->bubble_alpha, dst, stride);   // [3.7 Z-FILM]
    if (m && m->card && card_) card_->draw(*m->card, m->card_alpha, dst, stride);
    if (m && m->light < 1) {   // the whole picture, the frame and its texts with it
      const uint32_t k = uint32_t(std::lround(std::clamp(m->light, 0.f, 1.f) * 256));
      for (int y = 0; y < height(); ++y) {
        uint32_t* p = reinterpret_cast<uint32_t*>(dst + size_t(y) * stride);
        for (int x = 0; x < width(); ++x) p[x] = (p[x] & 0xFF000000u) | (((p[x] & 0x00FF00FFu) * k >> 8) & 0x00FF00FFu) | (((p[x] & 0x0000FF00u) * k >> 8) & 0x0000FF00u);
      }
    }
    hash_.add(dst, stride, width(), height());
  }

 private:
  std::unique_ptr<present::video::Renderer> r_;
  std::unique_ptr<present::video::CaptionPainter> p_;
  std::unique_ptr<present::video::CardPainter> card_;
  std::unique_ptr<present::video::BubblePainter> bubble_;
  bool framed_ = false, high_ = false;
  std::vector<uint32_t> scratch_;
  PictureHash hash_;
};

int filter_threads() {
  const unsigned hc = std::thread::hardware_concurrency();
  return int(std::clamp(hc / 2u, 1u, 6u)) - 1;   // the workers beside the export thread (M1 Pro: 4)
}

}  // namespace

constexpr std::uintmax_t kPhoneFreeMin = 60000000;   // [3.7 P-TELEFON] left to the device while a phone writes (a save must always fit)

bool clip_export_forced_off() {   // [3.7 P-KLIP]
  const char* off = std::getenv("BLT2_CLIP_EXPORT");
  return off != nullptr && std::strcmp(off, "off") == 0;
}

VideoExportJob::VideoExportJob(app::VideoExportRequest req, WriterFactory make_writer, ExportHooks hooks)
    : req_(std::move(req)), make_writer_(std::move(make_writer)), hooks_(std::move(hooks)) {
  if (!make_writer_ && (req_.clip.on || req_.phone)) make_writer_ = [](const VideoSpec& s, std::string* e) { return make_clip_writer(s, e); };   // [3.7 P-KLIP]
  if (!make_writer_) make_writer_ = [](const VideoSpec& s, std::string* e) { return make_hevc_writer(s, e); };
  rep_.state = app::VideoExportReport::State::Running;
  rep_.path = req_.out_path;
  t0_ = Clock::now();
#if defined(_WIN32)
  thread_ = std::thread([this] { run(); });
#else
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, size_t(16) << 20);
  if (pthread_create(&thread_, &attr, [](void* self) -> void* {
        static_cast<VideoExportJob*>(self)->run();
        return nullptr;
      }, this) == 0) {
    joinable_ = true;
  } else {
    finish_with(app::VideoExportReport::State::Failed, "cannot start the export thread");
  }
  pthread_attr_destroy(&attr);
#endif
}

VideoExportJob::~VideoExportJob() { cancel(); }

void VideoExportJob::cancel() {
  cancel_.store(true);
#if defined(_WIN32)
  if (thread_.joinable()) thread_.join();
#else
  if (joinable_) {
    pthread_join(thread_, nullptr);
    joinable_ = false;
  }
#endif
}

bool VideoExportJob::finished() const {
  std::lock_guard<std::mutex> lock(mu_);
  return rep_.state != app::VideoExportReport::State::Running;
}

app::VideoExportReport VideoExportJob::report() const {
  std::lock_guard<std::mutex> lock(mu_);
  app::VideoExportReport r = rep_;
  r.frames = frames_.load(std::memory_order_relaxed);
  r.video_s = double(r.frames) / session::kDsFrameHz;
  r.elapsed_s = r.state == app::VideoExportReport::State::Running ? std::chrono::duration<double>(Clock::now() - t0_).count()
                                                                  : elapsed_final_;
  return r;
}

void VideoExportJob::encoder_failed(const std::string& error) {
  encoder_ = true;
  finish_with(app::VideoExportReport::State::Failed, error);
}

void VideoExportJob::finish_with(app::VideoExportReport::State s, const std::string& error) {
  const bool hidden = error.compare(0, 7, "stopped") == 0;   // [3.7 P-TELEFON] iOS, in the background (video_writer_macos.mm kHiddenError): no second try there
  if (s == app::VideoExportReport::State::Failed && encoder_ && req_.high && !hidden && !cancel_.load()) {   // [3.7 P-VIDEO2] not the end yet
    std::fprintf(stderr, "[video] the encoder failed at the high quality (%s): again at the normal one\n", error.c_str());
    again_ = true;
    return;
  }
  std::lock_guard<std::mutex> lock(mu_);
  elapsed_final_ = std::chrono::duration<double>(Clock::now() - t0_).count();
  rep_.state = s;
  rep_.error = error;
}

// [3.7 P-GALERI] the writer closed the file: under its name / in the gallery, then Done
void VideoExportJob::finish_out(VideoOut* out) {
  std::string err;
  if (!out->commit(&err)) return finish_with(app::VideoExportReport::State::Failed, err);
  {
    std::lock_guard<std::mutex> lock(mu_);
    rep_.path = out->path();
    rep_.uri = out->uri();
  }
  finish_with(app::VideoExportReport::State::Done, "");
}

void VideoExportJob::run() {
  attempt();
  if (!again_) return;
  req_.high = false;   // the writer removed its file; the replay's source starts over with the new session
  again_ = encoder_ = false;
  frames_.store(0);
  {
    std::lock_guard<std::mutex> lock(mu_);
    rep_.lowered = true;
  }
  attempt();
}

int video_high_offer() {
  static const std::shared_future<int> asked = std::async(std::launch::async, [] {
    const char* off = std::getenv("BLT2_VIDEO_HIGH");
    if (off != nullptr && std::strcmp(off, "off") == 0) return 0;
    int bits = 0;
    const auto ask = [&](VideoCodec c, bool whole, bool framed, int bit) {
      const VideoPicture p = video_picture(whole, DisplayFilter::Xbrz, framed, false, true);
      if (video_size_supported(c, p.w, p.h)) bits |= bit;
    };
    if (clip_export_supported()) ask(VideoCodec::H264, false, true, app::kVideoHighClipFramed), ask(VideoCodec::H264, false, false, app::kVideoHighClipBare);
    if (video_export_supported()) ask(VideoCodec::Hevc, true, true, app::kVideoHighExportFramed), ask(VideoCodec::Hevc, true, false, app::kVideoHighExportBare);
    std::fprintf(stderr, "[video] the encoders take the high quality: clips framed %d bare %d, whole replays framed %d bare %d\n", bits & 1, (bits >> 1) & 1,
                 (bits >> 2) & 1, (bits >> 3) & 1);
    return bits;
  }).share();
  return asked.wait_for(std::chrono::seconds(0)) == std::future_status::ready ? asked.get() : app::kVideoHighAll;
}

void VideoExportJob::attempt() {
  if (req_.clip.on) {   // [3.7 P-KLIP]
    if (!req_.clip.parts.empty()) run_moments();   // [3.7 P-VIDEO1]
    else run_clip();
    return;
  }
  using S = app::VideoExportReport::State;
  std::string err;
  VideoSpec spec;
  spec.scale = req_.scale;
  spec.audio_hz = session::kExportAudioHz;
  // [3.5 VIDEO-CERCEVE] framed: the panels hardly change, the bits go to the game picture (report: size per minute)
  std::unique_ptr<present::video::PanelTracker> tracker = picture_of(req_, &spec);
  if (req_.phone) {   // [3.7 P-TELEFON] the picture and the rate the window counted with
    spec.codec = VideoCodec::H264;
    spec.bitrate = video_fit(video_picture(true, req_.filter, req_.framed, false, req_.high), req_.total_ms / 1000.0, req_.max_bytes).bitrate;
  }
  VideoOut out(req_.out_path, req_.shelf, gallery_store());   // [3.7 P-GALERI]
  if (!out.open(&spec, &err)) return finish_with(S::Failed, err);
  std::unique_ptr<VideoWriter> writer = make_writer_(spec, &err);
  if (!writer) {
    encoder_failed(err.empty() ? "cannot start the encoder" : err);
    return;
  }
  auto sink = std::make_shared<WriterSink>(writer.get(), &frames_, tracker != nullptr);
  session::SessionConfig cfg = req_.cfg;
  std::shared_ptr<ExportSource> src;
  std::shared_ptr<session::SpectatorLink> link;   // [3.7 P-ANLAR] a stored server replay
  if (req_.server) {
    link = open_server_replay(req_.spect, cancel_, &cfg, &err);
    if (!link) {
      writer->abort();
      finish_with(cancel_.load() ? S::Cancelled : S::Failed, err);
      return;
    }
  } else {
    src = std::make_shared<ExportSource>(req_.cfg.replay_source);
    cfg.kind = session::SessionKind::Replay;
    cfg.replay_source = src;
  }
  const LinkStop link_stop{link};
  // [3.7 P-ANLAR] a rebuild boots the game and walks its menus before the match: the video starts at the match's first set, as a device
  // replay's does. The boot's steps also run many frames each and hand out one picture with the sound of all of them, which the
  // writer cannot interleave ("the encoder stopped answering")
  if (link) sink->on = false;
  cfg.av_sink = sink;
  cfg.audio_device = false;
  cfg.headless = true;
  std::unique_ptr<session::EngineSession> s = session::EngineSession::create(cfg, &err);
  if (!s) {
    writer->abort();
    finish_with(S::Failed, "the replay could not start: " + err);
    return;
  }
  // [3.5 VIDEO-SES] the video's own Müzik / Efektler (the dialog's sliders, 100 / 100 unless the player moved them). The export
  // session has no device and never took the device's sliders on purpose: the gains a live game session handed to the process-wide
  // mixer state (host_loop's set_mix_volumes) must not leak into the video, so they are set here, before the first frame.
  // Master volume and the Ses switch never reach this session (the SDL callback applies them). Nothing emulated sees any of it.
  s->set_mix_volumes(req_.music, req_.effects);
  std::string fail;
  uint64_t last_frames = 0, next_space = 600;
  StallGuard stall(link != nullptr);
  while (!cancel_.load(std::memory_order_relaxed)) {
    s->step();
    session::ReplayProgress pr = link ? link->replay_progress() : src->progress();
    if (link && pr.sets > 0) sink->on = true;
    if (tracker && sink->has_pending()) {   // [3.5 VIDEO-CERCEVE] this frame's panel
      track_panel(*s, pr, tracker.get());
      sink->flush(tracker->state());
    }
    for (const session::SessionEvent& ev : s->take_events()) {
      if (ev.kind == session::SessionEventKind::Error && fail.empty()) fail = ev.text.empty() ? "the replay stopped" : ev.text;
      if (ev.kind == session::SessionEventKind::SpectateEnd && link) {   // [3.7 P-ANLAR]
        if (server_replay_done(ev.text) || ev.text.empty()) pr.ended = true;
        else if (fail.empty()) fail = "the view ended: " + ev.text;
      }
    }
    if (!fail.empty()) break;
    if (sink->failed()) {
      encoder_ = true, fail = writer->error().empty() ? "the encoder failed" : writer->error();
      break;
    }
    if (pr.ended) break;
    const session::SessionPhase ph = s->phase();
    if (ph == session::SessionPhase::Ended || ph == session::SessionPhase::Crashed) {
      if (!pr.ended) fail = "the replay session ended early";
      break;
    }
    // a replay that neither ends nor produces frames must not spin forever
    const uint64_t f = frames_.load(std::memory_order_relaxed);
    const bool idle = f == last_frames && (pr.started || link);   // (a rebuild's boot: ~200 steps without a captured frame)
    if (req_.phone && f >= next_space) {   // [3.7 P-TELEFON] gigabytes: a disk that fills up ends the job before the encoder (or Android's muxer, silently) hits it
      next_space = f + 600;
      std::error_code ec;
      const std::filesystem::space_info si = std::filesystem::space(req_.space_dir.empty() ? std::filesystem::u8path(req_.out_path).parent_path() : std::filesystem::u8path(req_.space_dir), ec);
      if (!ec && si.available != static_cast<std::uintmax_t>(-1) && si.available < kPhoneFreeMin) {
        fail = "the disk is full";
        break;
      }
    }
    last_frames = f;
    if (stall.step(idle)) {
      fail = "the replay stalled";
      break;
    }
  }
  s.reset();   // the session goes first (it holds the sink); then the file
  if (cancel_.load()) {
    writer->abort();
    finish_with(S::Cancelled, "");
    return;
  }
  if (!fail.empty()) {
    writer->abort();
    finish_with(S::Failed, fail);
    return;
  }
  if (frames_.load() == 0) {
    writer->abort();
    finish_with(S::Failed, "the replay produced no frames");
    return;
  }
  if (!writer->finish(&err)) {
    encoder_failed(err.empty() ? "the video could not be finished" : err);
    return;
  }
  finish_out(&out);
}

// [3.7 P-KLIP] the replay player's short clip: the same headless replay session, the jump to the window (room / Party files), and only
// the steps the gate lets through go to the H.264 writer. The simulation is the replay's own: the gate reads the progress and decides
// nothing the session sees except the jump the player's «Öne çıkan anlar» rows ask for too (ruling 133: the digests of the window's
// sets equal a normal playback's; docs/v37/P-KLIP.md §3).
void VideoExportJob::run_clip() {
  using S = app::VideoExportReport::State;
  const app::VideoExportRequest::Clip& q = req_.clip;
  replay::clip::Window w;
  w.at = replay::clip::Key{q.at_e, q.at_n};
  w.from = replay::clip::Key{q.from_e, q.from_n};
  w.to = replay::clip::Key{q.to_e, q.to_n};
  w.max_frames = q.max_frames > 0 ? q.max_frames : replay::clip::sets_of(replay::clip::kCapS);
  replay::clip::Gate gate(w, q.jump);
  std::string err;
  VideoSpec spec;
  spec.scale = req_.scale > 0 ? req_.scale : replay::clip::kScale;
  spec.audio_hz = session::kExportAudioHz;
  spec.codec = VideoCodec::H264;
  spec.audio_bitrate = replay::clip::kAudioBitrate;
  // [3.7 P-ANLAR] the dialog's picture: framed 1920x1080, or a filter on the bare one (1024x1536); Filtresiz + Yok = 512x768 as before
  std::unique_ptr<present::video::PanelTracker> tracker = picture_of(req_, &spec);
  VideoOut out(req_.out_path, req_.shelf, gallery_store());   // [3.7 P-GALERI]
  if (!out.open(&spec, &err)) return finish_with(S::Failed, err);
  std::unique_ptr<VideoWriter> writer = make_writer_(spec, &err);
  if (!writer) {
    encoder_failed(err.empty() ? "cannot start the encoder" : err);
    return;
  }
  auto sink = std::make_shared<ClipSink>(writer.get(), &frames_, tracker != nullptr);
  session::SessionConfig cfg = req_.cfg;
  std::shared_ptr<ClipSource> src;
  std::shared_ptr<session::SpectatorLink> link;   // [3.7 P-ANLAR] a stored server replay: from its round point, no jump (the gate waits)
  if (req_.server) {
    link = open_server_replay(req_.spect, cancel_, &cfg, &err);
    if (!link) {
      writer->abort();
      finish_with(cancel_.load() ? S::Cancelled : S::Failed, err);
      return;
    }
  } else {
    src = std::make_shared<ClipSource>(req_.cfg.replay_source, [&gate] { return gate.controls(); });
    cfg.kind = session::SessionKind::Replay;
    cfg.replay_source = src;
  }
  const LinkStop link_stop{link};
  cfg.av_sink = sink;
  cfg.audio_device = false;
  cfg.headless = true;
  // [3.7 P-CILA4] (KLIP K-1) a replay without a jump (single player, a server's from its point) is played up to the window: nobody sees that part,
  // so its pictures are not drawn, as between the pieces of run_moments
  const bool hooked = !q.jump && hooks_.create && hooks_.skip_pictures;
  bool skip = hooked;   // create() starts with the pictures off
  std::unique_ptr<session::EngineSession> s = hooked ? hooks_.create(cfg, &err) : session::EngineSession::create(cfg, &err);
  if (!s) {
    if (hooked && hooks_.end) hooks_.end();
    writer->abort();
    finish_with(S::Failed, "the replay could not start: " + err);
    return;
  }
  s->set_mix_volumes(req_.music, req_.effects);   // the game's sound only, as the export (voice chat never reaches a session)
  std::string fail;
  uint64_t last_sets = 0, last_seen = 0;
  StallGuard stall(link != nullptr);
  while (!cancel_.load(std::memory_order_relaxed)) {
    if (skip && gate.capturing()) {
      skip = false;
      hooks_.skip_pictures(false);
    }
    sink->on = gate.capturing();
    s->step();
    session::ReplayProgress pr = link ? link->replay_progress() : src->progress();
    if (tracker) {   // [3.7 P-ANLAR] every step, the skipped ones too: the round wins are counted as they happen
      track_panel(*s, pr, tracker.get());
      sink->flush(tracker->state());
    }
    for (const session::SessionEvent& ev : s->take_events()) {
      if (ev.kind == session::SessionEventKind::Error && fail.empty()) fail = ev.text.empty() ? "the replay stopped" : ev.text;
      if (ev.kind == session::SessionEventKind::SpectateEnd && link) {
        if (server_replay_done(ev.text) || ev.text.empty()) pr.ended = true;
        else if (fail.empty()) fail = "the view ended: " + ev.text;
      }
    }
    if (!fail.empty()) break;
    if (sink->failed()) {
      encoder_ = true, fail = writer->error().empty() ? "the encoder failed" : writer->error();
      break;
    }
    gate.after_step(pr, frames_.load(std::memory_order_relaxed));
    if (gate.done()) break;
    const session::SessionPhase ph = s->phase();
    if (ph == session::SessionPhase::Ended || ph == session::SessionPhase::Crashed) {
      fail = "the replay session ended early";
      break;
    }
    // a replay that neither ends, consumes sets nor shows frames must not spin forever (a fast-forward consumes many per step)
    const bool idle = pr.sets == last_sets && sink->seen() == last_seen && (pr.started || link);
    last_sets = pr.sets;
    last_seen = sink->seen();
    if (stall.step(idle)) {
      fail = "the replay stalled";
      break;
    }
  }
  s.reset();
  if (hooked && hooks_.end) hooks_.end();
  std::fprintf(stderr, "[clip] window [%u,%u]..[%u,%u] at [%u,%u]: %llu frames, gate %s, jump %s%s\n", w.from.e, w.from.n, w.to.e, w.to.n,
               w.at.e, w.at.n, (unsigned long long)frames_.load(), replay::clip::to_string(gate.phase()),
               q.jump ? (gate.jump_delivered() ? "delivered" : "not delivered") : "none", gate.ended_early() ? ", the file ended" : "");
  if (cancel_.load()) {
    writer->abort();
    finish_with(S::Cancelled, "");
    return;
  }
  if (!fail.empty()) {
    writer->abort();
    finish_with(S::Failed, fail);
    return;
  }
  if (frames_.load() == 0) {
    writer->abort();
    finish_with(S::Failed, "the clip window had no frames");
    return;
  }
  if (!writer->finish(&err)) {
    encoder_failed(err.empty() ? "the clip could not be finished" : err);
    return;
  }
  finish_out(&out);
}

// [3.7 P-VIDEO1] «Video oluştur»: the marked moments of a replay, one after another in one file. One playback reaches them in the match's order:
//   * a device recording: one session, the «Öne çıkan anlar» jump to every segment (replay.cpp: the round start / point before it, then
//     unpaced to it);
//   * a stored server replay: the view runs forward to the next segment, or, when a round point lies before the segment and well ahead of the
//     view, a new view starts at that point (one session at a time; the writer stays);
// and only the steps the reel lets through go to the writer. As the clip, the job decides nothing a session sees but the jumps (ruling
// 133: docs/v37/P-VIDEO1.md). Between segments the pictures are not drawn (hooks_), the frames have no caption and no sound is kept.
void VideoExportJob::run_moments() {
  using S = app::VideoExportReport::State;
  namespace mo = replay::moments;
  using present::video::CaptionText;
  const std::vector<app::VideoExportRequest::Clip::Part>& parts = req_.clip.parts;
  std::vector<mo::Segment> segs;
  std::vector<std::vector<mo::CaptionTime>> times;
  std::vector<std::vector<std::shared_ptr<const CaptionText>>> texts;
  std::vector<std::vector<uint8_t>> cpus;   // [3.7 Z-FILM] per caption: who was a computer then
  std::vector<std::vector<std::vector<mo::Who>>> whos;   // [3.7 P-CILA2 H-442 4] per caption: said again with the panel's names
  bool captions = false;
  for (const auto& p : parts) {
    segs.push_back(mo::Segment{mo::Key{p.e, p.from_n}, mo::Key{p.e, p.to_n}, {}});
    std::vector<uint32_t> at;
    texts.emplace_back();
    whos.emplace_back();
    cpus.emplace_back();
    for (const auto& c : p.captions) {
      cpus.back().push_back(c.cpu);
      at.push_back(c.at_n);
      texts.back().push_back(std::make_shared<const CaptionText>(CaptionText{c.title, c.names}));
      whos.back().emplace_back();
      for (const auto& w : c.who) whos.back().back().push_back(mo::Who{w.first, w.second});
      captions = true;
    }
    times.push_back(mo::caption_times(segs.back(), at));
  }
  mo::Reel reel(segs, req_.server);
  const bool summ = req_.clip.summary;
  std::unique_ptr<present::video::CaptionPainter> measure;
  if (summ && !req_.clip.story_captions.empty()) captions = true;
  // [3.7 Z-FILM] the commentator. Without captions the picture itself depends on whether there are lines (no composer: 512x768), so that video asks first
  const app::VideoExportRequest::Clip::Spiker& speaker = req_.clip.spiker;
  const bool spiker = speaker.box != nullptr && (summ || captions || !speaker.box->take(cancel_).empty());
  std::unique_ptr<present::video::BubblePainter> bubble_measure;
  if (spiker) bubble_measure = std::make_unique<present::video::BubblePainter>(req_.framed, req_.fonts_dir);
  if (summ && captions && !req_.framed) measure = std::make_unique<present::video::CaptionPainter>(false,req_.fonts_dir);
  const char* path = summ ? std::getenv("BLT2_SUMMARY_AUDIT") : nullptr;
  std::unique_ptr<FILE, decltype(&std::fclose)> log(path && *path ? std::fopen(path,"w") : nullptr, std::fclose);
  if (log) std::fputs(kAuditHead, log.get());
  // the picture, as the clip's; with captions always a composer (the bare picture too: 1024x1536, the caption needs the pixels)
  std::string err;
  VideoSpec spec;
  spec.scale = req_.scale > 0 ? req_.scale : replay::clip::kScale;
  spec.audio_hz = session::kExportAudioHz;
  spec.codec = VideoCodec::H264;
  spec.audio_bitrate = replay::clip::kAudioBitrate;
  std::unique_ptr<present::video::PanelTracker> tracker;
  std::unique_ptr<present::video::PanelTracker> seats;   // [3.7 P-CILA2 H-442 4] the captions' names without a frame
  if (captions || summ || spiker) {   // [3.7 P-OZET] a summary always has a composer (the zoom, the end card)
    auto r = std::make_unique<present::video::Renderer>(req_.framed, req_.filter, frame_text(req_), req_.fonts_dir, filter_threads(), req_.high);
    auto p = std::make_unique<present::video::CaptionPainter>(req_.framed, req_.fonts_dir, req_.high);
    if (!p->fonts_ok()) std::fprintf(stderr, "[video] the captions' fonts did not load: the captions are left out\n");
    auto comp = std::make_shared<CaptionComposer>(std::move(r), std::move(p));
    if (summ) {
      auto card = std::make_unique<present::video::CardPainter>(req_.framed, req_.fonts_dir, req_.high);
      if (!card->fonts_ok()) std::fprintf(stderr, "[video] the end card's fonts did not load: the card shows no text\n");
      comp->summary(req_.framed, req_.high, std::move(card));
    }
    if (spiker) comp->commentator(std::make_unique<present::video::BubblePainter>(req_.framed, req_.fonts_dir, req_.high));
    spec.composer = comp;
    quality_of(req_, true, &spec);
    if (req_.framed) {
      tracker = std::make_unique<present::video::PanelTracker>(frame_text(req_));
    } else {   // [3.7 P-CILA2 H-442 4] no panel is drawn, but the captions name the seats as it would (a computer bomber "CPU")
      present::video::FrameText ft = frame_text(req_);
      ft.names = req_.clip.names;
      ft.seat_map = req_.clip.seat_map;
      seats = std::make_unique<present::video::PanelTracker>(ft);
    }
  } else {
    tracker = picture_of(req_, &spec);
  }
  VideoOut out(req_.out_path, req_.shelf, gallery_store());   // [3.7 P-GALERI]
  if (!out.open(&spec, &err)) return finish_with(S::Failed, err);
  std::unique_ptr<VideoWriter> writer = make_writer_(spec, &err);
  if (!writer) {
    encoder_failed(err.empty() ? "cannot start the encoder" : err);
    return;
  }
  AudioSplice splice(session::kExportAudioHz, session::kDsFrameHz, [&](const int16_t* a, uint32_t n) { return writer->add_audio(a, n); });
  auto sink = std::make_shared<ClipSink>(writer.get(), &frames_, captions || summ || spiker || tracker != nullptr);
  sink->splice = &splice;
  // [3.7 P-OZET3] «Maç özeti»: the story being collected; part_story[i] = the story part i is a take of
  const std::vector<su::Story>& stories = req_.clip.stories;
  std::vector<int> part_story, part_take;
  if (summ)
    for (size_t k = 0; k < stories.size(); ++k)
      for (size_t t = 0; t < stories[k].takes.size(); ++t) part_story.push_back(int(k)), part_take.push_back(int(t));
  su::Ledger ledger(stories,su::kMaxFrames-int(su::kCardFrames));
  Rushes rushes;
  size_t peak = 0;
  // [3.7 Z-FILM] stories played and not written yet: while the commentator still writes, the film goes on being played instead of standing still.
  // At most this much material waits (a story is up to about 34 MB); then the job waits for the lines (spiker::kWaitS at the most)
  std::deque<std::pair<size_t, Rushes>> held;
  const size_t hold = req_.shelf ? size_t(48) << 20 : size_t(96) << 20;
  const auto held_bytes = [&] {
    size_t n = 0;
    for (const auto& h : held) {
      n += h.second.bytes;
      for (const auto& a : h.second.audio) n += a.size() * sizeof(int16_t);
    }
    return n;
  };
  constexpr size_t bytes = size_t(kExportW) * kExportH * sizeof(uint32_t);
  std::vector<uint8_t> packed(summ ? ZSTD_compressBound(bytes) : 0);
  int shown = 0;             // stories in the video so far
  present::video::ZoomRect last_zoom;
  std::vector<uint32_t> last;
  std::shared_ptr<const present::video::PanelState> last_panel;
  int sourceBase = 0, lastSource = 0;
  uint32_t lastSet = 0;
  uint64_t slow_frames = 0;
  uint32_t at_n = 0;
  std::unique_ptr<session::EngineSession> s;
  std::shared_ptr<session::SpectatorLink> link;
  std::shared_ptr<ClipSource> src;
  bool hooked = false;
  const auto close = [&] {   // the session first (it holds the sink), then its link
    s.reset();
    if (hooked && hooks_.end) hooks_.end();
    hooked = false;
    if (link) link->stop();
    link.reset();
  };
  // a new session for the reel's segment; a server view from round point `point` (-1: from set 0)
  const auto open = [&](int point) {
    close();
    session::SessionConfig cfg = req_.cfg;
    if (req_.server) {
      session::SpectatorConfig sc = req_.spect;
      if (point >= 0) {
        sc.point_chain = req_.points.load(point);
        if (sc.point_chain) {
          sc.point_epoch = req_.points.epoch;
          sc.point_n = req_.points.n[size_t(point)];
          sc.point_round = size_t(point) < req_.points.round.size() ? req_.points.round[size_t(point)] : point + 1;
        } else {
          std::fprintf(stderr, "[moments] round point %d cannot be used: from the start\n", point + 1);
        }
      }
      link = open_server_replay(sc, cancel_, &cfg, &err);
      if (!link) return false;
    } else {
      src = std::make_shared<ClipSource>(req_.cfg.replay_source, [&reel] { return reel.controls(); });
      cfg.kind = session::SessionKind::Replay;
      cfg.replay_source = src;
    }
    cfg.av_sink = sink;
    cfg.audio_device = false;
    cfg.headless = true;
    hooked = bool(hooks_.create);
    s = hooked ? hooks_.create(cfg, &err) : session::EngineSession::create(cfg, &err);
    if (!s) {
      err = "the replay could not start: " + err;
      return false;
    }
    s->set_mix_volumes(req_.music, req_.effects);   // the game's sound only (voice chat never reaches a session)
    reel.restarted();
    return true;
  };
  // the round point a server view starts segment `i` at, the last one before it (-1: set 0); -2 = the open view, standing at set `at`,
  // runs on: no point lies between, or so few sets are left that a new view's boot would cost more
  constexpr uint32_t kRunCheaper = 900;
  const auto point_for = [&](size_t i, bool opened, uint32_t at) {
    int pt = -1;
    for (size_t k = 0; k < req_.points.n.size() && req_.points.load; ++k)
      if (req_.points.n[k] <= segs[i].from.n) pt = int(k);
    if (opened && (pt < 0 || req_.points.n[size_t(pt)] <= at || segs[i].from.n - at <= kRunCheaper)) return -2;
    return pt;
  };

  // [3.7 Z-FILM] a video of marked moments: every moment's line right after its last event, to the end of the piece or the next moment's first
  // event, as long as two seconds are left to read it
  struct Spoken {
    const app::VideoExportRequest::Clip::Spiker& sp;
    const std::vector<mo::Segment>& segs;
    const std::atomic<bool>& cancel;
    present::video::BubblePainter* painter;
    bool framed;
    std::array<std::pair<int, int>, kMaxPlayers> seen{};   // where each seat was last seen
    uint8_t known = 0;
    size_t seg = SIZE_MAX, now = SIZE_MAX;
    std::shared_ptr<present::video::BubbleText> text;
    void frame(session::EngineSession& s, size_t i, uint32_t n, bool on, MomentMeta* m) {
      if (i != seg) seg = i, now = SIZE_MAX, known = 0, text.reset();
      UiRamSnapshot ram;
      s.read_ram(ram);
      for (int q = 0; ram.valid && q < std::min(ram.n_players, int(kMaxPlayers)); ++q)
        if (ram.slot[size_t(q)].valid && ram.slot[size_t(q)].visible) seen[size_t(q)] = {ram.slot[size_t(q)].x, ram.slot[size_t(q)].y}, known = uint8_t(known | (1u << q));
      if (!on || i >= sp.of.size()) return;
      const auto& v = sp.of[i];
      for (size_t k = 0; k < v.size(); ++k) {
        uint32_t to = segs[i].to.n + 1;
        for (size_t o = 0; o < v.size(); ++o)
          if (v[o].first > v[k].last) to = std::min(to, v[o].first);
        const uint32_t from = v[k].last + uint32_t(su::kBubbleAfter);
        if (v[k].key.empty() || to < from + uint32_t(su::kBubbleMin) || n < from || n >= to) continue;
        if (now != k) {
          now = k;
          text.reset();
          const auto& lines = sp.box->take(cancel);
          const auto it = lines.find(v[k].key);
          const std::string line = it == lines.end() ? std::string() : sp.en ? it->second.en : it->second.tr;
          if (line.empty() || !painter->can(line)) continue;
          text = std::make_shared<present::video::BubbleText>();
          text->text = line;
          if (const std::string who = sp.speaker(v[k], it->second.s); painter->can_name(who)) text->who = who;   // [3.7 Z-ANAHTAR]
          std::vector<su::Area> event, who;
          for (int q = 0; q < kMaxPlayers; ++q) {
            if (!((known >> q) & 1u)) continue;
            const su::Area a = su::seat_area(seen[size_t(q)].first, seen[size_t(q)].second);
            if ((v[k].fallen >> q) & 1u) event.push_back(a);
            else if ((v[k].seats >> q) & 1u) who.push_back(a);
          }
          bool e = false, w = false;
          text->upper = su::upper_corner(event, who, [&](bool up) { return bubble_area(*painter, framed, present::video::BubbleText{line, up, text->who}); }, &e, &w);
          std::fprintf(stderr, "[spiker] piece %zu: the line of moment %zu from set %u to %u, %s, %d lines%s%s\n", i, k, from, to, text->upper ? "upper" : "lower",
                       painter->lines(*text), e ? ", over the place" : "", w ? ", over somebody" : "");
        }
        if (text) m->bubble = text, m->bubble_alpha = bubble_alpha(int(n - from), 0, int(to - from));
      }
    }
  } spoken{speaker, segs, cancel_, bubble_measure.get(), req_.framed, {}, 0, SIZE_MAX, SIZE_MAX, nullptr};

  std::string fail;
  // [3.7 P-OZET3] a story's film: directed, drawn and encoded, then its material goes
  const auto write_story = [&](size_t k, const Rushes& rushes) {
    const su::Film& film = rushes.film;
    if (film.src.empty() || !ledger.wanted(k)) return true;
    const size_t to_come = [&] {
      size_t n = 0;
      for (size_t q = k + 1; q < stories.size(); ++q) n += ledger.wanted(q) ? 1 : 0;
      return n;
    }();
    // the last story does not go to black: the end card comes up over its last picture
    su::Edit edit = su::direct(film,stories[k],su::look_of(size_t(shown),size_t(shown)+1+to_come,stories[k]),true,to_come != 0);
    if (!ledger.take(k,int(edit.frames.size()))) {
      std::fprintf(stderr,"[ozet] story %zu left out: %zu pictures do not fit\n",k,edit.frames.size());
      return true;
    }
    const uint64_t base = frames_.load();
    std::fprintf(stderr,"[ozet] planned %zu output frames from %zu source frames, story %zu, %s, %zu takes, %zu bytes\n",edit.frames.size(),
                 film.src.size(),k,su::name(edit.look),film.start.size(),rushes.bytes);
    auto cards = k < req_.clip.story_captions.size() ? titles(edit,req_.clip.story_captions[k],rushes,req_.clip.names,measure.get(),stories[k],frame_text(req_).cpu) : std::vector<Title>{};
    // [3.7 Z-FILM]
    const std::vector<Talk> talks = spiker ? talks_of(speaker,k,speaker.box->take(cancel_),film,stories[k],edit,req_.framed,*bubble_measure,&cards,measure.get()) : std::vector<Talk>{};
    for (const Talk& t : talks)
      std::fprintf(stderr,"[spiker] story %zu: the line of moment %d from picture %d to %d of %zu, %s, %d lines%s%s\n",k,t.moment,t.b.from,t.b.to,edit.frames.size(),
                   t.b.upper ? "upper" : "lower",bubble_measure->lines(*t.text),t.b.event ? ", over the place" : "",t.b.who ? ", over somebody" : "");
    const auto audio = su::sound(edit,rushes.audio,session::kExportAudioHz);
    std::vector<uint32_t> under, picture;
    int have = -1, have_under = -1;
    const auto unpack = [&](int source, std::vector<uint32_t>& to, int* which) {
      if (*which == source) return true;
      to.resize(bytes/sizeof(uint32_t));
      const auto& data = rushes.pictures[size_t(source)];
      *which = source;
      return ZSTD_decompress(to.data(),bytes,data.data(),data.size()) == bytes;
    };
    size_t pairs = 0;
    for (int j = 0; j < int(edit.frames.size()) && !cancel_.load(); ++j) {
      const su::Frame& f = edit.frames[size_t(j)];
      if (!unpack(f.source,picture,&have) || (f.under >= 0 && !unpack(f.under,under,&have_under))) {
        fail = "the encoder failed";
        return false;
      }
      last = picture;
      if (f.under >= 0) {   // the dissolve between two takes: the same field a little later, seen by the same camera
        const uint32_t w = uint32_t(std::lround(f.mix*256)), v = 256-w;
        for (size_t p = 0; p < last.size(); ++p) {
          const uint32_t a = last[p], b = under[p];
          last[p] = 0xFF000000u | ((((a & 0x00FF00FFu)*w + (b & 0x00FF00FFu)*v) >> 8) & 0x00FF00FFu) | ((((a & 0x0000FF00u)*w + (b & 0x0000FF00u)*v) >> 8) & 0x0000FF00u);
        }
      }
      const auto v = su::view_at(float(f.x),float(f.y),float(f.z));
      auto m = std::make_shared<MomentMeta>();
      m->zoom = last_zoom = {v.x,v.y,v.w,v.h};
      m->light = float(f.light);
      if (tracker) m->panel = rushes.panels[size_t(f.source)];
      for (const auto& c : cards) {
        if (j < c.from || j >= c.to || (c.hide && f.speed < 1)) continue;
        m->caption = c.text;
        m->alpha = std::min(1.f,float(std::min(j-c.from+1,c.to-j))/12);
      }
      const Talk* talk = nullptr;   // [3.7 Z-FILM]
      for (const Talk& t : talks)
        if (const float a = bubble_alpha(j,t.b.from,t.b.to); a > 0) m->bubble = t.text, m->bubble_alpha = a, talk = &t;
      const size_t upto = std::min(audio.size()/2,size_t(std::lround((j+1)*session::kExportAudioHz/session::kDsFrameHz)));
      if (!writer->add_video(last.data(),m) || !splice.push(audio.data()+2*pairs,uint32_t(upto-pairs))) {
        encoder_ = true;
        fail = writer->error().empty() ? "the encoder failed" : writer->error();
        return false;
      }
      pairs = upto;
      lastSource = sourceBase+f.source;
      lastSet = film.src[size_t(f.source)].set;
      if (log) {
        AuditRow row;
        row.part = size_t(shown);
        row.video = base+uint64_t(j);
        row.set = lastSet;
        row.source = lastSource;
        row.caption = m->alpha;
        if (talk) row.bubble = m->bubble_alpha, row.talk = talk;
        row.look = su::name(edit.look);
        row.shot = "field";
        row.approach = j >= edit.approach_from && j < edit.approach_to;
        int near = -1;
        for (const su::Hit& h : edit.hits) {
          if (h.video == j) row.kind = int(h.kind);
          if (near < 0 || std::abs(h.video-j) < near) near = std::abs(h.video-j), row.shot = h.shot;
        }
        present::video::CaptionBox box;
        if (measure && m->caption) box = measure->box(*m->caption);
        audit(log.get(),row,f,&film.src[size_t(f.source)],f.source ? &film.src[size_t(f.source-1)] : nullptr,box);
      }
      frames_.fetch_add(1,std::memory_order_relaxed);
      if (f.speed < 1) ++slow_frames;
    }
    sourceBase += int(film.src.size());
    last_panel = rushes.panels[size_t(edit.frames.back().source)];
    ++shown;
    if (!splice.cut(frames_.load())) {
      encoder_ = true;
      fail = "the encoder failed";
      return false;
    }
    return true;
  };

  uint64_t last_sets = 0, last_seen = 0, seg_frames = 0;
  int sessions = 0;
  auto stall = std::make_unique<StallGuard>(req_.server);
  if (!open(point_for(0, false, 0))) fail = err.empty() ? "cancelled" : err;
  else ++sessions;
  bool skip = hooked;   // create() starts with the pictures off
  while (fail.empty() && !reel.done() && !cancel_.load(std::memory_order_relaxed)) {
    if (hooked && skip == reel.capturing()) {
      skip = !skip;
      if (hooks_.skip_pictures) hooks_.skip_pictures(skip);
    }
    const size_t i = reel.index();
    sink->on = reel.capturing();
    if (summ) {
      if (rushes.audio.size() <= size_t(part_take[i])) rushes.audio.resize(size_t(part_take[i])+1);
      sink->record = &rushes.audio[size_t(part_take[i])];
    }
    const uint64_t frames_before = frames_.load(std::memory_order_relaxed);
    if (link) link->set_replay_controls(reel.controls());
    s->step();
    session::ReplayProgress pr = link ? link->replay_progress() : src->progress();
    if (pr.key_valid) at_n = pr.key_n;
    if (tracker) track_panel(*s, pr, tracker.get());
    if (seats) track_panel(*s, pr, seats.get());
    if (summ) {
      for (auto& picture : sink->take()) {
        if (!ledger.wanted(size_t(part_story[i]))) continue;   // it no longer fits: played past, not kept
        su::Source f;
        f.set = at_n;
        s->read_ram(f.ram);
        UiKarne karne;
        // The return value means the result card is on screen. The live counters in the output are valid during play as well.
        s->read_karne(karne);
        f.holders = karne.key_holders;
        session::ram_view::ExitField field;
        if (karne.key_mode && f.ram.valid && session::ram_view::read_exit(s->main_ram(),s->main_ram_size(),s->rom_known(),field) && !field.covered()) {
          f.doorX = 16 + 16*field.column;
          f.doorY = 24 + 16*field.row;
        }
        for (int q = 0; q < kMaxPlayers; ++q) f.goals[q] = karne.seat[q].goals;
        while (rushes.film.start.size() <= size_t(part_take[i])) rushes.film.start.push_back(int(rushes.film.src.size()));
        rushes.film.src.push_back(f);
        rushes.panels.push_back(tracker ? tracker->state() : seats->state());
        const size_t n = ZSTD_compress(packed.data(),packed.size(),picture.data(),bytes,1);
        if (ZSTD_isError(n)) {
          fail = "the encoder failed";
          break;
        }
        rushes.bytes += n;
        rushes.pictures.emplace_back(packed.begin(),packed.begin()+n);
        ++seg_frames;
      }
      peak = std::max(peak,rushes.bytes + (held.empty() ? 0 : held_bytes()));
    } else if (captions || spiker) {
      auto m = std::make_shared<MomentMeta>();
      if (tracker) m->panel = tracker->state();
      for (size_t k = 0; sink->on && k < times[i].size(); ++k) {
        const float a = mo::caption_alpha(times[i][k], mo::caption_place(segs[i], at_n));   // [3.7 P-CILA3]
        if (a > 0) m->caption = texts[i][k], m->alpha = a;
        // [3.7 P-CILA2 H-442 4] the names of the panel of this frame (P6 is "CPU" there once the game reads a computer bomber at it)
        const std::shared_ptr<const present::video::PanelState> ps = tracker ? tracker->state() : seats ? seats->state() : nullptr;
        if (a > 0 && ps && !whos[i][k].empty()) {
          std::array<std::string, kMaxPlayers> names = req_.clip.names;
          panel_names(ps, &names);
          computers(cpus[i][k], frame_text(req_).cpu, &names);
          const std::string said = mo::who_text(whos[i][k], names);
          if (said != texts[i][k]->names) texts[i][k] = std::make_shared<const CaptionText>(CaptionText{texts[i][k]->title, said}), m->caption = texts[i][k];
        }
      }
      if (spiker) spoken.frame(*s, i, at_n, sink->on, m.get());   // [3.7 Z-FILM]
      sink->flush(m);
    } else if (tracker) {
      sink->flush(tracker->state());
    }
    // [3.7 P-OZET] the reel and the captions count the session's frames, not the copies of a slow part
    const uint64_t got = frames_.load(std::memory_order_relaxed) - frames_before;
    if (!summ) seg_frames += got;
    for (const session::SessionEvent& ev : s->take_events()) {
      if (ev.kind == session::SessionEventKind::Error && fail.empty()) fail = ev.text.empty() ? "the replay stopped" : ev.text;
      if (ev.kind == session::SessionEventKind::SpectateEnd && link) {
        if (server_replay_done(ev.text) || ev.text.empty()) pr.ended = true;
        else if (fail.empty()) fail = "the view ended: " + ev.text;
      }
    }
    if (!fail.empty()) break;
    if (sink->failed()) {
      encoder_ = true, fail = writer->error().empty() ? "the encoder failed" : writer->error();
      break;
    }
    reel.after_step(pr, seg_frames);
    if (reel.just_finished()) {
      std::fprintf(stderr, "[moments] segment %zu/%zu sets %u..%u: %llu frames\n", i + 1, segs.size(), segs[i].from.n, segs[i].to.n,
                   (unsigned long long)seg_frames);
      if (summ && (reel.done() || part_story[reel.index()] != part_story[i])) {
        held.emplace_back(size_t(part_story[i]), std::move(rushes));   // [3.7 Z-FILM] written at once, unless the commentator is still writing
        rushes = Rushes{};
        while (!held.empty() && (!spiker || speaker.box->settled() || held_bytes() > hold) && write_story(held.front().first, held.front().second)) held.pop_front();
        if (!fail.empty()) break;
      }
      if (!summ && !splice.cut(frames_.load(std::memory_order_relaxed))) {
        encoder_ = true, fail = writer->error().empty() ? "the encoder failed" : writer->error();
        break;
      }
      seg_frames = 0;
      const int pt = reel.done() || !req_.server ? -2 : point_for(reel.index(), true, pr.key_n);
      if (pt >= 0) {
        if (!open(pt)) {
          fail = err.empty() ? "cancelled" : err;
          break;
        }
        ++sessions;
        skip = hooked;
        stall = std::make_unique<StallGuard>(true);
        last_sets = last_seen = 0;
      }
      continue;
    }
    const session::SessionPhase ph = s->phase();
    if (ph == session::SessionPhase::Ended || ph == session::SessionPhase::Crashed) {
      fail = "the replay session ended early";
      break;
    }
    const bool idle = pr.sets == last_sets && sink->seen() == last_seen && (pr.started || link);   // as the clip's
    last_sets = pr.sets;
    last_seen = sink->seen();
    if (stall->step(idle)) {
      fail = "the replay stalled";
      break;
    }
  }
  while (fail.empty() && !cancel_.load() && !held.empty() && write_story(held.front().first, held.front().second)) held.pop_front();   // [3.7 Z-FILM] waits for the lines
  close();
  // [3.7 P-OZET] the end card: kCardS over the last picture, in silence
  if (summ && fail.empty() && !cancel_.load() && !last.empty()) {
    const app::VideoExportRequest::Clip::Card& c = req_.clip.card;
    std::array<std::string, kMaxPlayers> names = req_.clip.names;
    panel_names(last_panel, &names);
    auto ct = std::make_shared<present::video::CardText>();
    ct->title = c.title;
    ct->footer = c.footer;
    for (int q = 0; q < kMaxPlayers; ++q)
      if ((c.winners >> q) & 1u)
        ct->names.push_back(present::video::CardName{replay::summary::seat_list(uint8_t(1u << q), names), c.seat_team[size_t(q)] >= 0 ? c.seat_team[size_t(q)] : q});
    for (const auto& l : c.lines)
      ct->lines.push_back(replay::summary::card_line_text(c.en ? Lang::En : Lang::Tr, replay::summary::CardLine{l.kind, l.seats, l.value}, names));
    const uint32_t n = replay::summary::kCardFrames, fade = 18;
    std::fprintf(stderr, "[ozet] end card from video frame %llu\n", (unsigned long long)frames_.load(std::memory_order_relaxed));
    // each frame with its own silence: the writer interleaves the two tracks and stops taking pictures far ahead of the sound
    std::vector<int16_t> quiet(size_t(4096) * 2, 0);
    uint64_t pushed = 0;
    for (uint32_t k = 0; k < n && fail.empty(); ++k) {
      auto m = std::make_shared<MomentMeta>();
      if (tracker) m->panel = last_panel;
      m->zoom = last_zoom;   // the picture under the card is the film's last one, as the camera left it
      m->card = ct;
      m->card_alpha = std::min(1.0f, float(k + 1) / float(fade));
      if (!writer->add_video(last.data(), m)) {
        fail = writer->error().empty() ? "the encoder failed" : writer->error(), encoder_ = true;
        break;
      }
      if (log) {
        su::Frame frozen;
        frozen.speed = 0;
        frozen.role = "card";
        AuditRow row;
        row.part = size_t(shown);
        row.video = frames_.load();
        row.set = lastSet;
        row.source = lastSource;
        row.card = m->card_alpha;
        audit(log.get(),row,frozen);
      }
      frames_.fetch_add(1, std::memory_order_relaxed);
      const uint64_t upto = uint64_t(double(k + 1) * session::kExportAudioHz / session::kDsFrameHz + 0.5);
      while (pushed < upto && fail.empty()) {
        const uint32_t q = uint32_t(std::min<uint64_t>(upto - pushed, 4096));
        if (!splice.push(quiet.data(), q)) fail = writer->error().empty() ? "the encoder failed" : writer->error(), encoder_ = true;
        pushed += q;
      }
    }
    if (fail.empty() && !splice.cut(frames_.load(std::memory_order_relaxed))) fail = "the encoder failed", encoder_ = true;
    std::fprintf(stderr, "[ozet] %d stories (%d left out while writing), %zu takes, peak %zu bytes of pictures, %llu slow frames, end card %u frames (%zu names, %zu lines)\n",
                 shown, ledger.dropped(), parts.size(), peak,
                 (unsigned long long)slow_frames, n, ct->names.size(), ct->lines.size());
  }
  std::fprintf(stderr, "[moments] %zu segments, %llu frames, %llu sound pairs, %d session%s%s\n", segs.size(), (unsigned long long)frames_.load(),
               (unsigned long long)splice.written(), sessions, sessions == 1 ? "" : "s", reel.ended_early() ? ", the file ended" : "");
  if (cancel_.load()) {
    writer->abort();
    finish_with(S::Cancelled, "");
    return;
  }
  if (!fail.empty()) {
    writer->abort();
    finish_with(S::Failed, fail);
    return;
  }
  if (frames_.load() == 0) {
    writer->abort();
    finish_with(S::Failed, "the marked moments had no frames");
    return;
  }
  if (!writer->finish(&err)) {
    encoder_failed(err.empty() ? "the video could not be finished" : err);
    return;
  }
  finish_out(&out);
}

}  // namespace blt2::host
