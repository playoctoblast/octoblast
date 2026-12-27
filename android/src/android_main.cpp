// android/src/android_main.cpp -- AND-2 skeleton entry, AND-3: SDL_main of the real Android app.
//
// SDLActivity (Java) starts libmain.so's SDL_main on its own thread. This entry
//   1. sends the app's stdout / stderr (the desktop host's and the session's log lines) to logcat (tag "octoblast") and to
//      <files>/octoblast.log (the last start only, capped), because on Android both streams go nowhere;
//   2. copies the UI assets from the APK (fonts, background; list in assets/octoblast_assets.txt, written by the Gradle
//      task prepareOctoAssets / build_nogradle.sh from app20/assets) into the app's private storage, because ui::init
//      reads real files;
//   3. TEST channel only: reads <files>/octoblast_test_env.txt (KEY=VALUE lines; written by the test tools through
//      `adb shell run-as`) into the environment, so the desktop host's automation (BLT2_APP_DEBUG_PORT, BLT2_AUTO_*,
//      BLT2_REPLAY_DIGEST, ...) works on the phone as on the desktop. The live channel never reads it;
//   4. sets the phone's SDL hints (landscape; the back button is the app's: ruling s51, host_loop.cpp maps it to Tab / Esc)
//      and runs the desktop host's main (app20/host/desktop/main_desktop.cpp, built as blt2_desktop_main) with --assets.
#include <SDL.h>

#include "android_audio_out.h"   // [3.7 Q-ARKAPLAN] octo_audio_out_start
#include "ui/text_input_gate.h"   // AND-KB: the soft keyboard follows the edited field
#include "ui/ui_input.h"   // MUI-1: ui_mobile_state (the display density)
#include <android/log.h>
#include <jni.h>

#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "app/app_api.h"
#include "session/session_api.h"   // [AND-ID] the TEST channel logs the room identity probe

extern char** environ;
int blt2_desktop_main(int argc, char** argv);
void blt2_android_install_gallery();      // android_gallery.cpp: [3.7 P-GALERI]
void blt2_android_install_own_key();      // android_own_key.cpp: [3.7 Z-ANAHTAR]
void blt2_android_install_share_hook();   // android_share.cpp: EVT-2, the calendar file hand-off

namespace {

constexpr long kLogFileCap = 32L * 1024 * 1024;   // the file copy of the log stops here (logcat keeps going)

// ---- 1. stdout / stderr -> logcat + file ---------------------------------------------------------------------------------
int g_log_pipe[2] = {-1, -1};
FILE* g_log_file = nullptr;
std::atomic<long> g_log_bytes{0};

void* log_pump(void*) {
  char buf[2048];
  std::string line;
  for (;;) {
    const ssize_t n = read(g_log_pipe[0], buf, sizeof buf);
    if (n <= 0) break;
    if (g_log_file != nullptr && g_log_bytes.load() < kLogFileCap) {
      std::fwrite(buf, 1, size_t(n), g_log_file);
      std::fflush(g_log_file);
      g_log_bytes += long(n);
    }
    for (ssize_t i = 0; i < n; ++i) {
      if (buf[i] == '\n') {
        __android_log_write(ANDROID_LOG_INFO, "octoblast", line.c_str());
        line.clear();
      } else if (line.size() < 4000) {
        line += buf[i];
      }
    }
  }
  return nullptr;
}

void redirect_logs(const std::string& files) {
  if (!files.empty()) {
    // [3.6 H-GUNLUK-YUKLE A-039] the previous start's log is kept as octoblast.prev.log (one generation): the file is opened "w" at every
    // start, so a crash's log was gone as soon as the app was opened again, and the log upload could send nothing of it
    std::rename((files + "/octoblast.log").c_str(), (files + "/octoblast.prev.log").c_str());
    g_log_file = std::fopen((files + "/octoblast.log").c_str(), "w");
  }
  if (pipe(g_log_pipe) != 0) return;
  setvbuf(stdout, nullptr, _IOLBF, 0);
  setvbuf(stderr, nullptr, _IOLBF, 0);
  dup2(g_log_pipe[1], 1);
  dup2(g_log_pipe[1], 2);
  pthread_t t;
  if (pthread_create(&t, nullptr, log_pump, nullptr) == 0) pthread_detach(t);
}

// ---- 2. assets ------------------------------------------------------------------------------------------------------------------
bool read_rw_all(const char* name, std::vector<char>& out) {
  SDL_RWops* rw = SDL_RWFromFile(name, "rb");   // relative names are read from the APK's assets on Android
  if (rw == nullptr) return false;
  const Sint64 n = SDL_RWsize(rw);
  out.clear();
  if (n > 0) {
    out.resize(size_t(n));
    if (SDL_RWread(rw, out.data(), 1, size_t(n)) != size_t(n)) {
      SDL_RWclose(rw);
      return false;
    }
  }
  SDL_RWclose(rw);
  return true;
}

void make_dirs(const std::string& path) {   // mkdir -p
  for (size_t i = 1; i < path.size(); ++i)
    if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0771);
  mkdir(path.c_str(), 0771);
}

