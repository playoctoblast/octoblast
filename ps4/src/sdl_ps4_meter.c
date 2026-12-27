/* ps4/src/sdl_ps4_meter.c -- PS4-8 round 8 (package 0108): the PS4 audio METER, rebuilt (docs/v35/PS4-8.md 0g).
 *
 * NOT a source of the app (no CMake target lists it): ps4/patches/sdl_ps4audio_patch.py copies it into the SDL copy as
 * src/audio/ps4/SDL_ps4meter_impl.h (SDL's CMake compiles every C file in src/audio/ps4 on its own) and the patched SDL_audio.c
 * #includes it right before SDL_RunAudio (it needs SDL's audio internals); ps4/tests/audio_meter_test.cpp includes the same
 * file with fakes and drives it on a virtual clock. Only the PS4 build of SDL compiles it.
 *
 * Why a meter at all (0106 console run): the single-player session paces itself on the app's audio queue (emu_session.cpp
 * drain_audio: after each frame it polls, SDL_Delay(1) apart, until the queue is back at 2048 frames). SDL's stock device
 * thread takes 1024 SOURCE frames (31.3 ms of sound) from the app at once right after a 1024-frame port grain returns, so the
 * queue fell in lumps and the frames ran in bursts (0106: 22 % of the presents over 25 ms).
 *
 * Why round 7's meter failed on the console (0107: 28,363 grains, 31,875 meter pulls, 67,422 device catch-ups carrying 92 %
 * of the sound; PACING FAIL; the owner heard crackling). It fed SDL's resampling stream, and SDL 2.0.18's stream
 *   - keeps any put shorter than 512 source frames in a STAGING buffer until 512 frames are there (no output until then),
 *   - holds back another ~512 source frames as resampler padding (1024 in -> ~750 out on a fresh stream),
 *   - truncates every flush to whole output frames (512 in -> 750 out, not 750.9: the stream needs 0.12 % more input than
 *     the port plays; the stock loop hid this by pulling on demand, which also made 0106 run at 59.855 instead of 59.826).
 * Round 7 assumed what it put came out at once (lead 256 port frames). Its 1 ms puts sat in the staging buffer, the device
 * thread found the stream short at most grains and pulled lumps itself (catch-ups), and a grain still short after 8 tries
 * of < 512 frames was replaced by 21 ms of SILENCE (round 7 silenced a short grain whole): the crackle.
 * ps4/tests/audio_meter_test.cpp reproduces all of it with SDL's real stream and the console's measured 2 ms sleep grid
 * (meter pulls ~1 per grain, catch-ups carrying > 90 % of the sound, thousands of short grains): the meter thread did wake;
 * the stream ate its pulls.
 *
 * What (round 8): the meter no longer uses SDL's stream at all.
 *  - Its OWN resampler (Catmull-Rom cubic, 32.32 fixed-point phase, S16 stereo) turns a FIFO of the app's source frames into
 *    exactly one port grain per hand-over. Nothing is staged or truncated: the long-run source consumption is exactly
 *    port frames * 32728 / 48000, so the game runs at the port's clock (the DS rate) with no drift and no lump.
 *  - NO meter thread. The meter TICKS where the app looks at its queue: the patched SDL_LockAudioDevice (the session's
 *    sdl_audio_count / try_push: every poll of its pacing wait, ~2 ms apart on the console) calls ps4m_app_tick() first, and
 *    the device thread ticks before each grain. A tick pulls the app callback up to the port time passed since the last
 *    hand-over plus a lead of PS4M_LEAD_FRAMES. So the queue the session waits on falls with the port's clock at the poll
 *    itself: the wait ends one poll after the queue crossed its floor, every 16.7 ms, with no lump in between.
 *  - The hand-over needs at most grain * 32728 / 48000 + 3 frames; the device's own tick right before it always pulls them,
 *    so a "catch-up" (counted) can only follow a callback that gave fewer frames than asked (it never does: it always fills
 *    its buffer, with silence on an underrun). A grain is therefore always full; short grains are still counted.
 *  - The app tick never waits for the device thread (try-lock): no lock-order inversion with the app holding the device
 *    lock. Lock order everywhere: ps4m_glock (spin) -> m->lock -> device->mixer_lock.
 * Off (SDL's stock loop) when the formats are not S16 stereo on both sides or there is no conversion, or with the hint
 * SDL_PS4_AUDIO_METER=0 (comparison and fall-back).
 */

