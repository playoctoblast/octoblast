// app20/host/switch/sdl_audio_guard.cpp -- see sdl_audio_guard.h ([3.5 SW-FREEZE2]). The portable part (the poll, the bounded
// close, the dead state, the CPU meter) is host-tested; the link wrappers are __SWITCH__ only.
#include "sdl_audio_guard.h"

#include <cstdio>
#include <cstring>

#if defined(__SWITCH__) && defined(BLT2_SDL_AUDIO_GUARD) && BLT2_SDL_AUDIO_GUARD
#include <SDL.h>
#include <pthread.h>
#include <switch.h>

#include <memory>

extern "C" SDL_AudioDeviceID __real_SDL_OpenAudioDevice(const char*, int, const SDL_AudioSpec*, SDL_AudioSpec*, int);
extern "C" void __real_SDL_CloseAudioDevice(SDL_AudioDeviceID);
extern "C" void __real_SDL_QuitSubSystem(Uint32);
extern "C" void __real_SDL_Quit(void);
#endif

namespace blt2::switch_host::audio_guard {

namespace {
std::atomic<bool> g_dead{false};
}

bool dead() { return g_dead.load(std::memory_order_acquire); }
void mark_dead() { g_dead.store(true, std::memory_order_release); }
void reset_for_test() { g_dead.store(false, std::memory_order_release); }
uint32_t quit_flags(uint32_t flags) { return dead() ? (flags & ~kSdlInitAudio) : flags; }

Result bounded_close(Ops& ops) {
  Result r;
  const uint64_t t0 = ops.now_ms();
  const uint64_t b0 = ops.beats();
  ops.resume();
  bool alive = false;
  for (;;) {
    const uint64_t seen = ops.beats() - b0;
    r.beats_seen = seen;
    if (seen >= kBeatsNeeded) {
      alive = true;
      break;
    }
    const uint64_t el = ops.now_ms() - t0;
    if (el >= kProbeBudgetMs) break;
    ops.sleep_ms(kProbeStepMs);
  }
  const uint64_t t1 = ops.now_ms();
  r.probe_ms = static_cast<uint32_t>(t1 - t0);
  if (!alive) {   // no callback: the thread sits inside the driver's PlayDevice; the real close would wait for ever
    r.outcome = Outcome::ThreadWedged;
    r.total_ms = r.probe_ms;
    return r;
  }
  bool helper = true;
  const bool in_time = ops.close_bounded(kJoinBudgetMs, &helper);
  const uint64_t t2 = ops.now_ms();
  r.close_ms = static_cast<uint32_t>(t2 - t1);
  r.total_ms = static_cast<uint32_t>(t2 - t0);
  r.outcome = !helper ? Outcome::HelperFailed : (in_time ? Outcome::Closed : Outcome::CloseTimedOut);
  return r;
}

std::string close_line(const Result& r, const char* what) {
  char buf[400];
  const char* w = (what != nullptr && *what != '\0') ? what : "device";
  switch (r.outcome) {
    case Outcome::Closed:
      std::snprintf(buf, sizeof buf,
                    "[blt2][switch][audio] close: %s device: audio thread alive (%llu callbacks in %u ms), closed in %u ms "
                    "(total %u ms)\n",
                    w, static_cast<unsigned long long>(r.beats_seen), unsigned(r.probe_ms), unsigned(r.close_ms),
                    unsigned(r.total_ms));
      break;
    case Outcome::ThreadWedged:
      std::snprintf(buf, sizeof buf,
                    "[blt2][switch][audio] close: %s device: audio thread WEDGED (%llu callbacks in %u ms): the close was "
                    "NOT called (it would wait for ever), the device is left open, game audio is off for the rest of this "
                    "run (SWFREEZE-1)\n",
                    w, static_cast<unsigned long long>(r.beats_seen), unsigned(r.probe_ms));
      break;
    case Outcome::CloseTimedOut:
      std::snprintf(buf, sizeof buf,
                    "[blt2][switch][audio] close: %s device: audio thread alive (%llu callbacks in %u ms) but the close did "
                    "not return in %u ms: abandoned, game audio is off for the rest of this run (SWFREEZE-1)\n",
                    w, static_cast<unsigned long long>(r.beats_seen), unsigned(r.probe_ms), unsigned(r.close_ms));
      break;
    case Outcome::HelperFailed:
      std::snprintf(buf, sizeof buf,
                    "[blt2][switch][audio] close: %s device: audio thread alive (%llu callbacks in %u ms) but the helper "
                    "thread for the bounded close could not start: device left open, game audio is off for the rest of "
                    "this run (SWFREEZE-1)\n",
                    w, static_cast<unsigned long long>(r.beats_seen), unsigned(r.probe_ms));
      break;
  }
  return buf;
}

AudioFrame CpuMeter::update(const CpuReading (&r)[kCpuSlots], uint64_t callbacks_total) {
  AudioFrame f;
  int64_t core[kCpuCores] = {0, 0, 0};
  for (int i = 0; i < kCpuSlots; ++i) {
    if (!r[i].present) {
      have_[i] = false;
      continue;
    }
    if (r[i].fresh) {   // a new thread: its counts start at 0 (it ran nothing before this sample)
      for (int c = 0; c < kCpuCores; ++c) last_[i][c] = 0;
      have_[i] = true;
    }
    if (!r[i].ok) continue;   // unreadable this time: the baseline stays, the next good read gives the whole span
    if (!have_[i]) {          // first sight of an already running thread: the baseline only
      for (int c = 0; c < kCpuCores; ++c) last_[i][c] = r[i].ticks[c];
      have_[i] = true;
      continue;
    }
    for (int c = 0; c < kCpuCores; ++c) {
      if (r[i].ticks[c] > last_[i][c]) core[c] += static_cast<int64_t>(r[i].ticks[c] - last_[i][c]);
      last_[i][c] = r[i].ticks[c];
    }
  }
  int64_t all = 0;
  for (int c = 0; c < kCpuCores; ++c) {
    f.core_us[c] = ticks_to_us(static_cast<uint64_t>(core[c]));
    all += core[c];
  }
  f.us = ticks_to_us(static_cast<uint64_t>(all));
  if (!have_cb_) {
    have_cb_ = true;
    last_cb_ = callbacks_total;
    f.cb = 0;
  } else {
    f.cb = callbacks_total >= last_cb_ ? static_cast<int32_t>(callbacks_total - last_cb_) : 0;
    last_cb_ = callbacks_total;
  }
  return f;
}

#if defined(__SWITCH__) && defined(BLT2_SDL_AUDIO_GUARD) && BLT2_SDL_AUDIO_GUARD
// ---------------------------------------------------------------------------------------------------------- the wrappers
static_assert(kSdlInitAudio == SDL_INIT_AUDIO, "sdl_audio_guard.h's constant");
static_assert(kSdlInitEverything == SDL_INIT_EVERYTHING || (SDL_INIT_EVERYTHING & kSdlInitEverything) == SDL_INIT_EVERYTHING,
              "sdl_audio_guard.h's constant covers SDL_INIT_EVERYTHING");

namespace {

// One per open callback device. Allocated by the main thread, read by the audio thread (atomics only).
struct Hook {
  SDL_AudioDeviceID id = 0;
  SDL_AudioCallback cb = nullptr;
  void* ud = nullptr;
  uint32_t serial = 0;                       // a new device = a new serial (the CPU meter's "fresh")
  std::atomic<uint64_t> beats{0};
  std::atomic<bool> silent{false};
  std::atomic<uint32_t> thread_handle{0};    // the audio thread's real handle, stored by its first callback
};

Hook* g_hooks[kCpuSlots] = {};               // main thread only
uint32_t g_serial = 0;
std::atomic<uint64_t> g_beats_total{0};
uint32_t g_metered_serial[kCpuSlots] = {};
CpuMeter g_meter;
bool g_tick_deprecated = false;              // svcGetInfo(25) failed once: the 1.0-12.1 id works on this firmware

void SDLCALL heartbeat_cb(void* userdata, Uint8* stream, int len) {
  Hook* h = static_cast<Hook*>(userdata);
  h->beats.fetch_add(1u, std::memory_order_relaxed);
  g_beats_total.fetch_add(1u, std::memory_order_relaxed);
  if (h->thread_handle.load(std::memory_order_relaxed) == 0) {
    if (Thread* self = threadGetSelf()) h->thread_handle.store(self->handle, std::memory_order_relaxed);
  }
  if (h->silent.load(std::memory_order_relaxed)) {   // a close is polling: no game samples, no queue use
    if (stream != nullptr && len > 0) std::memset(stream, 0, static_cast<size_t>(len));
    return;
  }
  h->cb(h->ud, stream, len);
}

Hook* find_hook(SDL_AudioDeviceID id) {
  for (Hook* h : g_hooks)
    if (h != nullptr && h->id == id) return h;
  return nullptr;
}

struct CloseState {
  std::atomic<bool> done{false};
  SDL_AudioDeviceID id = 0;
};

void* close_helper(void* arg) {
  auto* sp = static_cast<std::shared_ptr<CloseState>*>(arg);
  std::shared_ptr<CloseState> st = *sp;
  delete sp;
  __real_SDL_CloseAudioDevice(st->id);
  st->done.store(true, std::memory_order_release);
  return nullptr;
}

struct SwOps final : Ops {
  Hook* h;
  SDL_AudioDeviceID id;
  explicit SwOps(Hook* hook) : h(hook), id(hook->id) {}
  void resume() override {
    h->silent.store(true, std::memory_order_relaxed);
    SDL_PauseAudioDevice(id, 0);
  }
  uint64_t beats() override { return h->beats.load(std::memory_order_relaxed); }
  void sleep_ms(uint32_t ms) override { svcSleepThread(static_cast<s64>(ms) * 1000000ll); }
  uint64_t now_ms() override { return armTicksToNs(armGetSystemTick()) / 1000000ull; }
  bool close_bounded(uint32_t budget_ms, bool* helper_started) override {
    auto st = std::make_shared<CloseState>();
    st->id = id;
    auto* arg = new std::shared_ptr<CloseState>(st);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    const int rc = pthread_create(&t, &attr, &close_helper, arg);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
      delete arg;
      *helper_started = false;
      return false;
    }
    *helper_started = true;
    const uint64_t t0 = now_ms();
    while (!st->done.load(std::memory_order_acquire)) {
      if (now_ms() - t0 >= budget_ms) return false;
      sleep_ms(kProbeStepMs);
    }
    return true;
  }
};

const char* label_of(const Hook* h, char* buf, size_t n) {
  // the game's device runs at 48 kHz-ish with 1024 samples; the menu sounds' device is the other one: label by order opened
  std::snprintf(buf, n, "SDL audio #%u", unsigned(h->serial));
  return buf;
}

}  // namespace

