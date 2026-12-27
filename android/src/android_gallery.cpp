// android/src/android_gallery.cpp -- [3.7 P-GALERI] a phone's videos go straight into the gallery (owner ruling 435; docs/v37/P-GALERI.md):
// the Android half of app/video_shelf.h (the permission, the app's start; SDL's thread) and of host/desktop/video_out.h (one video's entry;
// the video job's thread). Everything is done by Gallery.java through OctoblastActivity.gallery(verb, text).
#include <SDL.h>
#include <android/log.h>
#include <jni.h>

#include <cstdlib>
#include <memory>
#include <string>

#include "app/video_shelf.h"
#include "host/desktop/platform_desktop.h"
#include "host/desktop/video_out.h"

namespace {

// OctoblastActivity.gallery: the answer, "!text" = an error
std::string call(const char* verb, const std::string& arg = std::string()) {
  JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());   // (attaches the job's thread)
  jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
  if (env == nullptr || activity == nullptr) return "!no activity";
  std::string out = "!no answer";
  jclass cls = env->GetObjectClass(activity);
  jmethodID mid = env->GetMethodID(cls, "gallery", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
  if (mid != nullptr) {
    jstring jv = env->NewStringUTF(verb), ja = env->NewStringUTF(arg.c_str());
    jstring r = static_cast<jstring>(env->CallObjectMethod(activity, mid, jv, ja));
    if (!env->ExceptionCheck() && r != nullptr) {
      const char* c = env->GetStringUTFChars(r, nullptr);
      if (c != nullptr) {
        out = c;
        env->ReleaseStringUTFChars(r, c);
      }
      env->DeleteLocalRef(r);
    }
    env->DeleteLocalRef(jv);
    env->DeleteLocalRef(ja);
  }
  if (env->ExceptionCheck()) env->ExceptionClear();
  env->DeleteLocalRef(cls);
  env->DeleteLocalRef(activity);
  if (!out.empty() && out[0] == '!') __android_log_print(ANDROID_LOG_ERROR, "octoblast", "gallery: %s: %s", verb, out.c_str() + 1);
  return out;
}

bool failed(const std::string& r, std::string* err) {
  if (r.empty() || r[0] != '!') return false;
  if (err != nullptr) *err = "gallery: " + r.substr(1);
  return true;
}

class Store final : public blt2::host::GalleryStore {
 public:
  bool create(const std::string& name, Entry* e, std::string* err) override {
    const std::string r = call("create", name);   // fd, id, name
    if (failed(r, err)) return false;
    const size_t a = r.find('\n'), b = a == std::string::npos ? a : r.find('\n', a + 1);
    if (b == std::string::npos) return false;
    e->fd = std::atoi(r.c_str());
    e->id = r.substr(a + 1, b - a - 1);
    e->name = r.substr(b + 1);
    return true;
  }
  bool publish(Entry* e, std::string* err) override {
    const std::string r = call("publish", e->id);   // id, name
    if (failed(r, err)) return false;
    const size_t a = r.find('\n');
    e->id = r.substr(0, a);
    if (a != std::string::npos && a + 1 < r.size()) e->name = r.substr(a + 1);
    return true;
  }
  void discard(const std::string& id) override { call("discard", id); }
};

class Shelf final : public blt2::app::VideoShelf {
 public:
  Access access() override {
    const std::string r = call("access");
    return r == "0" ? Access::Granted : r == "1" ? Access::Ask : Access::Refused;
  }
  void ask() override { call("ask"); }
  bool direct() const override { return true; }
  std::string space_dir() const override {
    if (dir_.empty()) dir_ = call("space_dir");
    return dir_.empty() || dir_[0] == '!' ? std::string() : dir_;
  }
  void tidy(const std::string& clips) override {
    call("tidy", clips);
    next_look_ = 0;
  }
  void opened() override { call("opened"); }   // [3.7 P-GALERI2]
  int take_moved() override {   // asked every frame: Java once a second
    const Uint32 t = SDL_GetTicks();
    if (t < next_look_) return 0;
    next_look_ = t + 1000;
    return std::atoi(call("take_moved").c_str());
  }

  int64_t take_short() override {   // [3.7 P-CILA4] asked every frame of Tekrarlar: Java once a second
    const Uint32 t = SDL_GetTicks();
    if (t < next_short_) return 0;
    next_short_ = t + 1000;
    return std::atoll(call("take_short").c_str());
  }

 private:
  mutable std::string dir_;
  Uint32 next_look_ = 0, next_short_ = 0;
};

}  // namespace

void blt2_android_install_gallery() {
  static Store store;
  blt2::host::gallery_store() = &store;
  blt2::host::DesktopPlatform::video_shelf() = std::make_shared<Shelf>();
}
