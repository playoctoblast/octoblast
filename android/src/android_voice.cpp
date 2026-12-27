// android/src/android_voice.cpp -- AND-10: the phone's microphone under the UNCHANGED shared voice host (docs/v35/AND-10.md).
//
// app20/host/desktop/voice_host.cpp (the desktop host the Android app already compiles) opens the capture device with
// SDL_OpenAudioDevice(name, 1, ...), closes it with SDL_CloseAudioDevice and plays voice into the game's own audio callback
// (session::set_voice_mix) or its own SDL output. This file is the Android device layer under it, as ps4/src/ps4_voice_dev.cpp is
// for the PS4, but as a LINK-TIME INTERPOSER (the link options of `main` wrap three SDL functions, see android/CMakeLists.txt):
//   SDL_OpenAudioDevice(..., iscapture = 1)  -> MicSession::request_open  (permission, background, retries) over an AAudio input stream
//   SDL_CloseAudioDevice(fake id)            -> MicSession::request_close
//   SDL_PauseAudioDevice(fake id, x)         -> accepted (the stream already runs)
//   SDL_GetNumAudioDevices(capture)          -> 0: the board lists only "Sistemin varsayılanı" (the route is the system's: a plugged
//                                               headset, Bluetooth, the speaker's microphone; a list entry could not change it)
// [AND-SES-1] Every PLAYBACK device goes to android_audio_out.cpp: one real SDL output for the whole app, every playback open a client
// mixed into it (SDL on Android opens one output at a time; docs/v35/AND-SES-1.md). Everything else goes to SDL unchanged. Not one line of app20/host/, app/ or
// session/ changed: the desktop room identity is untouched, and the voice host, the engine, the echo canceller, the talker limit,
// mutes, volumes and the indicators are the desktop's own.
//
// Audio: the phone stays in AudioManager MODE_NORMAL the whole time (no communication mode, no audio focus request): the game's SDL
// output and the received voices (mixed into it by the shared host) are not ducked or switched to a call stream. The capture is one
// AAudio input stream (shared, low latency, 48 kHz mono 16 bit). Input preset: generic by default, so the shared speexdsp echo
// canceller (which taps the exact mix this device plays) is the only canceller; the phone's own one is a knob on the TEST channel
// (BLT2_ANDROID_VOICE_PRESET=comm, with Ayarlar "Yankıyı engelle" off to hear it alone). The route (speaker / wired / Bluetooth) is the
// system's: the microphone follows a plugged headset by itself; a Bluetooth headset plays the voice and the game over A2DP and the
// phone's own microphone talks (using the headset's microphone needs the call route, which would degrade the game's sound).
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <jni.h>
#include <SDL.h>

#include <dlfcn.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "android_audio_out.h"   // AND-SES-1: every PLAYBACK device on the one shared output
#include "android_voice.h"
#include "ui/voice_perm.h"
#include "voice/engine.h"   // [3.5 AND-SES-2] the receive line's sink
#include "voice_mic_session.h"

extern "C" {
SDL_AudioDeviceID __real_SDL_OpenAudioDevice(const char* device, int iscapture, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained,
                                             int allowed_changes);
void __real_SDL_CloseAudioDevice(SDL_AudioDeviceID dev);
void __real_SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int pause_on);
int __real_SDL_GetNumAudioDevices(int iscapture);
}