#define PS4M_LEAD_FRAMES 256       /* port frames pulled ahead of the port time (5.3 ms) */
#define PS4M_FIFO_FRAMES 16384     /* source frames (power of two) */

typedef struct PS4Meter {
    SDL_AudioDevice *device;
    SDL_mutex *lock;            /* the FIFO, the phase and every counter below (lock order: lock, then device->mixer_lock) */
    Uint64 freq;                /* SDL_GetPerformanceFrequency */
    Uint64 t_take;              /* performance counter at the last grain hand-over */
    Uint64 taken;               /* grains handed over to the port */
    Uint64 pulled_src;          /* source frames taken from the app callback (ticks + catch-ups) */
    Uint64 used_src;            /* source frames the resampler moved past (the FIFO's read position) */
    Uint64 phase;               /* 32.32 fixed point: position of the next output frame after used_src - 1 */
    Uint64 step;                /* 32.32 fixed point: source frames per port frame */
    Uint64 app_ticks, app_busy, app_pulls, dev_pulls, catchups, catchup_src, short_grains;
    int grain;                  /* port frames per grain (device->spec.samples) */
    int max_pull;               /* source frames per callback call (callbackspec.samples) */
    double ratio;               /* port frames per source frame (48000 / 32728) */
    Sint16 *buf;                /* one callback's worth (callbackspec.size) */
    Sint16 *fifo;               /* PS4M_FIFO_FRAMES stereo frames, index = absolute source frame & (size - 1) */
} PS4Meter;

static struct {
    volatile Uint64 grains, app_ticks, app_pulls, dev_pulls, pulled_src, catchups, catchup_src, short_grains, app_busy;
    volatile Uint64 t_take;     /* performance counter of the last hand-over (the port clock's anchor for the app) */
    volatile int on, grain, port_freq;
} ps4m_stats;

static SDL_SpinLock ps4m_glock;          /* guards ps4m_active against the device thread's shutdown */
static PS4Meter *ps4m_active = NULL;     /* the metered device (one output device on this console) */

/* For the app (ps4/src/main_ps4.cpp, TEST summary and speed.csv). v[0..12] = on, grains, app ticks, app pulls, device pulls,
   catch-ups, catch-up source frames, short grains, pulled source frames, grain, port Hz, performance counter of the last
   hand-over, app ticks that found the device thread busy. Returns on (1 = the meter runs or ran). */
DECLSPEC int SDLCALL SDL_PS4_AudioMeterRead(Uint64 *v, int n);
DECLSPEC int SDLCALL
SDL_PS4_AudioMeterRead(Uint64 *v, int n)
{
    Uint64 x[13];
    int i;
    x[0] = (Uint64)ps4m_stats.on;
    x[1] = ps4m_stats.grains;
    x[2] = ps4m_stats.app_ticks;
    x[3] = ps4m_stats.app_pulls;
    x[4] = ps4m_stats.dev_pulls;
    x[5] = ps4m_stats.catchups;
    x[6] = ps4m_stats.catchup_src;
    x[7] = ps4m_stats.short_grains;
    x[8] = ps4m_stats.pulled_src;
    x[9] = (Uint64)ps4m_stats.grain;
    x[10] = (Uint64)ps4m_stats.port_freq;
    x[11] = ps4m_stats.t_take;
    x[12] = ps4m_stats.app_busy;
    for (i = 0; i < n && i < 13; ++i) v[i] = x[i];
    return ps4m_stats.on;
}

static void
ps4m_publish(const PS4Meter *m)
{
    ps4m_stats.grains = m->taken;
    ps4m_stats.app_ticks = m->app_ticks;
    ps4m_stats.app_busy = m->app_busy;
    ps4m_stats.app_pulls = m->app_pulls;
    ps4m_stats.dev_pulls = m->dev_pulls;
    ps4m_stats.pulled_src = m->pulled_src;
    ps4m_stats.catchups = m->catchups;
    ps4m_stats.catchup_src = m->catchup_src;
    ps4m_stats.short_grains = m->short_grains;
    ps4m_stats.t_take = m->t_take;
}

