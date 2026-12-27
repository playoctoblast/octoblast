// android/src/android_audio_out.h -- AND-SES-1: the app's playback devices on the ONE shared output (audio_out_mux.h).
// The link-time interposer of android_voice.cpp (SDL_OpenAudioDevice / SDL_CloseAudioDevice / SDL_PauseAudioDevice) hands every
// PLAYBACK call here; SDL_LockAudioDevice / SDL_UnlockAudioDevice are wrapped in android_audio_out.cpp. Only SDL calls: the host
// test (android/tests/audio_out_mux_test.cpp) compiles this file against a fake SDL that allows one open output device.
#pragma once

#include <SDL.h>

#include <string>

// false on the TEST channel with BLT2_ANDROID_AUDIO_MUX=0 (octoblast_test_env.txt; the A/B of the old behaviour): every playback
// call then goes to SDL unchanged, as before AND-SES-1
bool octo_audio_out_enabled();
// [3.7 Q-ARKAPLAN, H-508] before SDL's video init: SDL leaves the audio devices alone when the app is hidden; the shared output does
// it itself (below). SDL's way was to pause the system's player: a close of the device then waited for ever for a buffer that a paused
// player never finishes, and the only thread that could resume it (the main thread, in SDL's event pump) waited for that close.
void octo_audio_out_start();
// the app is hidden / on screen again (OctoblastActivity onStop / onStart, any thread; never waits): the sound device is given back to
// the system at once and opened afresh when the app is back
void octo_audio_out_set_hidden(bool hidden);
// a playback open as SDL_OpenAudioDevice (iscapture 0): a client of the shared output, or 0 with SDL_SetError
SDL_AudioDeviceID octo_audio_out_open(const char* device, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int allowed_changes);
bool octo_audio_out_close(SDL_AudioDeviceID dev);                // false: not a client (the caller passes it to SDL)
bool octo_audio_out_pause(SDL_AudioDeviceID dev, int pause_on);  // false: not a client
bool octo_audio_out_lock(SDL_AudioDeviceID dev);                 // false: not a client
bool octo_audio_out_unlock(SDL_AudioDeviceID dev);               // false: not a client
// [3.6 H-131] host test only: a function that runs inside a playback open, under the open gate, right after the quit flags were
// checked and before the shared output is touched (widens the window that the gate closes); nullptr = none
void octo_audio_out_set_test_gap(void (*gap)());
// the helper's service step now (tests; the helper thread runs it every 250 ms) and the counters line
void octo_audio_out_service_now();
std::string octo_audio_out_stats_line();