namespace {

using namespace octo_voice;

constexpr SDL_AudioDeviceID kFakeCaptureId = 0x7A10;   // SDL's own ids are small numbers (2, 3, ...)
const char* const kTag = "octoblast";

// [3.5 AND-SES-2] the voice engine's receive line every 10 s while a voice link exists (voice/engine.h Engine::rx_line), into the
// app's own log (stderr: octoblast.log and logcat, next to the shared output's line): the next device session shows where a
// received voice stops (not received, dropped, not decoded, not audible, muted, volume)
[[maybe_unused]] const bool g_rx_sink = [] {
  blt2::voice::Engine::set_log_sink([](const char* line) { std::fprintf(stderr, "%s\n", line); });
  return true;
}();

int64_t now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void logf(const char* fmt, ...) {
  char b[400];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  __android_log_print(ANDROID_LOG_INFO, kTag, "[android] voice: %s", b);
}

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
const char* knob(const char*) { return nullptr; }
#else
const char* knob(const char* name) { return std::getenv(name); }   // TEST channel: octoblast_test_env.txt
#endif

int preset_from_knob() {
  const char* v = knob("BLT2_ANDROID_VOICE_PRESET");
  if (v == nullptr) return 0;
  if (std::strcmp(v, "comm") == 0) return 1;
  if (std::strcmp(v, "recognition") == 0) return 2;
  if (std::strcmp(v, "unprocessed") == 0) return 3;
  return 0;
}

const char* preset_name(int p) {
  return p == 1 ? "voice-communication (phone echo canceller)" : p == 2 ? "voice-recognition" : p == 3 ? "unprocessed" : "generic";
}

// ---- JNI helpers: the calls come from the host's device worker or the activity thread; SDL attaches the thread for us -------------
struct JavaCall {
  JNIEnv* env = nullptr;
  jclass cls = nullptr;
  jobject act = nullptr;
  JavaCall() {
    env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    act = env != nullptr ? static_cast<jobject>(SDL_AndroidGetActivity()) : nullptr;
    cls = act != nullptr ? env->GetObjectClass(act) : nullptr;
  }
  ~JavaCall() {
    if (env == nullptr) return;
    if (cls != nullptr) env->DeleteLocalRef(cls);
    if (act != nullptr) env->DeleteLocalRef(act);
  }
  bool ok() const { return cls != nullptr; }
  int call_int(const char* name) {
    jmethodID m = ok() ? env->GetStaticMethodID(cls, name, "()I") : nullptr;
    if (m == nullptr) {
      env->ExceptionClear();
      return -1;
    }
    const int r = env->CallStaticIntMethod(cls, m);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return r;
  }
  void call_void(const char* name) {
    jmethodID m = ok() ? env->GetStaticMethodID(cls, name, "()V") : nullptr;
    if (m == nullptr) {
      env->ExceptionClear();
      return;
    }
    env->CallStaticVoidMethod(cls, m);
    if (env->ExceptionCheck()) env->ExceptionClear();
  }
  std::string call_string(const char* name) {
    jmethodID m = ok() ? env->GetStaticMethodID(cls, name, "()Ljava/lang/String;") : nullptr;
    if (m == nullptr) {
      env->ExceptionClear();
      return std::string();
    }
    jstring s = static_cast<jstring>(env->CallStaticObjectMethod(cls, m));
    if (env->ExceptionCheck()) env->ExceptionClear();
    std::string out;
    if (s != nullptr) {
      const char* c = env->GetStringUTFChars(s, nullptr);
      if (c != nullptr) out = c;
      if (c != nullptr) env->ReleaseStringUTFChars(s, c);
      env->DeleteLocalRef(s);
    }
    return out;
  }
};

class JavaPlatform : public MicPlatform {
 public:
  AskState ask_state() override {
    JavaCall j;
    switch (j.call_int("voiceAskState")) {
      case 0: return AskState::Granted;
      case 1: return AskState::NotAsked;
      case 2: return AskState::DeniedCanAsk;
      case 3: return AskState::DeniedForever;
      default: return AskState::NotAsked;   // the Java side is not reachable: never claim a permission
    }
  }
  void request_permission() override {
    JavaCall j;
    j.call_void("voiceRequestPermission");
  }
  void open_settings() override {
    JavaCall j;
    j.call_void("voiceOpenSettings");
  }
  void set_card(Card c) override { blt2::ui::ui_voice_perm_card().store(int(c)); }
  void log(const std::string& line) override { logf("%s", line.c_str()); }
  std::string audio_state() {
    JavaCall j;
    return j.call_string("voiceAudioState");
  }
};

// ---- the AAudio input stream ---------------------------------------------------------------------------------------------------
class AAudioPort : public MicPort {
 public:
  explicit AAudioPort(JavaPlatform& plat) : plat_(plat) {}
  std::atomic<void (*)(PortError)> on_error{nullptr};

