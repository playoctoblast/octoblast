// app20/session copy of wp2/src/sdl_io.h (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// sdl_io.h -- WP2: the SDL2 host side of the 2.0 TEST runner, ported from the
// 1.0 runner's frontend.cpp (ndsrecomp/runner/src/frontend.cpp; SDL2 path,
// stacked layout): the window and its presentation, the keyboard / game
// controller maps and the audio device with its sample queue. Host-only:
// nothing here is visible to the guest.
#pragma once
// main() is ours (SDL_SetMainReady in main.cpp): without this, SDL.h renames
// main to SDL_main on Windows and the link wants SDL2main / WinMain
#define SDL_MAIN_HANDLED
#include <SDL.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <string>

#include "../sfx/game_audio.h"   // [3.7 X-AKIS] late sound, the pace line's numbers
#include "audio_gain.h"   // task E (V21-SES); same folder, so every target that includes sdl_io.h finds it

constexpr int kScreenWidth = 256;
constexpr int kScreenHeight = 192;
constexpr int kWindowScale = 2;

// ── audio (1.0 frontend.cpp: AudioQueue, audio_callback, drain constants) ──
// The mixer's integer host rate (one DS sample per 1024 system cycles); the
// melonDS SPU's blip resampler is set to the exact DS rate, the device to
// this integer rate, as in 1.0.
constexpr int kAudioFrequency = 33513982 / 1024;
constexpr double kSpuOutputRate = 33513982.0 / 1024.0;
constexpr uint32_t kAudioQueueFrames = 2048;     // steady-state target (~63 ms)
constexpr uint32_t kAudioCapacityFrames = 65536;
constexpr uint32_t kAudioFrameBytes = 2u * sizeof(int16_t);
// Cold-boot prebuffer. 1.0 used 57344 (~1.75 s) because its recompiler
// emulated the first ~130 frames below real time; melonDS boots at 2.5-3.9
// ms per frame (E6), so a quarter second covers JIT warm-up with far less
// start latency. Glides down to kAudioQueueFrames as in 1.0.
constexpr uint32_t kAudioStartFrames = 8192;

struct AudioQueue {
    std::array<int16_t, kAudioCapacityFrames * 2> samples{};
    uint32_t read = 0;
    uint32_t write = 0;
    uint32_t count = 0;
    std::atomic<uint64_t> underruns{0};
    std::atomic<bool> started{false};
    bool mute = false;   // BLT2_AUDIO_MUTE: the device consumes the queue but plays silence
    // task E (V21-SES): the game volume as a Q15 gain, applied in audio_callback after the copy (lock-free; the
    // queue, pacing and stats stay as they were). 32768 = unity = bit-exact.
    std::atomic<uint32_t> gain_q15{blt2::session::kGainUnity};
    // [mac-ses] V35 MAC-SES: the device's callback counts itself, so the pacing code can tell a device that stopped
    // consuming (unplugged, asleep, a CoreAudio fault) from a slow one; `test_dead` (BLT2_AUDIO_TEST=dead_at=N) makes the
    // callback do nothing at all, as a dead device does.
    std::atomic<uint64_t> cb_count{0};
    std::atomic<bool> test_dead{false};
    // [3.7 X-AKIS] late sound (sfx/game_audio.h): the callback's own, under the device lock
    blt2::sfx::LateCut late;
    std::array<int16_t, blt2::sfx::LateCut::kFade * 2> fade{};
    uint32_t fade_n = 0;
};

struct AudioOut {
    SDL_AudioDeviceID dev = 0;
    std::string driver;
    explicit operator bool() const { return dev != 0; }
};

bool sdl_audio_open(AudioOut& out, AudioQueue& q);
void sdl_audio_close(AudioOut& out);
uint32_t sdl_audio_count(const AudioOut& out, AudioQueue& q);
// Pushes `frames` stereo frames; false (nothing pushed) when they do not fit.
bool sdl_audio_try_push(const AudioOut& out, AudioQueue& q, const int16_t* s, uint32_t frames);
void sdl_audio_clear(const AudioOut& out, AudioQueue& q);
void sdl_audio_pause(const AudioOut& out, bool paused);

