// ps4/tests/real_stream.cpp -- SDL's REAL resampling stream for ps4/tests/audio_meter_test.cpp (PS4-8 round 8).
//
// A separate translation unit because the test fakes SDL's internals under SDL's own names; this file is the only one that
// includes <SDL.h> and links the Mac's SDL2. The PS4 copy is SDL 2.0.18; the Mac's SDL2 is newer. rs_traits() measures the
// two properties the PS4 meter depends on (a put shorter than the staging size gives no output until 512 source frames are
// staged; a long put gives floor(frames * 48000 / 32728) output frames at once), so the test fails instead of silently
// modelling another stream if the Mac's SDL2 behaves differently from 2.0.18's SDL_audiocvt.c.
#include <SDL.h>

#include <cstdint>
#include <vector>

extern "C" {
void* rs_new(int src_hz, int dst_hz) {
    if (SDL_WasInit(SDL_INIT_AUDIO) == 0) SDL_Init(0);   // the stream needs no subsystem
    return SDL_NewAudioStream(AUDIO_S16SYS, 2, src_hz, AUDIO_S16SYS, 2, dst_hz);
}
void rs_free(void* s) { SDL_FreeAudioStream(static_cast<SDL_AudioStream*>(s)); }
int rs_put(void* s, const void* buf, int len) { return SDL_AudioStreamPut(static_cast<SDL_AudioStream*>(s), buf, len); }
int rs_get(void* s, void* buf, int len) { return SDL_AudioStreamGet(static_cast<SDL_AudioStream*>(s), buf, len); }
int rs_available(void* s) { return SDL_AudioStreamAvailable(static_cast<SDL_AudioStream*>(s)); }
// out[0] = output frames after one 100-frame put, out[1] = after 412 more (512 in all), out[2] = output frames of one fresh
// 1024-frame put, out[3] = SDL's linked version (major*10000 + minor*100 + patch)
void rs_traits(int src_hz, int dst_hz, int out[4]) {
    std::vector<int16_t> z(2 * 4096, 0);
    void* a = rs_new(src_hz, dst_hz);
    rs_put(a, z.data(), 100 * 4);
    out[0] = rs_available(a) / 4;
    rs_put(a, z.data(), 412 * 4);
    out[1] = rs_available(a) / 4;
    rs_free(a);
    void* b = rs_new(src_hz, dst_hz);
    rs_put(b, z.data(), 1024 * 4);
    out[2] = rs_available(b) / 4;
    rs_free(b);
    SDL_version v;
    SDL_GetVersion(&v);
    out[3] = v.major * 10000 + v.minor * 100 + v.patch;
}
}
