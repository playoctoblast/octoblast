// app20/session/voice_mix_hook.h -- [v3-voice] the one seam between the game's audio output and voice chat
// (docs/V3_VOICE.md). std only, header only.
//
// The session's SDL audio callback (session/sdl_io.cpp audio_callback) calls the registered function once per device
// buffer AFTER it has copied the game's samples (and applied the game volume) into it: voice is added on the host side
// of the queue. The emulated SPU, the queue (depth, pacing) and the audio stats were computed before and never see it,
// so the game, lockstep, pacing and the network identity's guest part are untouched. `write` = the game's own output
// is not muted (its "Ses" switch, BLT2_AUDIO_MUTE); the voice host has its own switch and volume and may ignore it.
// Nothing registered (voice off, the Switch, CLI runs): the callback is exactly as before.
#pragma once

#include <atomic>
#include <cstdint>

namespace blt2::session {

using VoiceMixFn = bool (*)(void* user, int16_t* stereo, uint32_t frames, int rate, bool write);

struct VoiceMixHook {
  std::atomic<VoiceMixFn> fn{nullptr};
  std::atomic<void*> user{nullptr};
  std::atomic<uint64_t> calls{0};        // device buffers that went through the hook
  std::atomic<uint64_t> last_call_us{0}; // steady clock of the last one (the voice host's own device yields to it)
};

inline VoiceMixHook g_voice_mix;

inline void set_voice_mix(VoiceMixFn fn, void* user) {
  g_voice_mix.fn.store(nullptr, std::memory_order_release);
  g_voice_mix.user.store(user, std::memory_order_release);
  g_voice_mix.fn.store(fn, std::memory_order_release);
}

}  // namespace blt2::session