bool write_file(const std::string& path, const std::vector<char>& data) {
  const std::string tmp = path + ".part";
  FILE* f = std::fopen(tmp.c_str(), "wb");
  if (f == nullptr) return false;
  const bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
  if (std::fclose(f) != 0 || !ok) return false;
  return std::rename(tmp.c_str(), path.c_str()) == 0;   // a start killed half-way never leaves a short font behind
}

// returns the directory the UI loads its assets from ("" when the extraction failed)
std::string extract_assets(const std::string& files) {
  if (files.empty()) return std::string();
  const std::string root = files + "/assets";
  std::vector<char> list;
  if (!read_rw_all("octoblast_assets.txt", list)) {
    std::fprintf(stderr, "[android] octoblast_assets.txt missing in the APK\n");
    return std::string();
  }
  const std::string txt(list.begin(), list.end());
  size_t pos = 0;
  int copied = 0;
  while (pos < txt.size()) {
    size_t e = txt.find('\n', pos);
    if (e == std::string::npos) e = txt.size();
    std::string rel = txt.substr(pos, e - pos);
    pos = e + 1;
    while (!rel.empty() && (rel.back() == '\r' || rel.back() == ' ')) rel.pop_back();
    if (rel.empty()) continue;
    std::vector<char> data;
    if (!read_rw_all(rel.c_str(), data)) {
      std::fprintf(stderr, "[android] asset %s missing in the APK\n", rel.c_str());
      continue;
    }
    // the list names the files as the APK stores them ("assets/fonts/x.ttf"); the UI wants <root>/fonts/x.ttf
    const std::string dst = root + "/" + (rel.rfind("assets/", 0) == 0 ? rel.substr(7) : rel);
    make_dirs(dst.substr(0, dst.rfind('/')));
    if (!write_file(dst, data)) {
      std::fprintf(stderr, "[android] cannot write %s\n", dst.c_str());
      return std::string();
    }
    ++copied;
  }
  std::fprintf(stderr, "[android] %d assets copied to %s\n", copied, root.c_str());
  return root;
}

// ---- 3. the TEST channel's test environment ----------------------------------------------------------------------------------------
void read_test_env(const std::string& files) {
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
  (void)files;
  // AND-12: the live app has no automation at all. Nothing can put a variable into an app's environment from outside (an
  // `am start -e` only makes Intent extras, and the Java side takes them for the TEST app alone), but the names that open
  // the automation port, the test hooks and the runner's logs are cleared here anyway: whatever a launcher, a zygote
  // property or a debugger left in the process, the live app runs on its own settings.
  int cleared = 0;
  std::vector<std::string> names;
  for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
    const std::string kv = *e;
    if (kv.rfind("BLT2_", 0) == 0 || kv.rfind("NDS_", 0) == 0) names.push_back(kv.substr(0, kv.find('=')));
  }
  for (const std::string& n : names) {
    unsetenv(n.c_str());
    ++cleared;
  }
  std::fprintf(stderr, "[android] live channel: no automation, no test environment (%d BLT2_/NDS_ variables cleared)\n", cleared);
#else
  if (files.empty()) return;
  FILE* f = std::fopen((files + "/octoblast_test_env.txt").c_str(), "r");
  if (f == nullptr) return;
  char buf[4096];
  int n = 0;
  while (std::fgets(buf, sizeof buf, f) != nullptr) {
    std::string l = buf;
    while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
    if (l.empty() || l[0] == '#') continue;
    const size_t eq = l.find('=');
    if (eq == std::string::npos || eq == 0) continue;
    const std::string k = l.substr(0, eq);
    if (k.rfind("BLT2_", 0) != 0 && k.rfind("NDS_", 0) != 0 && k.rfind("SDL_", 0) != 0) continue;   // ours and SDL's only
    setenv(k.c_str(), l.substr(eq + 1).c_str(), 1);
    std::fprintf(stderr, "[android] test env %s\n", k.c_str());
    ++n;
  }
  std::fclose(f);
  std::fprintf(stderr, "[android] %d test environment entries\n", n);
