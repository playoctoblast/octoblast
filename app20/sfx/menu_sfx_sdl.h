// app20/sfx/menu_sfx_sdl.h -- [B1] the host's own small SDL output for the menu sounds, used while no game audio device runs
// (Ana ekran, Ayarlar, the room screens: there is no session outside a match). Header only; hosts only (desktop, Switch, PS4),
// never ui/ or app/. While a session runs, its SDL callback carries the sounds instead (session/sdl_io.cpp and
// session/switch/sdl_io_switch.cpp call MenuSfx::mix with Sink::Game) and this device stays silent (MenuSfx::mix with
// Sink::Own answers false for 120 ms after the game's callback mixed).
//
// All calls on the main thread. open() is a device open (50-200 ms on CoreAudio): the hosts do it once at start-up, never
// in a match. The device is opened paused and runs only while sounds are queued or playing (pause() after ~2 s idle), so an
// idle app holds no audio hardware awake. The callback never blocks: it zeroes the buffer and lets MenuSfx::mix add the sounds.
//
// The Switch: SDL plays through one process-wide audren renderer, so this device must be CLOSED before the session opens the
// game's SDL device (close(); the host does it where it starts the session) and is opened again by open() afterwards.
#pragma once

#include <SDL.h>

#include <cstdint>
#include <cstring>

#include "sfx/menu_sfx.h"

namespace blt2::sfx {

class MenuSfxDevice {
 public:
  MenuSfxDevice() = default;
  MenuSfxDevice(const MenuSfxDevice&) = delete;
  MenuSfxDevice& operator=(const MenuSfxDevice&) = delete;
  ~MenuSfxDevice() { close(); }

  bool is_open() const { return dev_ != 0; }
  SDL_AudioDeviceID id() const { return dev_; }   // [mac-ses] to match an SDL_AUDIODEVICEREMOVED
  int rate() const { return rate_; }

  // false: no device (the sounds are silent; nothing else is affected). `samples`: the grain ([3.7 Y-PS4IZLE] the PS4 asks the
  // game device's 1024 so its SDL driver hands it the one kept console port, ps4/src/ps4_menu_sfx.h; every other host keeps 512)
  bool open(MenuSfx* sfx, int samples = 512) {
    if (dev_ != 0) return true;
    if (sfx == nullptr || !SDL_WasInit(SDL_INIT_AUDIO)) return false;
    sfx_ = sfx;
    SDL_AudioSpec want{}, got{};
    want.freq = 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = static_cast<Uint16>(samples);
    want.callback = &MenuSfxDevice::cb;
    want.userdata = this;
    dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);   // SDL converts to the device's own format
    if (dev_ == 0) return false;
    rate_ = want.freq;
    running_ = false;
    SDL_PauseAudioDevice(dev_, 1);
    return true;
  }

  void close() {
    if (dev_ == 0) return;
    SDL_CloseAudioDevice(dev_);
    dev_ = 0;
    running_ = false;
  }

  // once per frame: run the device while the mixer has something to play, pause it after ~2 s without
  void tick(uint32_t now_ms) {
    if (dev_ == 0 || sfx_ == nullptr) return;
    if (sfx_->active()) {
      last_active_ms_ = now_ms;
      if (!running_) {
        SDL_PauseAudioDevice(dev_, 0);
        running_ = true;
      }
    } else if (running_ && uint32_t(now_ms - last_active_ms_) > 2000u) {
      SDL_PauseAudioDevice(dev_, 1);
      running_ = false;
    }
  }

 private:
  static void SDLCALL cb(void* user, Uint8* stream, int len) {
    std::memset(stream, 0, size_t(len));
    auto* self = static_cast<MenuSfxDevice*>(user);
    if (self == nullptr || self->sfx_ == nullptr) return;
    self->sfx_->mix(reinterpret_cast<int16_t*>(stream), uint32_t(len) / 4u, self->rate_, Sink::Own, MenuSfx::now_ms());
  }

  SDL_AudioDeviceID dev_ = 0;
  MenuSfx* sfx_ = nullptr;
  int rate_ = 48000;
  bool running_ = false;
  uint32_t last_active_ms_ = 0;
};

}  // namespace blt2::sfx
