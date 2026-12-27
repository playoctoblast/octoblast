// android/src/android_own_key.cpp -- [3.7 Z-ANAHTAR] the player's own Claude key on Android (app20/app/own_key.h, host/desktop/own_key_host.h;
// docs/v37/Z-ANAHTAR.md): AndroidKeyStore and HttpsURLConnection through OwnKey.java / OwnKeyCall.java (OctoblastActivity.ownKey). Bytes go over JNI,
// not strings: a name can hold characters that JNI's own UTF-8 writes differently. One request at a time.
#include <SDL.h>
#include <jni.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

#include "host/desktop/own_key_host.h"

namespace {

using Reply = blt2::app::OwnKeyReply;

// false: no answer yet (or none at all)
bool java(const char* verb, const std::string& a, const std::string& b, std::string* out) {
  JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());   // (attaches the worker's thread)
  jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
  if (env == nullptr || activity == nullptr) return false;
  bool got = false;
  jclass cls = env->GetObjectClass(activity);
  jmethodID mid = env->GetMethodID(cls, "ownKey", "(Ljava/lang/String;[B[B)[B");
  if (mid != nullptr) {
    const auto bytes = [&](const std::string& s) {
      jbyteArray j = env->NewByteArray(jsize(s.size()));
      if (j != nullptr) env->SetByteArrayRegion(j, 0, jsize(s.size()), reinterpret_cast<const jbyte*>(s.data()));
      return j;
    };
    jstring jv = env->NewStringUTF(verb);
    jbyteArray ja = bytes(a), jb = bytes(b);
    jbyteArray r = ja != nullptr && jb != nullptr ? static_cast<jbyteArray>(env->CallObjectMethod(activity, mid, jv, ja, jb)) : nullptr;
    if (!env->ExceptionCheck() && r != nullptr) {
      out->resize(size_t(env->GetArrayLength(r)));
      if (!out->empty()) env->GetByteArrayRegion(r, 0, jsize(out->size()), reinterpret_cast<jbyte*>(&(*out)[0]));
      got = true;
    }
    if (r != nullptr) env->DeleteLocalRef(r);
    if (jb != nullptr) env->DeleteLocalRef(jb);
    if (ja != nullptr) env->DeleteLocalRef(ja);
    env->DeleteLocalRef(jv);
  }
  if (env->ExceptionCheck()) env->ExceptionClear();   // its text is not printed
  env->DeleteLocalRef(cls);
  env->DeleteLocalRef(activity);
  return got;
}

class AndroidOwnKey final : public blt2::app::OwnKeyHost {
 public:
  Kept load(const std::string& scope, std::string* key) override {
    std::string r;
    if (!java("load", scope, {}, &r)) return Kept::Error;
    if (r.compare(0, 4, "here") == 0) {
      key->assign(r, 4, std::string::npos);
      std::fill(r.begin(), r.end(), '\0');
      return Kept::Here;
    }
    return r == "none" ? Kept::None : r == "locked" ? Kept::Locked : Kept::Error;
  }
  bool save(const std::string& scope, const std::string& key) override {
    std::string r;
    return java("save", scope, key, &r) && r == "ok";
  }
  bool erase(const std::string& scope) override {
    std::string r;
    return java("erase", scope, {}, &r) && r == "ok";
  }
  std::string clipboard() override { return blt2::host::own_key_clipboard(); }
  std::string istem() override { return blt2::host::own_key_istem(); }

  Reply call(const blt2::app::OwnKeyAsk& ask, const std::string& key, const std::atomic<bool>& cancel) override {
    std::lock_guard<std::mutex> g(one_);
    Reply r;
    const std::string api = blt2::host::own_key_api();
    std::string s;
    if (api.empty() || cancel.load() || !java("start", ask.method + "\n" + api + ask.path + "\n" + std::to_string(int(ask.timeout_s * 1000)) + "\n" + key, ask.body, &s) || s != "ok") return r;
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(ask.timeout_s);
    bool cut = false, late = false;
    while (!java("poll", {}, {}, &s)) {
      if (std::chrono::steady_clock::now() > until + std::chrono::seconds(10)) return r.kind = Reply::Kind::Lost, r;   // (never: cancel() answers at once)
      if (!cut && !late && (cancel.load() || std::chrono::steady_clock::now() > until)) {
        (cancel.load() ? cut : late) = true;
        std::string x;
        java("cancel", {}, {}, &x);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    // "kind\nstatus\nretry-after\nx-should-retry\n<body>"
    std::string part[4];
    size_t at = 0;
    for (std::string& p : part) {
      const size_t e = s.find('\n', at);
      if (e == std::string::npos) return r.kind = Reply::Kind::Lost, r;
      p = s.substr(at, e - at);
      at = e + 1;
    }
    r.kind = late || part[0] == "lost" ? Reply::Kind::Lost : part[0] == "http" ? Reply::Kind::Http : part[0] == "cert" ? Reply::Kind::Cert : part[0] == "cancelled" ? Reply::Kind::Cancelled : Reply::Kind::Unsent;
    if (r.kind != Reply::Kind::Http) return r;
    r.status = std::atoi(part[1].c_str());
    r.retry_after = part[2];
    r.should_retry = part[3];
    r.body = s.substr(at);
    return r;
  }

 private:
  std::mutex one_;
};

}  // namespace

void blt2_android_install_own_key() { blt2::host::own_key_give(std::make_shared<AndroidOwnKey>()); }