AudioFrame sample_audio_frame() {
  CpuReading r[kCpuSlots];
  for (int i = 0; i < kCpuSlots; ++i) {
    const Hook* h = g_hooks[i];
    if (h == nullptr) continue;
    const uint32_t handle = h->thread_handle.load(std::memory_order_relaxed);
    if (handle == 0) continue;   // no callback ran yet: the thread is not known
    r[i].present = true;
    r[i].fresh = g_metered_serial[i] != h->serial;
    g_metered_serial[i] = h->serial;
    bool ok = true;
    for (int c = 0; c < kCpuCores && ok; ++c) {
      u64 t = 0;
      ::Result rc = svcGetInfo(&t, g_tick_deprecated ? InfoType_ThreadTickCountDeprecated : InfoType_ThreadTickCount, handle,
                             static_cast<u64>(c));
      if (R_FAILED(rc) && !g_tick_deprecated && c == 0) {
        g_tick_deprecated = true;
        rc = svcGetInfo(&t, InfoType_ThreadTickCountDeprecated, handle, 0);
      }
      if (R_FAILED(rc)) ok = false;
      else r[i].ticks[c] = t;
    }
    r[i].ok = ok;
  }
  return g_meter.update(r, g_beats_total.load(std::memory_order_relaxed));
}

