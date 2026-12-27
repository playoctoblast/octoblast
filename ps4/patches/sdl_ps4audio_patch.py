#!/usr/bin/env python3
# sdl_ps4audio_patch.py <SDL-source-copy>: PS4-8 patch for PacBrew SDL's src/audio/ps4/SDL_ps4audio.c (applied by
# ps4/tools/build_sdl.sh to a COPY of the unpacked source after sdl_piglet_config.py; the downloaded folder is never modified).
#
# Why: the console runs of 9 Nov 2026 (ACIK_ISLER KONSOL-PS4-S7, docs/v31/w1_PS41F.md) played a tone through SDL's own driver
# (series 1: callbacks at the right rate, 46/s, data in the buffer) and the owner heard NOTHING, while the probe's direct
# sceAudioOut series on the SAME port and user (MAIN, SYSTEM 0xFF, S16 stereo, 48 kHz, 1024-frame grain; with and without a
# 0 dB sceAudioOutSetVolume) were heard. The one difference in the call pattern is SDL's WaitDevice, which calls
# sceAudioOutOutput(port, NULL) before every PlayDevice; the direct series only ever called sceAudioOutOutput(port, buffer),
# which itself blocks until the port takes the grain. The game's audio goes through SDL (session/sdl_io.cpp), so the driver
# is made to call the port exactly as the heard series did:
#   * WaitDevice does not call sceAudioOutOutput(port, NULL) (the hint SDL_PS4_AUDIO_NULLWAIT=1 brings the old call back);
#   * after a successful open the port's L and R volume are set to 0 dB (32768), as the heard series 3..6 did
#     (SDL_PS4_AUDIO_SETVOL=0 leaves the port's default, as series 2);
#   * one SDL_Log line per open says what was done (klog and SDL_PS4_LOGFILE).
# Pacing is unchanged: sceAudioOutOutput(port, buffer) blocks for one grain, as before (KONSOL-PS4-S5: 46 callbacks/s).
import sys

p = sys.argv[1] + "/src/audio/ps4/SDL_ps4audio.c"
s = open(p).read()
if "SDL_PS4_AUDIO_NULLWAIT" in s:
    print("already patched", p)
    sys.exit(0)