  OpenStatus open(const MicParams& p, FrameFn fn, void* user) override {
    fn_ = fn;
    user_ = user;
    channels_ = p.channels;
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return OpenStatus::Failed;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSampleRate(b, p.rate);
    AAudioStreamBuilder_setChannelCount(b, p.channels);
    {   // the input preset exists from API 28 (minSdk is 26): taken by name at run time. Values: GENERIC 1, VOICE_RECOGNITION 6, VOICE_COMMUNICATION 7, UNPROCESSED 9
      using SetPreset = void (*)(AAudioStreamBuilder*, int32_t);
      auto fn = reinterpret_cast<SetPreset>(dlsym(RTLD_DEFAULT, "AAudioStreamBuilder_setInputPreset"));
      if (fn != nullptr) fn(b, p.preset == 1 ? 7 : p.preset == 2 ? 6 : p.preset == 3 ? 9 : 1);
    }
    AAudioStreamBuilder_setDataCallback(b, &AAudioPort::data_cb, this);
    AAudioStreamBuilder_setErrorCallback(b, &AAudioPort::error_cb, this);
    AAudioStream* s = nullptr;
    const aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK || s == nullptr) {
      logf("AAudio open failed: %s", AAudio_convertResultToText(r));
      if (plat_.ask_state() != AskState::Granted) return OpenStatus::Permission;
      return r == AAUDIO_ERROR_UNAVAILABLE || r == AAUDIO_ERROR_NO_FREE_HANDLES ? OpenStatus::Busy
             : r == AAUDIO_ERROR_NO_SERVICE ? OpenStatus::NoDevice : OpenStatus::Failed;
    }
    stream_ = s;
    const aaudio_result_t rs = AAudioStream_requestStart(s);
    if (rs != AAUDIO_OK) {
      logf("AAudio start failed: %s", AAudio_convertResultToText(rs));
      AAudioStream_close(s);
      stream_ = nullptr;
      return plat_.ask_state() != AskState::Granted ? OpenStatus::Permission : OpenStatus::Busy;
    }
    logf("AAudio input stream open: %d Hz, %d ch, %d frames per burst, device id %d, preset %s", AAudioStream_getSampleRate(s),
         AAudioStream_getChannelCount(s), AAudioStream_getFramesPerBurst(s), AAudioStream_getDeviceId(s), preset_name(p.preset));
    return OpenStatus::Ok;
  }

  void close() override {
    AAudioStream* s = stream_;
    stream_ = nullptr;
    if (s == nullptr) return;
    AAudioStream_requestStop(s);
    AAudioStream_close(s);   // waits for a running callback; never called from the callback threads
  }

 private:
  static aaudio_data_callback_result_t data_cb(AAudioStream*, void* self, void* data, int32_t frames) {
    auto* p = static_cast<AAudioPort*>(self);
    if (p->fn_ != nullptr && frames > 0) p->fn_(p->user_, static_cast<const int16_t*>(data), size_t(frames) * size_t(p->channels_));
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
  }
  static void error_cb(AAudioStream*, void* self, aaudio_result_t err) {
    auto* p = static_cast<AAudioPort*>(self);
    auto cb = p->on_error.load();
    logf("AAudio stream error: %s", AAudio_convertResultToText(err));
    if (cb != nullptr) cb(err == AAUDIO_ERROR_DISCONNECTED ? PortError::Disconnected : PortError::Other);   // only sets a flag
  }

  JavaPlatform& plat_;
  AAudioStream* stream_ = nullptr;
  FrameFn fn_ = nullptr;
  void* user_ = nullptr;
  int channels_ = 1;
};

struct Glue;
Glue* glue();
std::atomic<Glue*> g_glue{nullptr};   // null until the voice is first used (no thread before that)
std::atomic<int> g_route{0};          // the last route the activity reported (applied when the glue is created)

struct Glue {
  JavaPlatform plat;
  AAudioPort port{plat};
  MicSession session{port, plat};
  std::thread ticker;
  std::atomic<bool> stop{false};
  std::mutex pm;   // the mic id handed to the host
  int64_t audio_log_at = 0;

  Glue() {
    session.on_route(Route(g_route.load()), 0);
    port.on_error.store([](PortError e) { glue()->session.on_port_error(e); });
    ticker = std::thread([this] {
      while (!stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const int64_t t = now_ms();
        session.tick(t);
        if (session.state() == State::Running && t - audio_log_at >= 10000) {   // the proof lines: the audio mode never leaves NORMAL
          audio_log_at = t;
          logf("while talking: %s", plat.audio_state().c_str());
        }
      }
    });
    ticker.detach();
  }
};

Glue* glue() {
  static std::mutex m;
  std::lock_guard<std::mutex> lk(m);
  Glue* g = g_glue.load();
  if (g == nullptr) {
    g = new Glue();   // never destroyed: the ticker thread may run until the process ends
    g_glue.store(g);
  }
  return g;
}

}  // namespace