#endif
}

}  // namespace

int main(int, char**) {
  const char* base = SDL_AndroidGetInternalStoragePath();
  const std::string files = base != nullptr ? base : "";
  redirect_logs(files);
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
  const char* channel = "live";
#else
  const char* channel = "test";
#endif
  std::fprintf(stderr, "[android] octoblast: channel %s, lobby port %d (live line %d), files %s, API %d\n", channel,
               blt2::app::kDefaultLobbyPort, blt2::app::kLiveLobbyPort, files.c_str(), SDL_GetAndroidSDKVersion());
#ifdef OCTO_ROOM_CLASS_NOTE
  std::fprintf(stderr, "[android] room class (AND-ID): %s\n", OCTO_ROOM_CLASS_NOTE);   // android/android_room_class.cmake
#endif
  read_test_env(files);
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
  {   // [AND-ID] the room identity this build presents (the probe main_desktop.cpp makes at start), in full, for
      // check_room_identity.sh --apk-log: FreeBIOS + generated firmware ([E-FREEBIOS] the only class). TEST channel only.
    auto log_probe = [](const char* what, bool ok, const blt2::session::IdentityProbe& p, const std::string& e) {
      if (!ok) {
        std::fprintf(stderr, "[android] room identity probe (%s) failed: %s\n", what, e.c_str());
        return;
      }
      std::string t = p.text;
      while (!t.empty() && t.back() == '\n') t.pop_back();
      for (char& ch : t) if (ch == '\n') ch = ' ';
      std::fprintf(stderr, "[blt2] identity v3 %s (room probe %s, static %s, room engine %s): %s\n", p.id.c_str(), what,
                   p.static_id.c_str(), p.room_jit ? "JIT" : "interpreter", t.c_str());
    };
    blt2::session::IdentityProbe p;
    std::string e;
    log_probe("FreeBIOS + generated firmware", blt2::session::probe_identity(&p, &e), p, e);
  }
  {   // AND-12: one line the test tools read: where the automation ports are (set by `am start -e` or the test env file)
    const char* ap = getenv("BLT2_APP_DEBUG_PORT");
    const char* rp = getenv("BLT2_RUNNER_DEBUG_PORT");
    std::fprintf(stderr, "[android] automation: app port %s, runner port %s (TEST channel)\n", ap != nullptr ? ap : "off",
                 rp != nullptr ? rp : "off");
  }
#endif
  // the UI is designed for a landscape window (the portrait layouts are MUI-1); the window is resizable, so SDL would
  // otherwise follow the phone's orientation
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "Portrait LandscapeLeft LandscapeRight");   // MUI-1: portrait too (the manifest: fullUser; configChanges keep the activity alive on rotation)
  {   // MUI-1: SDL reports the window in pixels (ratio 1); the UI needs dp, so hand it the display density
    float density = 0, xdpi = 0, ydpi = 0;
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    jobject act = static_cast<jobject>(SDL_AndroidGetActivity());
    if (env != nullptr && act != nullptr) {   // Resources.getDisplayMetrics().density (dp = px / density)
      jclass ac = env->GetObjectClass(act);
      jmethodID gr = env->GetMethodID(ac, "getResources", "()Landroid/content/res/Resources;");
      jobject res = gr != nullptr ? env->CallObjectMethod(act, gr) : nullptr;
      if (res != nullptr) {
        jclass rc = env->GetObjectClass(res);
        jmethodID gdm = env->GetMethodID(rc, "getDisplayMetrics", "()Landroid/util/DisplayMetrics;");
        jobject dm = gdm != nullptr ? env->CallObjectMethod(res, gdm) : nullptr;
        if (dm != nullptr) {
          jclass dc = env->GetObjectClass(dm);
          jfieldID fid = env->GetFieldID(dc, "density", "F");
          if (fid != nullptr) density = env->GetFloatField(dm, fid);
          // [3.7 Q-CUBUK] the panel's real pixels per inch (density is a rounded, user-adjustable figure)
          const jfieldID fx = env->GetFieldID(dc, "xdpi", "F"), fy = env->GetFieldID(dc, "ydpi", "F");
          if (fx != nullptr && fy != nullptr) xdpi = env->GetFloatField(dm, fx), ydpi = env->GetFloatField(dm, fy);
        }
      }
      if (env->ExceptionCheck()) env->ExceptionClear();
    }
    if (density <= 0) {
      float ddpi = 0, hdpi = 0, vdpi = 0;
      if (SDL_GetDisplayDPI(0, &ddpi, &hdpi, &vdpi) == 0 && ddpi > 0) density = ddpi / 160.0f;
    }
    __android_log_print(ANDROID_LOG_INFO, "octoblast", "[android] display density %.3f, %.0f x %.0f pixels per inch", double(density), double(xdpi), double(ydpi));
    blt2::ui_mobile_state().density = density;
    // [3.7 Q-CUBUK] dp per millimetre for the touch controller; the two axes must agree, and ui_pt_per_mm() refuses nonsense (then 160 dp an inch)
    if (density > 0 && xdpi > 0 && ydpi > 0 && std::fabs(xdpi / ydpi - 1.0f) < 0.15f)
      blt2::ui_mobile_state().pt_per_mm = 0.5f * (xdpi + ydpi) / density / 25.4f;
  }
  // ruling s51: the back button never closes the app; SDL sends it as SDL_SCANCODE_AC_BACK (host_loop.cpp: Tab / Esc)
  SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
  // AND-11: the app's loop keeps running in the background while the system lets it (SDL's default blocks it in the event pump): the
  // lobby keeps this seat, the UI's background policy (app20/ui/bg_policy.h) leaves a match after its grace (K1) and closes a room
  // this phone hosts (ruling 148), and nothing is drawn (the window is minimised). SDL keeps the GL context across the pause; the sound
  // device is the app's own business (Q-ARKAPLAN: given back while hidden, never paused by SDL behind the shared output's back).
  SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");
  octo_audio_out_start();
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
  {   // AND-11, TEST channel only (octoblast_test_env.txt): BLT2_ANDROID_BG_BLOCK=1 is SDL's old blocking pause
    const char* bl = getenv("BLT2_ANDROID_BG_BLOCK");
    if (bl != nullptr && *bl == '1') SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "1");
    std::fprintf(stderr, "[android] background: SDL pause %s (TEST knob), the sound device is given back\n",
                 bl != nullptr && *bl == '1' ? "blocks the loop" : "keeps the loop running");
  }
