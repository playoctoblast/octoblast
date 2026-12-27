// android/src/android_share.cpp -- EVT-2 (docs/v35/EVT-2.md): "Takvime ekle" on Android hands the event's .ics file to the system's
// calendar. The app (app/app_state.cpp) writes <files>/events/octoblast-<8 hex>.ics and asks PlatformServices::share_file; the
// desktop host's DesktopPlatform forwards it to the hook installed here, which calls OctoblastActivity.shareCalendarFile (Java:
// ACTION_VIEW over CalendarProvider's content:// URI, the share chooser when no app views calendar files). Nothing blocks: the Java side
// queues the intent on the UI thread and the answer is only "the intent was queued"; false (the app then copies the link) means the
// path was not one of ours or the call could not be made.
// [3.7 P-KLIP] the replay player's clip: "video/mp4" goes to OctoblastActivity.shareClipFile instead: `path` is its address in
// the gallery ([3.7 P-GALERI] content://media/..., android_gallery.cpp), ACTION_SEND, the system's share chooser: WhatsApp and the rest.
#include <SDL.h>
#include <android/log.h>
#include <jni.h>

#include <string>

#include "host/desktop/platform_desktop.h"

void blt2_android_install_share_hook() {
  blt2::host::DesktopPlatform::set_share_file_hook([](const std::string& path, const std::string& mime) -> bool {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject activity = static_cast<jobject>(SDL_AndroidGetActivity());
    if (env == nullptr || activity == nullptr) return false;
    bool ok = false;
    const bool clip = mime == "video/mp4";   // [3.7 P-KLIP]
    const char* what = clip ? "clip" : "calendar";
    jclass cls = env->GetObjectClass(activity);
    jmethodID mid = cls != nullptr ? env->GetMethodID(cls, clip ? "shareClipFile" : "shareCalendarFile", "(Ljava/lang/String;Ljava/lang/String;)Z")
                                   : nullptr;
    if (mid == nullptr) {
      env->ExceptionClear();
      __android_log_print(ANDROID_LOG_ERROR, "octoblast", "%s: OctoblastActivity's share method not found", what);
    } else {
      jstring jp = env->NewStringUTF(path.c_str());
      jstring jm = env->NewStringUTF(mime.c_str());
      ok = env->CallBooleanMethod(activity, mid, jp, jm) == JNI_TRUE;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        ok = false;
        __android_log_print(ANDROID_LOG_ERROR, "octoblast", "%s: the share method threw", what);
      }
      env->DeleteLocalRef(jp);
      env->DeleteLocalRef(jm);
    }
    if (cls != nullptr) env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    __android_log_print(ANDROID_LOG_INFO, "octoblast", "[android] %s file hand-off: %s", what, ok ? "queued" : "refused");
    return ok;
  });
}
