// ios/app/src/ios_audio.mm -- Q-IOS1: the app's sound output on iOS.
//
// SDL's iOS back end takes ONE output device (OnlyHasDefaultOutputDevice), as Android's do: the menu sounds' device would keep the game's
// from opening. The app's playback devices are therefore clients of one shared output, the phone's own code compiled as it is
// (android/src/audio_out_mux.cpp, android_audio_out.cpp). Apple's linker has no --wrap: ios/app/CMakeLists.txt renames the app's SDL
// audio calls to __wrap_SDL_* at compile time, and the __real_SDL_* of android_audio_out.cpp to the functions here.
//
// AVAudioSession: category playback, so the ring/silent switch does not mute the game (SDL sets it when it opens the device; it is set
// here at the start as well and logged). Other apps' music goes on, quieter (mixWithOthers + duckOthers, SDL's own options).
// Hidden app: the one output is held paused (iOS stops it anyway), and opened afresh when the app is back: a sound queue that iOS stopped
// while the app was suspended does not always start again. A call or Siri over the app is SDL's own interruption listener's.
#include <SDL.h>

#include "android/src/android_audio_out.h"
#include "ios_host.h"
#include "ios_mic_port.h"   // OutputWatch

#import <AVFoundation/AVFoundation.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>

namespace {
std::mutex g_mu;
SDL_AudioDeviceID g_real = 0;      // the one playback device SDL opened for the shared output
bool g_want_run = false;           // what the shared output asked for
bool g_held = false;               // the app is hidden
std::atomic<bool> g_stale{false};  // back on screen: the shared output's helper closes this device and opens a new one
bool g_interrupted = false;        // [Q-IOS3] a call or Siri has the sound
octo_ios::OutputWatch g_watch;     // [Q-IOS3] an output that should play and does not is opened again (a category change, a call's end)
SDL_AudioCallback g_cb = nullptr;
void SDLCALL counted_cb(void* user, Uint8* stream, int len) {
  g_watch.callback();
  g_cb(user, stream, len);
}
int64_t now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}  // namespace

// ios_voice.mm: the one capture "device"
SDL_AudioDeviceID octo_ios_capture_open(const SDL_AudioSpec* desired, SDL_AudioSpec* obtained);
bool octo_ios_capture_owns(SDL_AudioDeviceID dev);
void octo_ios_capture_close();

extern "C" {

SDL_AudioDeviceID octo_ios_real_open(const char* device, int iscapture, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int changes) {
  SDL_AudioSpec want = *desired;   // only the shared output opens a device here, one at a time
  g_cb = want.callback;
  want.callback = &counted_cb;
  const SDL_AudioDeviceID id = SDL_OpenAudioDevice(device, iscapture, &want, obtained, changes);
  octo_ios::voice_output_opened();
  if (id != 0 && iscapture == 0) {
    std::lock_guard<std::mutex> l(g_mu);
    g_real = id;
    g_want_run = false;   // SDL opens a device paused
    g_stale.store(false);
    AVAudioSession* s = AVAudioSession.sharedInstance;
    std::fprintf(stderr, "[ios] audio: output open (driver %s, session category %s)\n", SDL_GetCurrentAudioDriver() ?: "?", s.category.UTF8String);
  }
  return id;
}

void octo_ios_real_close(SDL_AudioDeviceID dev) {
  {
    std::lock_guard<std::mutex> l(g_mu);
    if (dev == g_real) g_real = 0;
  }
  SDL_CloseAudioDevice(dev);
}

void octo_ios_real_pause(SDL_AudioDeviceID dev, int pause_on) {
  std::lock_guard<std::mutex> l(g_mu);
  if (dev == g_real) {
    g_want_run = pause_on == 0;
    if (g_held && g_want_run) return;   // audio_hold(false) starts it
  }
  SDL_PauseAudioDevice(dev, pause_on);
}

SDL_AudioStatus octo_ios_real_status(SDL_AudioDeviceID dev) {
  {
    std::lock_guard<std::mutex> l(g_mu);
    if (dev == g_real && g_stale.load()) return SDL_AUDIO_STOPPED;
    if (dev == g_real && g_watch.still(g_want_run && !g_held && !g_interrupted, now_ms())) {
      std::fprintf(stderr, "[ios] audio: the output stands still: opened again\n");
      return SDL_AUDIO_STOPPED;
    }
  }
  return SDL_GetAudioDeviceStatus(dev);
}

// what the app's own SDL_OpenAudioDevice / Close / Pause calls are (Lock, Unlock, Quit, QuitSubSystem: android_audio_out.cpp)
SDL_AudioDeviceID __wrap_SDL_OpenAudioDevice(const char* device, int iscapture, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int changes) {
  if (iscapture != 0) return octo_ios_capture_open(desired, obtained);   // never SDL's own capture
  return octo_audio_out_open(device, desired, obtained, changes);
}
void __wrap_SDL_CloseAudioDevice(SDL_AudioDeviceID dev) {
  if (octo_ios_capture_owns(dev)) return octo_ios_capture_close();
  if (!octo_audio_out_close(dev)) SDL_CloseAudioDevice(dev);
}
int __wrap_SDL_GetNumAudioDevices(int iscapture) { return iscapture != 0 ? 0 : SDL_GetNumAudioDevices(0); }   // the route is the system's: no list
void __wrap_SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int pause_on) {
  if (octo_ios_capture_owns(dev)) return;   // the microphone runs from its open on
  if (!octo_audio_out_pause(dev, pause_on)) SDL_PauseAudioDevice(dev, pause_on);
}

}  // extern "C"

namespace octo_ios {

void audio_start() {
  SDL_SetHint(SDL_HINT_AUDIO_CATEGORY, "AVAudioSessionCategoryPlayback");
  NSError* e = nil;
  const BOOL ok = [AVAudioSession.sharedInstance setCategory:AVAudioSessionCategoryPlayback
                                                        mode:AVAudioSessionModeDefault
                                                     options:AVAudioSessionCategoryOptionMixWithOthers | AVAudioSessionCategoryOptionDuckOthers
                                                       error:&e];
  std::fprintf(stderr, "[ios] audio: session category %s%s\n", AVAudioSession.sharedInstance.category.UTF8String, ok ? "" : " (could not be set)");
}

void audio_hold(bool hidden) {
  std::lock_guard<std::mutex> l(g_mu);
  if (hidden == g_held) return;
  g_held = hidden;
  if (g_real == 0) return;
  if (hidden) {
    SDL_PauseAudioDevice(g_real, 1);
  } else {
    if (g_want_run) SDL_PauseAudioDevice(g_real, 0);
    g_stale.store(true);
  }
  std::fprintf(stderr, "[ios] audio: output %s\n", hidden ? "held (the app is hidden)" : "opens again (the app is back)");
}

void audio_interrupted(bool on) {
  std::lock_guard<std::mutex> l(g_mu);
  g_interrupted = on;
}

void audio_lost() { g_stale.store(true); }

}  // namespace octo_ios