#endif
  // a finger is a finger: no synthetic mouse from touches is lost, no touch from the mouse
  SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
  {   // AND-KB: the UI starts the soft keyboard when a text field opens and stops it when it closes (ui/text_input_gate.h); the stock
      // ImGui backend start (every position change, every call shows the keyboard again) is removed
    blt2::ui::TextInputSink sink;
    sink.start = [](int x, int y, int w, int h) {
      SDL_Rect r{x, y, w, h};
      SDL_SetTextInputRect(&r);
      SDL_StartTextInput();
      std::fprintf(stderr, "[android] text input start (field %d,%d %dx%d)\n", x, y, w, h);
    };
    sink.stop = []() {
      SDL_StopTextInput();
      std::fprintf(stderr, "[android] text input stop\n");
    };
    sink.rect = [](int x, int y, int w, int h) {
      SDL_Rect r{x, y, w, h};
      SDL_SetTextInputRect(&r);
    };
    blt2::ui::set_text_input_sink(std::move(sink));
  }
  const std::string assets = extract_assets(files);
  std::vector<std::string> args = {"octoblast"};
  if (!assets.empty()) {
    args.push_back("--assets");
    args.push_back(assets);
  }
  std::vector<char*> argv;
  for (std::string& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);
  blt2_android_install_gallery();      // [3.7 P-GALERI] finished videos: the gallery
  blt2_android_install_own_key();      // [3.7 Z-ANAHTAR] the player's own Claude key: AndroidKeyStore, HttpsURLConnection
  blt2_android_install_share_hook();   // EVT-2: "Takvime ekle" hands the .ics file to the system calendar
  const int rc = blt2_desktop_main(int(args.size()), argv.data());
  std::fprintf(stderr, "[android] main returned %d\n", rc);
  return rc;
}