wait_old = """static void PS4AUD_WaitDevice(_THIS) {
    sceAudioOutOutput(this->hidden->aout, NULL);
}
"""
wait_new = """static void PS4AUD_WaitDevice(_THIS) {
    /* PS4-8 patch: PlayDevice's sceAudioOutOutput(port, buffer) blocks until the port takes the grain (the call pattern the
       console played aloud); the NULL "wait" call only with the hint SDL_PS4_AUDIO_NULLWAIT=1 */
    const char *h = SDL_GetHint("SDL_PS4_AUDIO_NULLWAIT");
    if (h && *h == '1') {
        sceAudioOutOutput(this->hidden->aout, NULL);
    }
}
"""
open_old = """    SDL_memset(this->hidden->rawbuf, 0, mix_len);
"""
open_new = """    {   /* PS4-8 patch: the port's L/R volume to 0 dB (the console's heard series 3..6), unless SDL_PS4_AUDIO_SETVOL=0 */
        const char *sv = SDL_GetHint("SDL_PS4_AUDIO_SETVOL");
        const char *nw = SDL_GetHint("SDL_PS4_AUDIO_NULLWAIT");
        int32_t vrc = 0;
        int set = !(sv && *sv == '0');
        if (set) {
            int32_t vol[8] = {32768, 32768, 32768, 32768, 32768, 32768, 32768, 32768};
            vrc = sceAudioOutSetVolume(this->hidden->aout, (this->spec.channels == 1) ? 1 : 3, vol);
        }
        SDL_Log("PS4AUD_OpenDevice: port 0x%x, %d Hz, %d ch, format 0x%x, grain %d; volume %s (0x%x); null wait %s\\n",
                (unsigned)this->hidden->aout, this->spec.freq, (int)this->spec.channels, (unsigned)this->spec.format,
                (int)this->spec.samples, set ? "0 dB set" : "port default", (unsigned)vrc,
                (nw && *nw == '1') ? "on (hint)" : "off");
    }
    SDL_memset(this->hidden->rawbuf, 0, mix_len);
"""
inc_old = """#include <orbis/AudioOut.h>
"""
inc_new = """#include <orbis/AudioOut.h>
#include "SDL_hints.h" /* PS4-8 patch */
#include "SDL_timer.h" /* PS4-8 r5 */
#include "SDL_log.h"
"""
# PS4-8 round 3 (package 0104), diagnostics only: the 0103 console run saw the session declare its device lost about once a
# second ("SDL_AUDIODEVICEREMOVED", 545 times) and heard nothing. These lines say on the next run what the port did:
#   * PlayDevice counts its sceAudioOutOutput calls and logs the first 4 negative results (an error code of the port);
#   * CloseDevice logs how many grains the port took and how many failed (one line per device);
#   * SDL_audio.c SDL_OpenedAudioDeviceDisconnected (the only function that posts SDL_AUDIODEVICEREMOVED) logs its first 8
#     calls with the caller's address (ELF address = address - 0x400000), so a removal SDL itself posts is named.
play_old = """    sceAudioOutOutput(this->hidden->aout, buf);
    this->hidden->next_buffer = (this->hidden->next_buffer + 1) % NUM_BUFFERS;
"""
play_new = """    const int32_t orc = sceAudioOutOutput(this->hidden->aout, buf);
    ++ps4aud_outputs;   /* PS4-8 r3 diagnostics: the port's answer per grain */
    if (ps4aud_outputs == 1 || ps4aud_outputs % 2813 == 0) {   /* PS4-8 r5: progress about once a minute (2813 x 1024 / 48 kHz) */
        const Uint32 now = SDL_GetTicks();
        if (ps4aud_outputs == 1) ps4aud_first_ms = now;
        SDL_Log("PS4AUD_PlayDevice: port 0x%x after %u grains, %u ms since the first grain, %u failed\\n",
                (unsigned)this->hidden->aout, ps4aud_outputs, (unsigned)(now - ps4aud_first_ms), ps4aud_errors);
    }
    if (orc < 0 && ps4aud_errors++ < 4) {
        if (ps4aud_errors == 1) ps4aud_first_error = orc;
        SDL_Log("PS4AUD_PlayDevice: sceAudioOutOutput(port 0x%x) -> 0x%08x at grain %u\\n", (unsigned)this->hidden->aout,
                (unsigned)orc, ps4aud_outputs);
    }
    this->hidden->next_buffer = (this->hidden->next_buffer + 1) % NUM_BUFFERS;
"""
close_old = """static void PS4AUD_CloseDevice(_THIS) {
    int res;
"""
close_new = """static void PS4AUD_CloseDevice(_THIS) {
    int res;
    if (this->hidden->aout < 1) {   /* 3.5 PS4-SES-PORT: a failed open is no port (the 03.61 log named its error code as one) */
        SDL_Log("PS4AUD_CloseDevice: after a FAILED open (no port, nothing played)\\n");
    } else {
    SDL_Log("PS4AUD_CloseDevice: port 0x%x after %u grains, %u failed (first 0x%08x)\\n", (unsigned)this->hidden->aout,
            ps4aud_outputs, ps4aud_errors, (unsigned)ps4aud_first_error);   /* PS4-8 r3 diagnostics */
    }
"""
cnt_old = """static uint32_t ps4_sceAudioOutInited = -1;
"""
cnt_new = """static uint32_t ps4_sceAudioOutInited = -1;
static Uint32 ps4aud_outputs, ps4aud_errors;   /* PS4-8 r3 diagnostics (one device at a time; reset at open) */
static int32_t ps4aud_first_error;
static Uint32 ps4aud_first_ms;   /* PS4-8 r5: SDL_GetTicks at the first grain */
"""
reset_old = """    this->hidden->next_buffer = 0;

    return 0;
"""
reset_new = """    this->hidden->next_buffer = 0;
    ps4aud_outputs = ps4aud_errors = 0;   /* PS4-8 r3 diagnostics */
    ps4aud_first_error = 0;

    return 0;
"""
for o, w in ((inc_old, "AudioOut include"), (wait_old, "WaitDevice"), (open_old, "OpenDevice memset"), (play_old, "PlayDevice"),
             (close_old, "CloseDevice"), (cnt_old, "init flag"), (reset_old, "OpenDevice end")):
    assert o in s, "SDL_ps4audio.c: %s not found" % w