void audio_frame_reset() {
  g_meter.reset();
  for (uint32_t& s : g_metered_serial) s = 0;
}

}  // namespace blt2::switch_host::audio_guard

namespace ag = blt2::switch_host::audio_guard;

extern "C" SDL_AudioDeviceID __wrap_SDL_OpenAudioDevice(const char* device, int iscapture, const SDL_AudioSpec* desired,
                                                         SDL_AudioSpec* obtained, int allowed_changes) {
  if (ag::dead()) {
    SDL_SetError("audio is off for the rest of this run: the SDL audio thread did not close (SWFREEZE-1)");
    return 0;
  }
  if (iscapture != 0 || desired == nullptr || desired->callback == nullptr)
    return __real_SDL_OpenAudioDevice(device, iscapture, desired, obtained, allowed_changes);
  int slot = -1;
  for (int i = 0; i < ag::kCpuSlots; ++i)
    if (ag::g_hooks[i] == nullptr) {
      slot = i;
      break;
    }
  if (slot < 0) return __real_SDL_OpenAudioDevice(device, iscapture, desired, obtained, allowed_changes);   // not guarded
  auto* h = new ag::Hook();
  h->cb = desired->callback;
  h->ud = desired->userdata;
  h->serial = ++ag::g_serial;
  SDL_AudioSpec spec = *desired;
  spec.callback = &ag::heartbeat_cb;
  spec.userdata = h;
  const SDL_AudioDeviceID id = __real_SDL_OpenAudioDevice(device, iscapture, &spec, obtained, allowed_changes);
  if (id == 0) {
    delete h;
    return 0;
  }
  h->id = id;
  ag::g_hooks[slot] = h;
  if (obtained != nullptr) {   // the caller sees its own callback
    obtained->callback = h->cb;
    obtained->userdata = h->ud;
  }
  return id;
}

