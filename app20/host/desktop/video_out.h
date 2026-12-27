// app20/host/desktop/video_out.h -- [3.7 P-GALERI] the file a video job writes (docs/v37/P-GALERI.md). A desktop: the file itself, as before.
// iPhone / iPad: <name>.part.mp4 beside it, renamed when it is whole. Android: an entry of the system's gallery that nobody sees until it is
// published (GalleryStore, android/src/android_gallery.cpp). Whatever is not committed is gone when the VideoOut goes: declare it before the
// writer, so that the writer has closed the file by then.
#pragma once

#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "host/desktop/video_writer.h"

namespace blt2::host {

class GalleryStore {
 public:
  struct Entry {
    int fd = -1;         // read / write, the caller closes it
    std::string id;      // the system's address of the entry (content://...)
    std::string name;    // the name it got (the gallery changes one that is taken)
  };
  virtual ~GalleryStore() = default;
  // any thread; `id` is remembered on the disk until publish / discard, so the next start removes what a killed app left
  virtual bool create(const std::string& name, Entry* e, std::string* err) = 0;
  virtual bool publish(Entry* e, std::string* err) = 0;   // `id` and `name` may change (what other apps are given)
  virtual void discard(const std::string& id) = 0;
};

// the phone's entry point sets it before the host starts; null everywhere else
inline GalleryStore*& gallery_store() {
  static GalleryStore* g = nullptr;
  return g;
}

inline std::string video_part_path(const std::string& out) {   // the app removes what a killed process left (app_state.cpp videos_tidy)
  const size_t n = out.size() >= 4 && out.compare(out.size() - 4, 4, ".mp4") == 0 ? out.size() - 4 : out.size();
  return out.substr(0, n) + ".part.mp4";
}

class VideoOut {
 public:
  VideoOut(std::string out, bool phone, GalleryStore* gallery) : out_(std::move(out)), phone_(phone), gallery_(phone ? gallery : nullptr) {}
  ~VideoOut() { drop(); }
  VideoOut(const VideoOut&) = delete;
  VideoOut& operator=(const VideoOut&) = delete;

  // where the writer writes
  bool open(VideoSpec* spec, std::string* err) {
    spec->path = phone_ && gallery_ == nullptr ? video_part_path(out_) : out_;
    if (gallery_ == nullptr) return true;
    if (!gallery_->create(std::filesystem::u8path(out_).filename().u8string(), &e_, err)) return false;
    open_ = true;
    spec->fd = e_.fd;
    return true;
  }
  // the writer finished: the video gets its name / is shown in the gallery. False: nothing stays
  bool commit(std::string* err) {
    if (gallery_ != nullptr) {
      close_fd();
      if (!gallery_->publish(&e_, err)) return false;
      open_ = false;
      if (!e_.name.empty()) out_ = (std::filesystem::u8path(out_).parent_path() / std::filesystem::u8path(e_.name)).u8string();
      return true;
    }
    if (!phone_) return true;
    const std::filesystem::path part = std::filesystem::u8path(video_part_path(out_));
    std::error_code ec, gone;
    std::filesystem::rename(part, std::filesystem::u8path(out_), ec);
    if (!ec) return true;
    if (err) *err = "the finished video could not be renamed: " + ec.message();
    std::filesystem::remove(part, gone);
    return false;
  }
  const std::string& path() const { return out_; }
  std::string uri() const { return gallery_ != nullptr ? e_.id : std::string(); }

 private:
  void close_fd() {
#if !defined(_WIN32)
    if (e_.fd >= 0) ::close(e_.fd);
#endif
    e_.fd = -1;
  }
  void drop() {
    close_fd();
    if (open_) gallery_->discard(e_.id);
    open_ = false;
  }
  std::string out_;
  bool phone_;
  GalleryStore* gallery_;
  GalleryStore::Entry e_;
  bool open_ = false;
};

}  // namespace blt2::host
