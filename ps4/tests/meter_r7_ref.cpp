/* ps4/tests/meter_r7_ref.cpp -- TEST ONLY (C code; included by audio_meter_test.cpp only, never compiled on its own): round 7's ps4/src/sdl_ps4_meter.c exactly as package 0107 shipped it (git show
 * 906344e:ps4/src/sdl_ps4_meter.c; only these first lines were added). ps4/tests/audio_meter_test.cpp includes it to reproduce the 0107
 * console run with SDL's real stream. Not built into anything else. The original header follows.
 *
 * ps4/src/sdl_ps4_meter.c -- PS4-8 round 7 (package 0107): the PS4 audio METER (docs/v35/PS4-8.md 0f).
 *
 * NOT a source of the app (no CMake target lists it): ps4/patches/sdl_ps4audio_patch.py copies it into the SDL copy as
 * src/audio/ps4/SDL_ps4meter_impl.h (SDL's CMake compiles every C file in src/audio/ps4 on its own) and the patched SDL_audio.c
 * #includes it right before SDL_RunAudio (it needs SDL's audio internals); ps4/tests/audio_meter_test.cpp includes the same
 * file with fakes and drives it on a virtual clock. Only the PS4 build of SDL compiles it (SDL_AUDIO_DRIVER_PS4).
 *
 * Why (0106 console run, frames.csv; ps4/tools/pacing_model.py analyse): the single-player session paces itself on the audio
 * queue (emu_session.cpp drain_audio: after each frame it waits until the queue is back at 2048 frames). SDL's stock device
 * thread calls the app's callback once per 1024 SOURCE frames (31.3 ms of sound at 32728 Hz) right after a 1024-frame port
 * grain returned (21.33 ms at 48 kHz), so the queue fell in steps of 1.87 DS frames at grain boundaries: the frames ran in
 * bursts of back-to-back steps (11 ms) and then waited for the next grain (33 ms). Presentation intervals p50 12.4 ms, p90
 * 32.7 ms, 22 % over 25 ms; the frames that start after a wait are phase-locked to the 21.333 ms grain (R = 0.97..0.99).
 *
 * What: the device thread no longer calls the app. A METER thread pulls the app callback about every millisecond for exactly
 * the port time that has passed since the device thread's last grain hand-over (port frames converted to source frames) plus
 * a margin of 256 port frames, and puts the result into SDL's resampling stream. The device thread only moves full grains
 * from the stream to the port (sceAudioOutOutput blocks as before). So the app's queue falls smoothly (~33 frames per ms)
 * and the session's wait ends evenly spaced, while the long-run rate is still the port's own clock (each grain hand-over
 * re-anchors the meter): game speed stays tied to the sound, nothing drifts. If the meter ever falls behind, the device
 * thread pulls what is missing itself before the grain (a "catch-up": the old behaviour, counted).
 * Hint SDL_PS4_AUDIO_METER=0 restores SDL's stock loop (comparison and fall-back).
 */

#define PS4M_MARGIN_FRAMES 256   /* port frames of lead over the port time (5.3 ms) */
#define PS4M_TICK_MS 1

typedef struct PS4Meter {
    SDL_AudioDevice *device;
    SDL_mutex *lock;            /* the stream and every counter below (lock order: lock, then device->mixer_lock) */
    SDL_atomic_t quit;
    Uint64 freq;                /* SDL_GetPerformanceFrequency */
    Uint64 t_take;              /* performance counter at the last grain hand-over */
    Uint64 taken;               /* grains handed over to the port */
    Uint64 pulled_src;          /* source frames taken from the app callback (meter + catch-up) */
    Uint64 pulls, catchups, catchup_src;
    int grain;                  /* port frames per grain (device->spec.samples) */
    int src_frame_bytes, out_frame_bytes, max_pull;
    double ratio;               /* port frames per source frame (48000 / 32728) */
    Uint8 *buf;                 /* one callback's worth (callbackspec.size) */
} PS4Meter;

static struct {
    volatile Uint64 grains, pulls, pulled_src, catchups, catchup_src;
    volatile int on;
} ps4m_stats;

