// android/src/android_lifecycle.cpp -- AND-11: the app in the background (docs/v35/AND-11.md).
//
// OctoblastActivity calls nativeAppBackground(true) from onStop and (false) from onStart: the moments SDL itself pauses and resumes
// its native side on API 24+ (SDLActivity pauses on onStop when the system has multi-window). android_main.cpp turns SDL's blocking
// pause off (SDL_HINT_ANDROID_BLOCK_ON_PAUSE 0), so the app's loop keeps running while the system lets it: nothing is drawn (the
// window is minimised: the host skips the present and the draw), the sound device is given back (Q-ARKAPLAN), and the UI's background policy
// (app20/ui/bg_policy.h) decides what a room does (K1, ruling 148). Here, on the activity's thread:
//   * background: the flag for the UI (ui/app_lifecycle.h); the pending save goes to the file at once (blt2_save_flush_sync: the
//     system may end a hidden app's process without a word); the session marker (<files>/blt2-session.marker, written by the app at
//     a session start and removed at its end) is moved aside, so a process the system ends in the background does not show "Oyun
//     beklenmedik şekilde kapandı" at the next start;
//   * back: the marker comes back if a session is still on screen (ui_session_shown), else the moved copy is deleted.
#include <android/log.h>
#include <jni.h>

#include <cstdio>
#include <string>
#include <sys/stat.h>

#include "android_audio_out.h"   // [3.7 Q-ARKAPLAN] the sound device is given back in the background
#include "android_voice.h"   // AND-10: the microphone is released in the background
#include "session/save_file.h"
#include "ui/app_lifecycle.h"

namespace {

bool exists(const std::string& p) {
  struct stat sb {};
  return stat(p.c_str(), &sb) == 0;
}

std::string jstr(JNIEnv* env, jstring s) {
  if (s == nullptr) return std::string();
  const char* c = env->GetStringUTFChars(s, nullptr);
  std::string out = c != nullptr ? c : "";
  if (c != nullptr) env->ReleaseStringUTFChars(s, c);
  return out;
}

}  // namespace

extern "C" JNIEXPORT void JNICALL Java_com_octoblast_app_OctoblastActivity_nativeAppBackground(JNIEnv* env, jclass, jboolean bg,
                                                                                               jstring files_dir) {
  const std::string files = jstr(env, files_dir);
  const std::string marker = files.empty() ? std::string() : files + "/blt2-session.marker";
  const std::string aside = marker.empty() ? std::string() : marker + ".bg";
  if (bg) {
    blt2::ui::ui_app_background_seq().fetch_add(1);
    blt2::ui::ui_app_background().store(1);
    octo_audio_out_set_hidden(true);
    octo_voice_set_background(true);   // AND-10: the microphone stream is closed (the OS indicator goes off); the wish stays
    const bool saved = blt2_save_flush_sync();
    bool moved = false;
    if (!marker.empty() && exists(marker)) moved = std::rename(marker.c_str(), aside.c_str()) == 0;
    __android_log_print(ANDROID_LOG_INFO, "octoblast", "[android] lifecycle: background (save %s, session marker %s)",
                        saved ? "in the file" : "write failed, retried later", moved ? "moved aside" : "none");
  } else {
    blt2::ui::ui_app_background().store(0);
    octo_audio_out_set_hidden(false);
    octo_voice_set_background(false);   // AND-10: it opens again when the voice host still wants it
    const char* what = "none";
    if (!aside.empty() && exists(aside)) {
      if (blt2::ui::ui_session_shown().load() && !exists(marker)) {
        what = std::rename(aside.c_str(), marker.c_str()) == 0 ? "restored (a session is on screen)" : "restore failed";
      } else {
        what = std::remove(aside.c_str()) == 0 ? "dropped (no session on screen)" : "drop failed";
      }
    }
    __android_log_print(ANDROID_LOG_INFO, "octoblast", "[android] lifecycle: on screen again (session marker %s)", what);
  }
}
