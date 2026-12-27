// android/src/android_file_dialog.cpp -- AND-7: Kurulum's "Dosya seç" on Android.
//
// app20/host/desktop/file_dialog.h is the desktop host's one dialog seam (macOS NSOpenPanel, Windows, Linux zenity; its .cpp
// answers "no dialog" on every other system, Android included). This file defines the same two functions for Android; it
// sits in libmain.so's own sources, so the linker takes these definitions and never pulls file_dialog.cpp's object out of
// the blt2_host_desktop archive (it defines nothing else). No app20 file is edited: the room identity inputs are untouched
// (a later identity batch may move this into file_dialog.cpp under __ANDROID__).
//
// How it works. pick_open_file() does not block: it asks the activity (Java, OctoblastActivity.pickSetupFiles) to open the
// system's document picker (ACTION_OPEN_DOCUMENT, several files, Storage Access Framework: no storage permission), and returns
// "nothing chosen" at once. The Java side copies what the player picked into <files>/setup/ and calls
// nativeSetupFilesPicked() with the copies' paths; each becomes an SDL_DROPFILE event, which the host loop already turns into
// AppMachine::on_files({path}, -1): the Kurulum sorts it by content and checks it with the shared app/setup.cpp (the same
// verdicts and cards as for a drop or a pick on the desktop). Not blocking keeps SDL's pause / resume around the picker
// (another activity comes to the front) untouched.
#include <SDL.h>
#include <android/log.h>
#include <jni.h>

#include <optional>
#include <string>

#include "host/desktop/file_dialog.h"

namespace blt2::host {

bool file_dialog_available() { return true; }

std::optional<std::string> pick_open_file(const std::string& title, SDL_Window* /*parent*/) {
  JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
  jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
  if (env == nullptr || activity == nullptr) return std::nullopt;
  jclass cls = env->GetObjectClass(activity);
  jmethodID mid = cls != nullptr ? env->GetMethodID(cls, "pickSetupFiles", "(Ljava/lang/String;)Z") : nullptr;
  if (mid == nullptr) {
    env->ExceptionClear();
    __android_log_write(ANDROID_LOG_ERROR, "octoblast", "setup: OctoblastActivity.pickSetupFiles not found");
  } else {
    jstring jt = env->NewStringUTF(title.c_str());
    env->CallBooleanMethod(activity, mid, jt);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      __android_log_write(ANDROID_LOG_ERROR, "octoblast", "setup: pickSetupFiles threw");
    }
    env->DeleteLocalRef(jt);
  }
  if (cls != nullptr) env->DeleteLocalRef(cls);
  env->DeleteLocalRef(activity);
  return std::nullopt;   // the answer comes later, as dropped files
}

}  // namespace blt2::host

// OctoblastActivity.nativeSetupFilesPicked(String[] paths): called on a Java worker thread when the copies are ready.
extern "C" JNIEXPORT void JNICALL Java_com_octoblast_app_OctoblastActivity_nativeSetupFilesPicked(JNIEnv* env, jclass, jobjectArray paths) {
  if (paths == nullptr) return;
  const jsize n = env->GetArrayLength(paths);
  for (jsize i = 0; i < n; ++i) {
    jstring js = static_cast<jstring>(env->GetObjectArrayElement(paths, i));
    if (js == nullptr) continue;
    const char* c = env->GetStringUTFChars(js, nullptr);
    if (c != nullptr) {
      SDL_Event e;
      SDL_zero(e);
      e.type = SDL_DROPFILE;
      e.drop.file = SDL_strdup(c);   // the host loop SDL_free()s it
      if (e.drop.file == nullptr || SDL_PushEvent(&e) < 0) {
        __android_log_write(ANDROID_LOG_ERROR, "octoblast", "setup: could not queue a picked file");
        SDL_free(e.drop.file);
      }
      env->ReleaseStringUTFChars(js, c);
    }
    env->DeleteLocalRef(js);
  }
}