extern "C" {

SDL_AudioDeviceID __wrap_SDL_OpenAudioDevice(const char* device, int iscapture, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained,
                                             int allowed_changes) {
  if (!iscapture && octo_audio_out_enabled()) return octo_audio_out_open(device, desired, obtained, allowed_changes);   // AND-SES-1
  if (!iscapture || desired == nullptr) return __real_SDL_OpenAudioDevice(device, iscapture, desired, obtained, allowed_changes);
  Glue* g = glue();
  MicParams p;
  p.rate = desired->freq > 0 ? desired->freq : 48000;
  p.channels = desired->channels > 0 ? desired->channels : 1;
  p.preset = preset_from_knob();
  if (desired->format != AUDIO_S16SYS || desired->callback == nullptr) {
    SDL_SetError("octoblast: the Android microphone gives 16 bit samples to a callback");
    return 0;
  }
  // the SDL callback is the host's cap_cb(user, stream, len bytes)
  struct Sink {
    SDL_AudioCallback cb;
    void* user;
  };
  static Sink sink;   // one capture device at a time (the host's device worker owns it)
  sink = {desired->callback, desired->userdata};
  const OpenStatus s = g->session.request_open(
      p,
      [](void* u, const int16_t* pcm, size_t n) {
        const Sink* k = static_cast<const Sink*>(u);
        k->cb(k->user, reinterpret_cast<Uint8*>(const_cast<int16_t*>(pcm)), int(n * sizeof(int16_t)));
      },
      &sink, now_ms());
  if (s != OpenStatus::Ok) {
    SDL_SetError(s == OpenStatus::Permission ? "octoblast: no microphone permission" : "octoblast: the microphone could not be opened");
    return 0;
  }
  if (obtained != nullptr) {
    *obtained = *desired;
    obtained->size = uint32_t(desired->samples) * uint32_t(p.channels) * 2u;
  }
  logf("capture opened for the voice host: %s", g->plat.audio_state().c_str());
  return kFakeCaptureId;
}

void __wrap_SDL_CloseAudioDevice(SDL_AudioDeviceID dev) {
  if (dev != kFakeCaptureId) {
    if (!octo_audio_out_close(dev)) __real_SDL_CloseAudioDevice(dev);   // AND-SES-1: a client of the shared output, or SDL's own
    return;
  }
  Glue* g = glue();
  g->session.request_close(now_ms());
  logf("capture closed by the voice host: %s", g->plat.audio_state().c_str());
}

int __wrap_SDL_GetNumAudioDevices(int iscapture) { return iscapture ? 0 : __real_SDL_GetNumAudioDevices(iscapture); }

void __wrap_SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int pause_on) {
  if (dev == kFakeCaptureId) return;   // the capture stream starts when it opens
  if (!octo_audio_out_pause(dev, pause_on)) __real_SDL_PauseAudioDevice(dev, pause_on);   // AND-SES-1: a shared-output client, or SDL's own
}

}  // extern "C"

void octo_voice_set_background(bool bg) {
  Glue* g = g_glue.load();
  if (g != nullptr) g->session.set_background(bg, now_ms());   // the voice was never used: nothing to hold or give back
}

// ---- JNI: OctoblastActivity -------------------------------------------------------------------------------------------------------
extern "C" JNIEXPORT void JNICALL Java_com_octoblast_app_OctoblastActivity_nativeVoicePermResult(JNIEnv*, jclass, jboolean granted) {
  if (granted == JNI_TRUE) blt2::ui::ui_voice_perm_changes().fetch_add(1);   // [3.7 Q-IOS3] the voice host tries the microphone again at once
  glue()->session.on_permission_result(granted == JNI_TRUE, now_ms());   // (creates the glue: a result without a use cannot happen otherwise)
}

// kind: 0 unknown, 1 speaker, 2 wired headset, 3 Bluetooth, 4 earpiece, 5 USB
extern "C" JNIEXPORT void JNICALL Java_com_octoblast_app_OctoblastActivity_nativeVoiceRoute(JNIEnv*, jclass, jint kind) {
  const int k = kind < 0 || kind > 5 ? 0 : int(kind);
  g_route.store(k);
  if (Glue* g = g_glue.load()) g->session.on_route(Route(k), now_ms());
}

// called every ~150 ms by the activity while it is on screen: the card's answers and "voice switched on" from the UI
extern "C" JNIEXPORT void JNICALL Java_com_octoblast_app_OctoblastActivity_nativeVoicePoll(JNIEnv*, jclass) {
  const int w = blt2::ui::ui_voice_perm_wish().exchange(0);
  if (w > 0 && w <= 4) glue()->session.on_wish(Wish(w), now_ms());
}
