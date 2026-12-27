// ios/app/src/ios_photos.mm -- [3.7 P-GALERI] a finished video goes to Photos (owner ruling 435; docs/v37/P-GALERI.md): the iPhone / iPad half
// of app/video_shelf.h. The order is the app's (VideoHome): share sheet closed, app in front, the "add only" question (iOS asks at the first
// finished video), then the file is MOVED into the library (shouldMoveFile: no second copy). It leaves the clips folder only after Photos said
// that the change was made; refused or failed, it stays in Files > Octoblast > clips.
// The plain library, no "Octoblast" album: finding or adding to an album needs the right to read the library, which the app does not ask for.
#import <Photos/Photos.h>
#import <UIKit/UIKit.h>

#include <dirent.h>
#include <sys/clonefile.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "app/video_shelf.h"
#include "clip_share.h"
#include "host/desktop/platform_desktop.h"
#include "ios_host.h"

namespace {

using blt2::app::VideoShelf;

class PhotosShelf final : public VideoShelf {
 public:
  explicit PhotosShelf(std::string data_root) : root_(std::move(data_root)), job_(std::make_shared<Job>()) {}

  Access access() override {
    switch ([PHPhotoLibrary authorizationStatusForAccessLevel:PHAccessLevelAddOnly]) {
      case PHAuthorizationStatusNotDetermined: return Access::Ask;
      case PHAuthorizationStatusAuthorized: return Access::Granted;
      default: return Access::Refused;   // denied, restricted, limited
    }
  }
  void ask() override {
    std::fprintf(stderr, "[ios] photos: asking for \"add only\"\n");
    [PHPhotoLibrary requestAuthorizationForAccessLevel:PHAccessLevelAddOnly handler:^(PHAuthorizationStatus st) {
      std::fprintf(stderr, "[ios] photos: %s\n", st == PHAuthorizationStatusAuthorized ? "allowed" : "not allowed");
    }];
  }
  bool in_front() const override { return UIApplication.sharedApplication.applicationState == UIApplicationStateActive; }
  bool hidden() const override { return UIApplication.sharedApplication.applicationState == UIApplicationStateBackground; }
  bool direct() const override { return false; }
  bool sharing() const override { return octo_ios::share_sheet_up(); }

  void save(const std::string& path) override {
    auto job = job_ = std::make_shared<Job>();
    if (!blt2::host::clip_share_file_ok(path, root_)) return job->end(false, "not a finished video of the clips folder");
    std::fprintf(stderr, "[ios] photos: moving\n");
    NSString* p = [NSString stringWithUTF8String:path.c_str()];
    NSURL* url = [NSURL fileURLWithPath:p];
    [[PHPhotoLibrary sharedPhotoLibrary] performChanges:^{
      PHAssetResourceCreationOptions* o = [PHAssetResourceCreationOptions new];
      o.shouldMoveFile = YES;
      o.originalFilename = p.lastPathComponent;
      [[PHAssetCreationRequest creationRequestForAsset] addResourceWithType:PHAssetResourceTypeVideo fileURL:url options:o];
    } completionHandler:^(BOOL ok, NSError* e) {
      struct stat st {};
      const bool there = lstat(path.c_str(), &st) == 0;
      if (ok && there) unlink(path.c_str());   // Photos has it: no second copy
      const std::string why = e != nil ? std::string(e.domain.UTF8String) + " " + std::to_string(e.code) : std::string();
      std::fprintf(stderr, "[ios] photos: %s (%s) %s\n", ok ? "saved" : "not saved", there ? "the file was still there" : "the file was moved", why.c_str());
      job->end(ok, why);
    }];
  }
  // [3.7 P-CILA4] (GAL-2) a copy-on-write twin (APFS: no second set of blocks) in <tmp>/clips, which the Files app does not show; the share sheet's rule
  // is the same as for <data>/clips (clip_share.h). A disk that cannot clone: no twin, the card then has no «Paylaş» once Photos has the video
  std::string keep(const std::string& path) override {
    if (!blt2::host::clip_share_file_ok(path, root_)) return {};
    const std::string dir = octo_ios::share_twins_root() + "/clips";
    mkdir(octo_ios::share_twins_root().c_str(), 0700);
    mkdir(dir.c_str(), 0700);
    const std::string to = dir + path.substr(path.rfind('/'));
    unlink(to.c_str());
    if (clonefile(path.c_str(), to.c_str(), CLONE_NOFOLLOW) != 0 || !blt2::host::clip_share_file_ok(to, octo_ios::share_twins_root())) {
      std::fprintf(stderr, "[ios] photos: no twin for the share sheet (%d)\n", errno);
      return {};
    }
    std::fprintf(stderr, "[ios] photos: a twin is kept for the share sheet\n");
    return to;
  }
  void let_go(const std::string& kept) override {
    if (!blt2::host::clip_share_path_ok(kept, octo_ios::share_twins_root())) return;
    std::fprintf(stderr, "[ios] photos: the twin is gone (%d)\n", unlink(kept.c_str()));
  }

  Save saved(std::string* err) override {
    std::lock_guard<std::mutex> lk(job_->mu);
    *err = job_->err;
    return job_->state;
  }

 private:
  struct Job {
    std::mutex mu;
    Save state = Save::Running;
    std::string err;
    void end(bool ok, const std::string& e) {
      std::lock_guard<std::mutex> lk(mu);
      state = ok ? Save::Done : Save::Failed;
      err = ok ? std::string() : e.empty() ? "Photos refused the video" : e;
    }
  };
  std::string root_;
  std::shared_ptr<Job> job_;
};

}  // namespace

namespace octo_ios {
std::string share_twins_root() {
  static const std::string r = [] {
    std::string t = NSTemporaryDirectory().UTF8String;
    while (t.size() > 1 && t.back() == '/') t.pop_back();
    return t + "/share";
  }();
  return r;
}
void photos_start(const std::string& data_root) {
  // [3.7 P-CILA4] the twins of an app that was killed
  const std::string dir = share_twins_root() + "/clips";
  if (DIR* d = opendir(dir.c_str())) {
    int n = 0;
    while (const dirent* e = readdir(d))
      if (blt2::host::clip_share_name_ok(e->d_name) && unlink((dir + "/" + e->d_name).c_str()) == 0) ++n;
    closedir(d);
    if (n > 0) std::fprintf(stderr, "[ios] photos: %d old twin(s) removed\n", n);
  }
  blt2::host::DesktopPlatform::video_shelf() = std::make_shared<PhotosShelf>(data_root);
}
}  // namespace octo_ios