s = s.replace(inc_old, inc_new, 1).replace(wait_old, wait_new, 1).replace(open_old, open_new, 1)
s = s.replace(play_old, play_new, 1).replace(close_old, close_new, 1).replace(cnt_old, cnt_new, 1).replace(reset_old, reset_new, 1)
open(p, "w").write(s)
print("patched", p)

pa = sys.argv[1] + "/src/audio/SDL_audio.c"
a = open(pa).read()
disc_old = """void SDL_OpenedAudioDeviceDisconnected(SDL_AudioDevice *device)
{
"""
disc_new = """void SDL_OpenedAudioDeviceDisconnected(SDL_AudioDevice *device)
{
    {   /* PS4-8 r3 diagnostics: who reports a lost device (the only poster of SDL_AUDIODEVICEREMOVED) */
        static int ps4_disc_logged = 0;
        if (ps4_disc_logged < 8) {
            ++ps4_disc_logged;
            SDL_Log("SDL_OpenedAudioDeviceDisconnected: device %u capture %d enabled %d shutdown %d, caller %p\\n",
                    (unsigned)device->id, (int)device->iscapture, (int)SDL_AtomicGet(&device->enabled),
                    (int)SDL_AtomicGet(&device->shutdown), __builtin_return_address(0));
        }
    }
"""
assert disc_old in a, "SDL_audio.c: SDL_OpenedAudioDeviceDisconnected not found"
a = a.replace(disc_old, disc_new, 1)
if '#include "SDL_log.h"' not in a:
    a = a.replace('#include "SDL_audio.h"\n', '#include "SDL_audio.h"\n#include "SDL_log.h" /* PS4-8 r3 */\n', 1)
open(pa, "w").write(a)
print("patched", pa)

