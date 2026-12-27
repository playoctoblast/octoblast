// app20/app/video_shelf.h -- [3.7 P-GALERI] where a phone's finished videos go (owner ruling 435; docs/v37/P-GALERI.md): Android the gallery
// (Movies/Octoblast), iPhone / iPad Photos, or, when Photos may not be used, the clips folder the Files app shows. No finished video lies in a
// place the player cannot open, and the app never deletes one.
//
// VideoShelf is what the platform can do (android/src/android_gallery.cpp, ios/app/src/ios_photos.mm; a fake in the tests); VideoHome is the
// order of the steps. Every call comes from the app's thread and none waits. A desktop has no shelf: its folder opens, as before.
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <utility>

namespace blt2::app {

class VideoShelf {
 public:
  enum class Access : uint8_t { Granted, Ask, Refused };
  enum class Save : uint8_t { Running, Done, Failed };
  virtual ~VideoShelf() = default;

  // Ask = not answered yet. ask() puts the system's question on the screen (again after a refusal, where the system allows it); access() is
  // Ask until the answer is there
  virtual Access access() = 0;
  virtual void ask() = 0;
  virtual bool in_front() const { return true; }   // a question can be shown now
  virtual bool hidden() const { return false; }    // in the background: nothing is begun

  // true (Android): the writer puts the video into the gallery itself (host/desktop/video_out.h), so the permission comes before the start.
  // false (iOS): a finished file is handed to save()
  virtual bool direct() const = 0;
  virtual std::string space_dir() const { return {}; }   // direct: a folder of the disk the gallery is on ("" = the clips folder's)

  // direct, once at the app's start: the unfinished gallery entries of a killed app go; the videos older builds kept in `clips` (the app's
  // hidden folder) move to the gallery. Runs on; take_moved() = how many arrived since the last call
  virtual void tidy(const std::string& clips) { (void)clips; }
  virtual int take_moved() { return 0; }
  // [3.7 P-CILA4] (GAL-6) bytes missing for the biggest of the older videos that did not move for want of space (0 = none); said once per call
  virtual int64_t take_short() { return 0; }
  // [3.7 P-GALERI2] the player opened the place of the videos (Tekrarlar): Android 8 / 9 asks for the gallery here, once, when older videos still
  // wait in the hidden folder
  virtual void opened() {}

  // not direct: the system's share sheet still needs the file; save() moves the file at `path` into the photo library (the file goes only after
  // the library confirmed it), saved() is its state
  virtual bool sharing() const { return false; }
  virtual void save(const std::string& path) { (void)path; }
  virtual Save saved(std::string* err) { (void)err; return Save::Failed; }
  // [3.7 P-CILA4] (GAL-2) the app may add to the library, not read it, so a video that moved there cannot be shared again. keep() makes its twin for
  // the share sheet just before save(): the same blocks of the disk under a second name in the system's temporary folder ("" = not possible);
  // let_go() removes it. The next start removes what a killed app left
  virtual std::string keep(const std::string& path) { (void)path; return {}; }
  virtual void let_go(const std::string& kept) { (void)kept; }
};

enum class VideoPlace : uint8_t { None, Gallery, Photos, Files };
inline const char* to_string(VideoPlace p) {
  return p == VideoPlace::Gallery ? "gallery" : p == VideoPlace::Photos ? "photos" : p == VideoPlace::Files ? "files" : "none";
}

class VideoHome {
 public:
  enum class Start : uint8_t { Go, Wait, Refused };
  struct End {
    std::string path;
    VideoPlace place = VideoPlace::None;
    std::string error;   // Files: why it is not in Photos (English, the log)
    bool again = false;  // [3.7 P-CILA3] Files, because Photos failed (not refused): worth another try
    bool old = false;    // ... and this was one: an older video, not one that has just ended
  };

  // ---- before the start (direct shelves only): Go, or Wait while the system asks; then start_answer() every tick
  Start start(VideoShelf* s) {
    waiting_ = false;
    if (s == nullptr || !s->direct() || s->access() == VideoShelf::Access::Granted) return Start::Go;
    s->ask();
    waiting_ = true;
    return Start::Wait;
  }
  Start start_answer(VideoShelf* s) {
    if (!waiting_) return Start::Wait;
    const VideoShelf::Access a = s != nullptr ? s->access() : VideoShelf::Access::Refused;
    if (a == VideoShelf::Access::Ask) return Start::Wait;
    waiting_ = false;
    return a == VideoShelf::Access::Granted ? Start::Go : Start::Refused;
  }
  bool start_waiting() const { return waiting_; }
  void start_drop() { waiting_ = false; }

  // ---- after the end (not direct): the finished file waits until the share sheet is closed and the app is on screen, then the permission (asked
  // once per video, never before the first one), then the library
  void finished(const std::string& path) { jobs_.push_back({path, false}); }
  // [3.7 P-GALERI2] at the app's start, [3.7 P-CILA3] or when Photos may be tried again: a finished video that did not get there. Only with the
  // permission there is; it never asks
  void leftover(const std::string& path) { jobs_.push_back({path, true}); }
  bool pending(const std::string& path) const {
    for (const Job& j : jobs_)
      if (j.path == path) return true;
    return false;
  }
  bool saving(const std::string& path) const { return step_ == Step::Saving && !jobs_.empty() && jobs_.front().path == path; }
  // every tick; true = one video has its place
  bool tick(VideoShelf* s, End* out) {
    if (jobs_.empty() || s == nullptr) return false;
    if (step_ == Step::Saving) {
      std::string err;
      const VideoShelf::Save st = s->saved(&err);
      if (st == VideoShelf::Save::Running) return false;
      return end(st == VideoShelf::Save::Done ? VideoPlace::Photos : VideoPlace::Files, err, out, st == VideoShelf::Save::Failed);
    }
    if (s->sharing() || s->hidden()) return false;
    const VideoShelf::Access a = s->access();
    if (jobs_.front().old && a != VideoShelf::Access::Granted) {
      jobs_.pop_front();
      return false;
    }
    if (a == VideoShelf::Access::Refused) return end(VideoPlace::Files, "no access to Photos", out);
    if (a == VideoShelf::Access::Ask) {
      if (step_ == Step::Wait && s->in_front()) {
        step_ = Step::Asked;
        s->ask();
      }
      return false;
    }
    step_ = Step::Saving;
    if (!jobs_.front().old) kept_ = s->keep(jobs_.front().path);   // [3.7 P-CILA4] a card may still be up for it
    s->save(jobs_.front().path);
    return false;
  }
  std::string take_kept() { return std::exchange(kept_, std::string()); }   // the twin of the video that has just got its place

 private:
  enum class Step : uint8_t { Wait, Asked, Saving };
  struct Job {
    std::string path;
    bool old = false;
  };
  bool end(VideoPlace p, std::string err, End* out, bool again = false) {
    *out = End{jobs_.front().path, p, std::move(err), again, jobs_.front().old};
    jobs_.pop_front();
    step_ = Step::Wait;
    return true;
  }
  bool waiting_ = false;
  std::deque<Job> jobs_;
  std::string kept_;
  Step step_ = Step::Wait;
};

}  // namespace blt2::app