/* Take `frames` source frames from the app (silence while paused) into the FIFO. Caller holds m->lock. */
static void
ps4m_pull(PS4Meter *m, int frames)
{
    SDL_AudioDevice *device = m->device;
    const Uint64 room = (Uint64)PS4M_FIFO_FRAMES - 4 - (m->pulled_src - m->used_src);
    if ((Uint64)frames > room) frames = (int)room;   /* never (the lead is a few hundred frames); keeps the FIFO intact */
    while (frames > 0) {
        const int k = frames < m->max_pull ? frames : m->max_pull;
        int i;
        SDL_LockMutex(device->mixer_lock);
        if (SDL_AtomicGet(&device->paused)) {
            SDL_memset(m->buf, 0, (size_t)k * 4);
        } else {
            device->callbackspec.callback(device->callbackspec.userdata, (Uint8 *)m->buf, k * 4);
        }
        SDL_UnlockMutex(device->mixer_lock);
        for (i = 0; i < k; ++i) {
            const Uint64 at = (m->pulled_src + (Uint64)i) & (PS4M_FIFO_FRAMES - 1);
            m->fifo[2 * at] = m->buf[2 * i];
            m->fifo[2 * at + 1] = m->buf[2 * i + 1];
        }
        m->pulled_src += (Uint64)k;
        frames -= k;
    }
}

/* Source frames the next grain needs in the FIFO (from used_src - 1: the cubic's frames -1..+2 around each position). */
static Uint64
ps4m_grain_need(const PS4Meter *m)
{
    return ((m->phase + (Uint64)(m->grain - 1) * m->step) >> 32) + 3;
}

/* One tick at performance counter `now`: pull up to the port time since the last hand-over + the lead. Returns the source
   frames pulled. Caller holds m->lock. */
static int
ps4m_tick(PS4Meter *m, Uint64 now)
{
    double frac, target_src;
    int need = 0;
    frac = m->taken == 0 ? 0.0 :
           (double)(Sint64)(now - m->t_take) * (double)m->device->spec.freq / ((double)m->freq * (double)m->grain);
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    target_src = (((double)m->taken + frac) * (double)m->grain + (double)PS4M_LEAD_FRAMES) / m->ratio + 4.0;
    if (target_src >= (double)m->pulled_src + 1.0) {
        need = (int)(target_src - (double)m->pulled_src);
        ps4m_pull(m, need);
    }
    return need;
}

static Sint16
ps4m_clamp16(float v)
{
    return v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : (Sint16)v;
}

/* The device thread's hand-over at performance counter `now`: its own tick, then exactly one grain resampled from the FIFO
   into `dst` (spec.size bytes, S16 stereo). Returns the bytes written from real source frames (a short grain: the rest is
   silence). Caller holds m->lock. */