# PS4-8 round 4 (package 0105): the 0104 console run showed SDL's CAPTURE thread on the output device ("caller 0x803627" =
# SDL_CaptureAudio+0x207; "after 0 grains"). Cause: open_audio_device keeps `iscapture` in ebx, and SDL_CreateMutex returned
# with the low half of the caller's rbx overwritten (musl's 4-byte pthread_mutexattr_t vs libkernel's 8-byte pointer: the
# real fix is ps4/src/ps4_threads.c). Defence in depth here: the thread function, its name and the buffer-queue callback are
# chosen from device->iscapture (stored before any call that could damage a register), and the open logs what it chose and
# whether the local `iscapture` still agreed (a disagreement names a damaged register again).
thr_old = """        SDL_snprintf(threadname, sizeof (threadname), "SDLAudio%c%d", (iscapture) ? 'C' : 'P', (int) device->id);
        device->thread = SDL_CreateThreadInternal(iscapture ? SDL_CaptureAudio : SDL_RunAudio, threadname, stacksize, device);
"""
thr_new = """        SDL_snprintf(threadname, sizeof (threadname), "SDLAudio%c%d", (device->iscapture) ? 'C' : 'P', (int) device->id);
        SDL_Log("open_audio_device: device %u %s, thread %s (%s)%s\\n", (unsigned)device->id,
                device->iscapture ? "capture" : "output", threadname, device->iscapture ? "SDL_CaptureAudio" : "SDL_RunAudio",
                ((iscapture != 0) != (device->iscapture != 0)) ? "; LOCAL iscapture DISAGREES (damaged register)" : "");   /* PS4-8 r4 */
        device->thread = SDL_CreateThreadInternal(device->iscapture ? SDL_CaptureAudio : SDL_RunAudio, threadname, stacksize, device);
"""
cb_old = """        device->callbackspec.callback = iscapture ? SDL_BufferQueueFillCallback : SDL_BufferQueueDrainCallback;
"""
cb_new = """        device->callbackspec.callback = device->iscapture ? SDL_BufferQueueFillCallback : SDL_BufferQueueDrainCallback;   /* PS4-8 r4 */
"""
# PS4-8 r5: each audio thread says which function it is when it starts (the open line says what was chosen; these say what
# runs), so the next console run names it even if the device is never closed.
run_old = """    SDL_assert(!device->iscapture);
"""
run_new = """    SDL_Log("SDL_RunAudio: thread started for device %u (iscapture %d)\\n", (unsigned)device->id, (int)device->iscapture);   /* PS4-8 r5 */
    SDL_assert(!device->iscapture);
"""
cap_old = """    SDL_assert(device->iscapture);
"""
cap_new = """    SDL_Log("SDL_CaptureAudio: thread started for device %u (iscapture %d)\\n", (unsigned)device->id, (int)device->iscapture);   /* PS4-8 r5 */
    SDL_assert(device->iscapture);
"""
a = open(pa).read()
for o, w in ((thr_old, "audio thread choice"), (cb_old, "buffer queue callback"), (run_old, "SDL_RunAudio assert"),
             (cap_old, "SDL_CaptureAudio assert")):
    assert a.count(o) == 1, "SDL_audio.c: %s not found exactly once" % w
a = a.replace(thr_old, thr_new, 1).replace(cb_old, cb_new, 1).replace(run_old, run_new, 1).replace(cap_old, cap_new, 1)
open(pa, "w").write(a)
print("patched (r4)", pa)

# PS4-8 round 7 (package 0107): the audio METER (ps4/src/sdl_ps4_meter.c; docs/v35/PS4-8.md 0f). The 0106 run paced its
# frames in bursts because SDL's device thread took 1024 source frames from the app at once, right after each 1024-frame port
# grain (the queue the session paces on fell in steps of 1.87 DS frames, every 21.3 or 42.7 ms). The meter pulls the app
# about every millisecond for the port time that has passed; the device thread only hands full grains to the port. The file
# goes into the copy as a header (SDL's CMake compiles every src/audio/ps4/*.c on its own) and SDL_audio.c includes it right
# before SDL_RunAudio, whose loop runs it first (hint SDL_PS4_AUDIO_METER=0 = SDL's stock loop).
import os
import shutil