extern "C" void __wrap_SDL_CloseAudioDevice(SDL_AudioDeviceID dev) {
  ag::Hook* h = ag::find_hook(dev);
  if (h == nullptr) {   // a device this wrapper did not open (capture, or the table was full)
    __real_SDL_CloseAudioDevice(dev);
    return;
  }
  ag::SwOps ops(h);
  const ag::Result r = ag::bounded_close(ops);
  char lab[48];
  const std::string line = ag::close_line(r, ag::label_of(h, lab, sizeof lab));
  std::fputs(line.c_str(), stderr);
  std::fflush(stderr);
  if (ag::abandoned(r.outcome)) {
    ag::mark_dead();   // the hook stays: the stuck thread may still call it
    return;
  }
  for (ag::Hook*& slot : ag::g_hooks)
    if (slot == h) slot = nullptr;
  delete h;
}

extern "C" void __wrap_SDL_QuitSubSystem(Uint32 flags) {
  const Uint32 f = ag::quit_flags(flags);
  if (f != flags) {
    std::fprintf(stderr, "[blt2][switch][audio] SDL_QuitSubSystem(0x%x): the audio subsystem is NOT quit (a device was "
                 "abandoned; quitting it would wait for it)\n", unsigned(flags));
    std::fflush(stderr);
  }
  if (f != 0) __real_SDL_QuitSubSystem(f);
}

extern "C" void __wrap_SDL_Quit(void) {
  if (!ag::dead()) {
    __real_SDL_Quit();
    return;
  }
  std::fprintf(stderr, "[blt2][switch][audio] SDL_Quit: the audio subsystem is NOT quit (a device was abandoned); every "
               "other subsystem is\n");
  std::fflush(stderr);
  __real_SDL_QuitSubSystem(SDL_INIT_EVERYTHING & ~SDL_INIT_AUDIO);
}
#else
AudioFrame sample_audio_frame() { return AudioFrame{}; }
void audio_frame_reset() {}
}  // namespace blt2::switch_host::audio_guard
#endif