static int
ps4m_take(PS4Meter *m, Uint64 now, Uint8 *dst)
{
    Sint16 *out = (Sint16 *)dst;
    const Uint64 mask = PS4M_FIFO_FRAMES - 1;
    Uint64 have, need;
    int i, good;
    if (ps4m_tick(m, now) > 0) ++m->dev_pulls;
    need = ps4m_grain_need(m);
    have = m->pulled_src + 1 - m->used_src;   /* frames from used_src - 1 */
    if (have < need) {   /* a tick fell behind (never expected: see above) */
        const int k = (int)(need - have);
        if (m->taken > 0) {
            ++m->catchups;
            m->catchup_src += (Uint64)k;
        }
        ps4m_pull(m, k);
        have = m->pulled_src + 1 - m->used_src;
    }
    good = m->grain;
    for (i = 0; i < m->grain; ++i) {
        const Uint64 p = m->phase + (Uint64)i * m->step;
        const Uint64 ip = p >> 32;                        /* frames after used_src - 1 */
        const float t = (float)(p & 0xFFFFFFFFu) * (1.0f / 4294967296.0f);
        int c;
        if (ip + 3 > have) {   /* short: the rest of the grain is silence */
            good = i;
            for (; i < m->grain; ++i) out[2 * i] = out[2 * i + 1] = 0;
            break;
        }
        for (c = 0; c < 2; ++c) {
            const Uint64 base = m->used_src - 1 + ip;   /* x0 = frame base, x1 = base + 1 */
            const float xm = (float)m->fifo[2 * ((base - 1) & mask) + c];
            const float x0 = (float)m->fifo[2 * (base & mask) + c];
            const float x1 = (float)m->fifo[2 * ((base + 1) & mask) + c];
            const float x2 = (float)m->fifo[2 * ((base + 2) & mask) + c];
            const float v = x0 + 0.5f * t * (x1 - xm + t * (2.0f * xm - 5.0f * x0 + 4.0f * x1 - x2 + t * (3.0f * (x0 - x1) + x2 - xm)));
            out[2 * i + c] = ps4m_clamp16(v);
        }
    }
    if (good < m->grain) ++m->short_grains;
    {   /* advance past the frames the next grain no longer needs */
        const Uint64 end = m->phase + (Uint64)m->grain * m->step;
        m->used_src += end >> 32;
        m->phase = end & 0xFFFFFFFFu;
    }
    m->t_take = now;
    ++m->taken;
    ps4m_publish(m);
    return good * 4;
}

/* The app thread's tick (called by the patched SDL_LockAudioDevice before it locks): never waits for the device thread. */
static void
ps4m_app_tick(SDL_AudioDevice *device)
{
    PS4Meter *m;
    SDL_AtomicLock(&ps4m_glock);
    m = ps4m_active;
    if (m && m->device == device) {
        if (SDL_TryLockMutex(m->lock) == 0) {
            ++m->app_ticks;
            if (ps4m_tick(m, SDL_GetPerformanceCounter()) > 0) ++m->app_pulls;
            SDL_UnlockMutex(m->lock);
        } else {
            ++m->app_busy;   /* the device thread is pulling or handing over right now: it ticks itself */
        }
    }
    SDL_AtomicUnlock(&ps4m_glock);
}

static int
ps4m_wanted(SDL_AudioDevice *device, const char **why)
{
    const char *h = SDL_GetHint("SDL_PS4_AUDIO_METER");
    if (h && *h == '0') { *why = "hint SDL_PS4_AUDIO_METER=0"; return 0; }
    if (device->stream == NULL) { *why = "no conversion"; return 0; }
    if (device->callbackspec.format != AUDIO_S16SYS || device->spec.format != AUDIO_S16SYS || device->callbackspec.channels != 2 ||
        device->spec.channels != 2) { *why = "not S16 stereo on both sides"; return 0; }
    return 1;
}

static void
ps4m_init(PS4Meter *m, SDL_AudioDevice *device)
{
    SDL_memset(m, 0, sizeof(*m));
    m->device = device;
    m->freq = SDL_GetPerformanceFrequency();
    m->grain = (int)device->spec.samples;
    m->max_pull = (int)device->callbackspec.samples;
    m->ratio = (double)device->spec.freq / (double)device->callbackspec.freq;
    m->step = (((Uint64)device->callbackspec.freq) << 32) / (Uint64)device->spec.freq;
    m->used_src = 1;   /* the first output frame sits on source frame 0 = used_src - 1 + 0: frame -1 of the cubic is 0 */
    m->pulled_src = 1; /* ... a silent frame 0 is in the FIFO (zeroed), the app's first frame is source frame 1 */
}