meter_src = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "sdl_ps4_meter.c")
shutil.copyfile(meter_src, sys.argv[1] + "/src/audio/ps4/SDL_ps4meter_impl.h")
a = open(pa).read()
fn_old = """/* The general mixing thread function */
static int SDLCALL
SDL_RunAudio(void *devicep)
"""
fn_new = """#if SDL_AUDIO_DRIVER_PS4
#include "ps4/SDL_ps4meter_impl.h" /* PS4-8 r7/r8: the audio meter (ps4/src/sdl_ps4_meter.c) */
#endif

/* The general mixing thread function */
static int SDLCALL
SDL_RunAudio(void *devicep)
"""
loop_old = """    current_audio.impl.ThreadInit(device);

    /* Loop, filling the audio buffers */
    while (!SDL_AtomicGet(&device->shutdown)) {
        current_audio.impl.BeginLoopIteration(device);
        data_len = device->callbackspec.size;
"""
loop_new = """    current_audio.impl.ThreadInit(device);

#if SDL_AUDIO_DRIVER_PS4
    if (ps4m_run(device)) {
        /* PS4-8 r7: the metered loop ran until shutdown */
    } else
#endif
    /* Loop, filling the audio buffers */
    while (!SDL_AtomicGet(&device->shutdown)) {
        current_audio.impl.BeginLoopIteration(device);
        data_len = device->callbackspec.size;
"""
# PS4-8 round 8 (package 0108, docs/v35/PS4-8.md 0g): no meter thread; the meter ticks where the app looks at its queue.
# SDL_LockAudioDevice (the session's sdl_audio_count / try_push) calls ps4m_app_tick() first (it never waits for the device
# thread: try-lock), so the queue the session's pacing wait polls falls with the port's clock at the poll itself.
lock_old = """    SDL_AudioDevice *device = get_audio_device(devid);
    if (device) {
        current_audio.impl.LockDevice(device);
    }
}
"""
lock_new = """    SDL_AudioDevice *device = get_audio_device(devid);
    if (device) {
#if SDL_AUDIO_DRIVER_PS4
        if (!device->iscapture) ps4m_app_tick(device);   /* PS4-8 r8: the meter ticks on the app's queue polls */
#endif
        current_audio.impl.LockDevice(device);
    }
}
"""
for o, w in ((fn_old, "SDL_RunAudio definition"), (loop_old, "SDL_RunAudio loop"), (lock_old, "SDL_LockAudioDevice body")):
    assert a.count(o) == 1, "SDL_audio.c: %s not found exactly once" % w
a = a.replace(fn_old, fn_new, 1).replace(loop_old, loop_new, 1).replace(lock_old, lock_new, 1)
open(pa, "w").write(a)
print("patched (r7 meter, r8 app ticks)", pa)