/* For the app (ps4/src/main_ps4.cpp, TEST summary): 1 when the meter runs, the counters of the current (or last) device. */
DECLSPEC int SDLCALL SDL_PS4_AudioMeterStats(Uint64 *grains, Uint64 *pulls, Uint64 *catchups, Uint64 *catchup_frames);
DECLSPEC int SDLCALL
SDL_PS4_AudioMeterStats(Uint64 *grains, Uint64 *pulls, Uint64 *catchups, Uint64 *catchup_frames)
{
    if (grains) *grains = ps4m_stats.grains;
    if (pulls) *pulls = ps4m_stats.pulls;
    if (catchups) *catchups = ps4m_stats.catchups;
    if (catchup_frames) *catchup_frames = ps4m_stats.catchup_src;
    return ps4m_stats.on;
}

/* Take `frames` source frames from the app (silence while paused) into the stream. Caller holds m->lock. */
static void
ps4m_pull(PS4Meter *m, int frames)
{
    SDL_AudioDevice *device = m->device;
    while (frames > 0) {
        const int k = frames < m->max_pull ? frames : m->max_pull;
        const int len = k * m->src_frame_bytes;
        SDL_LockMutex(device->mixer_lock);
        if (SDL_AtomicGet(&device->paused)) {
            SDL_memset(m->buf, device->callbackspec.silence, len);
        } else {
            device->callbackspec.callback(device->callbackspec.userdata, m->buf, len);
        }
        SDL_UnlockMutex(device->mixer_lock);
        SDL_AudioStreamPut(device->stream, m->buf, len);
        m->pulled_src += (Uint64)k;
        frames -= k;
    }
}

/* One meter tick at performance counter `now`: pull up to the port time since the last hand-over + the margin. */
static void
ps4m_tick(PS4Meter *m, Uint64 now)
{
    double frac, target_src;
    if (m->taken == 0) return;   /* not anchored yet: the first grain is pulled by the device thread */
    frac = (double)(Sint64)(now - m->t_take) * (double)m->device->spec.freq / ((double)m->freq * (double)m->grain);
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    target_src = (((double)m->taken + frac) * (double)m->grain + (double)PS4M_MARGIN_FRAMES) / m->ratio;
    if (target_src >= (double)m->pulled_src + 1.0) {
        const int need = (int)(target_src - (double)m->pulled_src);
        ps4m_pull(m, need);
        ++m->pulls;
    }
}

/* The device thread's hand-over at performance counter `now`: one full grain from the stream into `dst` (spec.size bytes).
   A missing part is pulled here first (catch-up). Returns the bytes the stream gave. Caller holds m->lock. */
static int
ps4m_take(PS4Meter *m, Uint64 now, Uint8 *dst)
{
    SDL_AudioDevice *device = m->device;
    const int size = (int)device->spec.size;
    int got, tries = 0;
    while (SDL_AudioStreamAvailable(device->stream) < size && tries++ < 8) {
        const int miss_out = (size - SDL_AudioStreamAvailable(device->stream)) / m->out_frame_bytes;
        const int k = (int)((double)miss_out / m->ratio) + 8;   /* + the resampler's few frames of padding */
        if (m->taken > 0) {   /* the first grain is always pulled here: not a catch-up */
            ++m->catchups;
            m->catchup_src += (Uint64)k;
        }
        ps4m_pull(m, k);
    }
    got = SDL_AudioStreamGet(device->stream, dst, size);
    m->t_take = now;
    ++m->taken;
    ps4m_stats.grains = m->taken;
    ps4m_stats.pulls = m->pulls;
    ps4m_stats.pulled_src = m->pulled_src;
    ps4m_stats.catchups = m->catchups;
    ps4m_stats.catchup_src = m->catchup_src;
    return got;
}

static int SDLCALL
ps4m_thread(void *p)
{
    PS4Meter *m = (PS4Meter *)p;
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    while (!SDL_AtomicGet(&m->quit)) {
        SDL_LockMutex(m->lock);
        ps4m_tick(m, SDL_GetPerformanceCounter());
        SDL_UnlockMutex(m->lock);
        SDL_Delay(PS4M_TICK_MS);
    }
    return 0;
}

static int
ps4m_wanted(SDL_AudioDevice *device)
{
    const char *h = SDL_GetHint("SDL_PS4_AUDIO_METER");
    return device->stream != NULL && !(h && *h == '0');
}