// ── presentation (1.0 create_presentation / present_screens, stacked) ─────
enum class FullscreenMode { Off, Borderless, Exclusive };
FullscreenMode parse_fullscreen(const std::string& s, bool* ok);
const char* fullscreen_name(FullscreenMode m);

struct Presenter {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* tex[2] = {nullptr, nullptr};
    uint32_t window_id = 0;
    FullscreenMode fullscreen = FullscreenMode::Off;
    explicit operator bool() const { return window != nullptr; }
};
bool sdl_present_create(Presenter& p, int instance, FullscreenMode fs);
void sdl_present_destroy(Presenter& p);
// Uploads both 256x192 XRGB8888 screens and presents them stacked (top over
// bottom) in the 256x384 logical canvas, integer-scaled with the DS aspect.
void sdl_present_frame(Presenter& p, const uint32_t* top, const uint32_t* bottom);
bool sdl_present_toggle_fullscreen(Presenter& p);

// ── input maps (1.0 key_bit / controller_bit; NDS_KEYMAP overrides) ───────
uint16_t sdl_key_bit(SDL_Scancode key);
// U3 A1: re-read NDS_KEYMAP on the next sdl_key_bit (each session applies its own keymap)
void sdl_keymap_reload();
// U3 A1 (R1): empty queue, counters 0, not started, not muted (task E: gain back to unity)
void sdl_audio_queue_reset(AudioQueue& q);
uint16_t sdl_controller_bit(SDL_GameControllerButton button);
// [DPAD-1 PAD-NIN] Player 1's real pad by POSITION (the Nintendo layout, same as PadBindings / party pad_bits): the right face
// button (SDL "b", east) = DS A, the bottom one (SDL "a", south) = DS B, top ("y") = DS X, left ("x") = DS Y. The desktop/Android
// session uses it for every real pad (the hint SDL_GAMECONTROLLER_USE_BUTTON_LABELS=0 makes SDL name buttons by position on every
// pad type); the touch controller keeps sdl_controller_bit (its own label map: bomb = "a" = DS A). The bits per DS key are the
// same as sdl_controller_bit's: only which SDL button reaches which key differs.
inline uint16_t sdl_controller_bit_by_position(SDL_GameControllerButton button) {
    switch (button) {
        case SDL_CONTROLLER_BUTTON_B: return 1u << 0;   // east -> DS A
        case SDL_CONTROLLER_BUTTON_A: return 1u << 1;   // south -> DS B
        case SDL_CONTROLLER_BUTTON_Y: return 1u << 10;  // north -> DS X
        case SDL_CONTROLLER_BUTTON_X: return 1u << 11;  // west -> DS Y
        case SDL_CONTROLLER_BUTTON_BACK: return 1u << 2;
        case SDL_CONTROLLER_BUTTON_START: return 1u << 3;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return 1u << 4;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return 1u << 5;
        case SDL_CONTROLLER_BUTTON_DPAD_UP: return 1u << 6;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return 1u << 7;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return 1u << 8;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return 1u << 9;
        default: return 0;
    }
}
SDL_GameController* sdl_open_first_controller();
// [MUI-2] The mobile touch controller is an SDL virtual joystick of this name (host/desktop/host_loop.cpp). Touch input is always
// player 1, so when it exists it is the controller the session opens first (a real pad then plays no player 1 in a single-device
// match); sdl_is_touch_pad tells the session which of its controllers it is.
constexpr const char* kTouchPadName = "Octoblast touch controller";   // [PARTY-MOB] = ui/ui_input.h kTouchPadDeviceName (the app names it in a tablet Party's P1 pad.match); change both together
bool sdl_is_touch_pad(SDL_GameController* c);