# 3.5 PS4-SES-PORT (package 03.62, docs/v35/PS4-SES-PORT.md): the device keeps ONE console port for the process
# (ps4/src/sdl_ps4_portkeep.c, copied in as SDL_ps4portkeep_impl.h). The 03.61 console run (2 Dec 2026) got the ports 0x20000006,
# ...03, ...00 for three games (closed ports were not given back to the process) and the 4th game's open was refused (0x80260005):
# no game sound. OpenDevice now takes the kept port, CloseDevice keeps it (hint SDL_PS4_AUDIO_KEEPPORT=0: close as before); a
# failed open leaves aout at -1 (CloseDevice no longer "closes" the error code). sdl_log.txt lines get a time and a run header.
pk_src = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "sdl_ps4_portkeep.c")
shutil.copyfile(pk_src, sys.argv[1] + "/src/audio/ps4/SDL_ps4portkeep_impl.h")
s = open(p).read()
pk_decl_old = """static Uint32 ps4aud_first_ms;   /* PS4-8 r5: SDL_GetTicks at the first grain */
"""
pk_decl_new = """static Uint32 ps4aud_first_ms;   /* PS4-8 r5: SDL_GetTicks at the first grain */
/* 3.5 PS4-SES-PORT: one output port for the process (ps4/src/sdl_ps4_portkeep.c); each line also to stderr = app20.log */
static int ps4pk_keep_hint(void) {
    const char *h = SDL_GetHint("SDL_PS4_AUDIO_KEEPPORT");
    return !(h && *h == '0');
}
#define PS4PK_OPEN(len, param) sceAudioOutOpen(ORBIS_USER_SERVICE_USER_ID_SYSTEM, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, (len), 48000, (param))
#define PS4PK_CLOSE(h) sceAudioOutClose(h)
#define PS4PK_KEEP() ps4pk_keep_hint()
static void ps4pk_silence(int32_t h) {
    static Uint8 zeros[2048 * 2 * 4] __attribute__((aligned(64)));   /* the largest grain (2048 frames) of float stereo */
    (void)sceAudioOutOutput(h, zeros);
}
#define PS4PK_SILENCE(h) ps4pk_silence(h)
#define PS4PK_LOG(...) do { SDL_Log(__VA_ARGS__); fprintf(stderr, "[sdl] " __VA_ARGS__); fflush(stderr); } while (0)
#include "SDL_ps4portkeep_impl.h"
DECLSPEC int SDLCALL SDL_PS4_AudioPortStats(int32_t *v, int n);
int SDL_PS4_AudioPortStats(int32_t *v, int n) { return ps4pk_stats(v, n); }
"""
pk_open_old = """    this->hidden->aout = sceAudioOutOpen(ORBIS_USER_SERVICE_USER_ID_SYSTEM, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN,
                                         0, this->spec.samples, 48000, fmt);
    if (this->hidden->aout < 1) {
        free(this->hidden->rawbuf);
        this->hidden->rawbuf = NULL;
        return SDL_SetError("PS4AUD_OpenDevice: sceAudioOutOpen failed (0x%08x)", this->hidden->aout);
    }
"""
pk_open_new = """    this->hidden->aout = ps4pk_acquire(this->spec.samples, fmt);   /* 3.5 PS4-SES-PORT: the kept port, or one console open */
    if (this->hidden->aout < 1) {
        const int32_t orc = this->hidden->aout;
        this->hidden->aout = -1;   /* 3.5 PS4-SES-PORT: a failed open holds no port */
        free(this->hidden->rawbuf);
        this->hidden->rawbuf = NULL;
        return SDL_SetError("PS4AUD_OpenDevice: sceAudioOutOpen failed (0x%08x)", orc);
    }
"""
pk_close_old = """    if (this->hidden->aout > 0) {
        res = sceAudioOutClose(this->hidden->aout);
        if (res != 0) {
            SDL_Log("PS4AUD_CloseDevice: sceAudioOutClose failed (0x%08x)\\n", res);
        }
        this->hidden->aout = -1;
    }
"""
pk_close_new = """    res = 0;
    (void)res;
    ps4pk_release(this->hidden->aout);   /* 3.5 PS4-SES-PORT: the port stays open for the next device (logged) */
    this->hidden->aout = -1;
"""
for o, w in ((pk_decl_old, "r5 counter block"), (pk_open_old, "sceAudioOutOpen + failure"), (pk_close_old, "CloseDevice close")):
    assert s.count(o) == 1, "SDL_ps4audio.c: %s not found exactly once" % w
s = s.replace(pk_decl_old, pk_decl_new, 1).replace(pk_open_old, pk_open_new, 1).replace(pk_close_old, pk_close_new, 1)
open(p, "w").write(s)
print("patched (PS4-SES-PORT port keep)", p)

pv = sys.argv[1] + "/src/video/ps4/SDL_ps4video.c"
v = open(pv).read()
lg_old = """            if (f) { fputs(log_buffer, f); fclose(f); }
"""
lg_new = """            if (f) {
                static int ps4_log_run_marked = 0;   /* 3.5 PS4-SES-PORT: a run header, and the time since SDL started on every line */
                const Uint32 t = SDL_GetTicks();
                if (!ps4_log_run_marked) {
                    ps4_log_run_marked = 1;
                    fprintf(f, "==== run start: unix time %lld (SDL ticks %u) ====\\n", (long long)time(NULL), (unsigned)t);
                }
                fprintf(f, "[%u.%03u] ", (unsigned)(t / 1000u), (unsigned)(t % 1000u));
                fputs(log_buffer, f);
                fclose(f);
            }
"""
assert v.count(lg_old) == 1, "SDL_ps4video.c: the PS4-1c log mirror not found (sdl_piglet_config.py runs first)"
v = v.replace(lg_old, lg_new, 1)
if "#include <time.h>" not in v:
    v = v.replace('#include "SDL_timer.h"\n', '#include "SDL_timer.h"\n#include <time.h> /* 3.5 PS4-SES-PORT */\n', 1)
open(pv, "w").write(v)
print("patched (PS4-SES-PORT log time)", pv)