static void
ps4m_init(PS4Meter *m, SDL_AudioDevice *device)
{
    SDL_memset(m, 0, sizeof(*m));
    m->device = device;
    m->freq = SDL_GetPerformanceFrequency();
    m->grain = (int)device->spec.samples;
    m->src_frame_bytes = (int)(SDL_AUDIO_BITSIZE(device->callbackspec.format) / 8) * (int)device->callbackspec.channels;
    m->out_frame_bytes = (int)(SDL_AUDIO_BITSIZE(device->spec.format) / 8) * (int)device->spec.channels;
    m->max_pull = (int)device->callbackspec.samples;
    m->ratio = (double)device->spec.freq / (double)device->callbackspec.freq;
}

/* The metered device loop. 0 = not wanted (the caller runs SDL's stock loop); 1 = ran until shutdown. */
static int
ps4m_run(SDL_AudioDevice *device)
{
    PS4Meter m;
    SDL_Thread *thr;
    if (!ps4m_wanted(device)) {
        ps4m_stats.on = 0;
        SDL_Log("PS4 audio meter: off (%s): SDL's stock loop, one %d-frame callback per pass\n",
                device->stream ? "hint SDL_PS4_AUDIO_METER=0" : "no conversion stream", (int)device->callbackspec.samples);
        return 0;
    }
    ps4m_init(&m, device);
    m.lock = SDL_CreateMutex();
    m.buf = (Uint8 *)SDL_malloc(device->callbackspec.size);
    if (!m.lock || !m.buf) {
        if (m.lock) SDL_DestroyMutex(m.lock);
        SDL_free(m.buf);
        SDL_Log("PS4 audio meter: no memory: SDL's stock loop\n");
        return 0;
    }
    SDL_AtomicSet(&m.quit, 0);
    ps4m_stats.grains = ps4m_stats.pulls = ps4m_stats.pulled_src = ps4m_stats.catchups = ps4m_stats.catchup_src = 0;
    /* the app's callback runs on this thread now: the same stack size as SDL gives the app's own audio thread (0 = default) */
    thr = SDL_CreateThreadInternal(ps4m_thread, "SDLAudioMeter", 0, &m);
    if (!thr) {
        SDL_DestroyMutex(m.lock);
        SDL_free(m.buf);
        SDL_Log("PS4 audio meter: thread not created (%s): SDL's stock loop\n", SDL_GetError());
        return 0;
    }
    ps4m_stats.on = 1;
    SDL_Log("PS4 audio meter: on for device %u: app %d Hz -> port %d Hz, grain %d, pull every %d ms to the port time + %d "
            "frames (hint SDL_PS4_AUDIO_METER=0 = stock)\n", (unsigned)device->id, device->callbackspec.freq,
            device->spec.freq, m.grain, PS4M_TICK_MS, PS4M_MARGIN_FRAMES);
    while (!SDL_AtomicGet(&device->shutdown)) {
        Uint8 *data;
        int got;
        current_audio.impl.BeginLoopIteration(device);
        data = SDL_AtomicGet(&device->enabled) ? current_audio.impl.GetDeviceBuf(device) : NULL;
        SDL_LockMutex(m.lock);
        got = ps4m_take(&m, SDL_GetPerformanceCounter(), data ? data : device->work_buffer);
        SDL_UnlockMutex(m.lock);
        if (data == NULL) {   /* device is having issues: wait as long as the grain would have played (stock) */
            SDL_Delay(((device->spec.samples * 1000) / device->spec.freq));
        } else {
            if (got != (int)device->spec.size) {
                SDL_memset(data, device->spec.silence, device->spec.size);
            }
            current_audio.impl.PlayDevice(device);
            current_audio.impl.WaitDevice(device);
        }
        if ((m.taken % 2813) == 0) {   /* about once a minute (as PS4AUD_PlayDevice's progress line) */
            SDL_Log("PS4 audio meter: %u grains, %u pulls, %u catch-ups (%u frames)\n", (unsigned)m.taken, (unsigned)m.pulls,
                    (unsigned)m.catchups, (unsigned)m.catchup_src);
        }
    }
    SDL_AtomicSet(&m.quit, 1);
    SDL_WaitThread(thr, NULL);
    SDL_Log("PS4 audio meter: device %u closed after %u grains, %u pulls (%u source frames), %u catch-ups (%u frames)\n",
            (unsigned)device->id, (unsigned)m.taken, (unsigned)m.pulls, (unsigned)m.pulled_src, (unsigned)m.catchups,
            (unsigned)m.catchup_src);
    SDL_DestroyMutex(m.lock);
    SDL_free(m.buf);
    return 1;
}