/* The metered device loop. 0 = not wanted (the caller runs SDL's stock loop); 1 = ran until shutdown. */
static int
ps4m_run(SDL_AudioDevice *device)
{
    PS4Meter *m;
    const char *why = "";
    if (!ps4m_wanted(device, &why)) {
        ps4m_stats.on = 0;
        SDL_Log("PS4 audio meter: off (%s): SDL's stock loop, one %d-frame callback per pass\n", why,
                (int)device->callbackspec.samples);
        return 0;
    }
    m = (PS4Meter *)SDL_malloc(sizeof(PS4Meter));
    if (!m) {
        SDL_Log("PS4 audio meter: no memory: SDL's stock loop\n");
        return 0;
    }
    ps4m_init(m, device);
    m->lock = SDL_CreateMutex();
    m->buf = (Sint16 *)SDL_malloc((size_t)m->max_pull * 4);
    m->fifo = (Sint16 *)SDL_malloc((size_t)PS4M_FIFO_FRAMES * 4);
    if (!m->lock || !m->buf || !m->fifo) {
        if (m->lock) SDL_DestroyMutex(m->lock);
        SDL_free(m->buf);
        SDL_free(m->fifo);
        SDL_free(m);
        SDL_Log("PS4 audio meter: no memory: SDL's stock loop\n");
        return 0;
    }
    SDL_memset(m->fifo, 0, (size_t)PS4M_FIFO_FRAMES * 4);
    ps4m_stats.grains = ps4m_stats.app_ticks = ps4m_stats.app_pulls = ps4m_stats.dev_pulls = ps4m_stats.pulled_src = 0;
    ps4m_stats.catchups = ps4m_stats.catchup_src = ps4m_stats.short_grains = ps4m_stats.app_busy = ps4m_stats.t_take = 0;
    ps4m_stats.grain = m->grain;
    ps4m_stats.port_freq = device->spec.freq;
    ps4m_stats.on = 1;
    SDL_AtomicLock(&ps4m_glock);
    ps4m_active = m;
    SDL_AtomicUnlock(&ps4m_glock);
    SDL_Log("PS4 audio meter: on for device %u (round 8): app %d Hz -> port %d Hz by its own cubic resampler (SDL's stream "
            "unused), grain %d, ticks on the app's queue polls and before each grain, lead %d frames "
            "(hint SDL_PS4_AUDIO_METER=0 = stock)\n", (unsigned)device->id, device->callbackspec.freq, device->spec.freq,
            m->grain, PS4M_LEAD_FRAMES);
    while (!SDL_AtomicGet(&device->shutdown)) {
        Uint8 *data;
        current_audio.impl.BeginLoopIteration(device);
        data = SDL_AtomicGet(&device->enabled) ? current_audio.impl.GetDeviceBuf(device) : NULL;
        SDL_LockMutex(m->lock);
        (void)ps4m_take(m, SDL_GetPerformanceCounter(), data ? data : device->work_buffer);
        SDL_UnlockMutex(m->lock);
        if (data == NULL) {   /* device is having issues: wait as long as the grain would have played (stock) */
            SDL_Delay(((device->spec.samples * 1000) / device->spec.freq));
        } else {
            current_audio.impl.PlayDevice(device);
            current_audio.impl.WaitDevice(device);
        }
        if ((m->taken % 2813) == 0) {   /* about once a minute (as PS4AUD_PlayDevice's progress line) */
            SDL_Log("PS4 audio meter: %u grains, %u app ticks (%u pulled, %u busy), %u device pulls, %u catch-ups (%u frames), "
                    "%u short grains\n", (unsigned)m->taken, (unsigned)m->app_ticks, (unsigned)m->app_pulls,
                    (unsigned)m->app_busy, (unsigned)m->dev_pulls, (unsigned)m->catchups, (unsigned)m->catchup_src,
                    (unsigned)m->short_grains);
        }
    }
    SDL_AtomicLock(&ps4m_glock);
    ps4m_active = NULL;
    SDL_AtomicUnlock(&ps4m_glock);
    SDL_Log("PS4 audio meter: device %u closed after %u grains, %u app ticks (%u pulled, %u busy), %u device pulls, %u source "
            "frames, %u catch-ups (%u frames), %u short grains\n", (unsigned)device->id, (unsigned)m->taken,
            (unsigned)m->app_ticks, (unsigned)m->app_pulls, (unsigned)m->app_busy, (unsigned)m->dev_pulls,
            (unsigned)m->pulled_src, (unsigned)m->catchups, (unsigned)m->catchup_src, (unsigned)m->short_grains);
    SDL_DestroyMutex(m->lock);
    SDL_free(m->buf);
    SDL_free(m->fifo);
    SDL_free(m);
    return 1;
}
