/* ps4/probes/sdl: SDL test for the console probe. Window (SDL renderer on the PacBrew GLES2/Piglet driver), pad (background
 * colour per button press), a 440 Hz tone at 48 kHz, and a picture path that needs no GL at all.
 * Every line goes to /data/octoblast_test/probe_sdl.log and to klog (sceKernelDebugOutText). The program ends with OPTIONS
 * (PacBrew SDL maps OPTIONS to SDL "back") or after a time limit, so a probe never hangs the console.
 * SDL 2.0.18 API only.
 *
 * History:
 *  PS4-1b: crash-safe steps (state/skip files), exit through sceSystemServiceLoadExec (returning from main reached a
 *          SIGSYS trap in libkernel on 9.00), window-less fallback (pad + tone).
 *  PS4-1c: console run 2 showed SDL_CreateWindow failing in both Piglet variants with "Load libSceComposite failed" /
 *          "[PIG]E-eglGetDisplay - Out of memory!" (Piglet's generic message for a failed platform init). This build logs the
 *          process type, module list and memory numbers, tries an ordered table of Piglet configurations (hint
 *          SDL_PS4_PIGLET_CONFIG of our patched SDL, ps4/patches/sdl_piglet_config.py), and has an sceVideoOut CPU framebuffer
 *          fallback. The Piglet variant "sample" + the pacbrew package profile worked on the console.
 *  PS4-1d: the 01.02 loop hung after "step loop: begin". 01.03 walked a table of crash-safe loop variants with per-frame logs
 *          and a watchdog thread. Console result (9 Nov, OCTT00002 01.03): ANY swap interval 1 (SDL_GL_SetSwapInterval(1) or
 *          eglSwapInterval(display, 1)) blocks forever in the first SDL_RenderPresent; interval 0 works in every variant
 *          (SDL renderer, direct EGL, no event pump, raw glClear) at ~118 fps with present 6-20 us after the first second.
 *          The audio callbacks ran at the right rate (46/s) but the owner heard no tone. The fb variant crashed at its first
 *          sceVideoOutOpen: PRX_NOT_RESOLVED_FUNCTION (libSceVideoOut is NOT in the loaded-module list).
 *  PS4-1e: this build. The renderer is made WITHOUT the vsync flag and the swap interval is 0 everywhere; the walk now measures
 *          the present path the real port will use: own 60 Hz pacing on the TSC clock (sleep + spin, plain usleep, pure spin),
 *          with a streaming 256x384 texture like the NDS screens, and two real-vblank variants (vblank event queue / vblank
 *          status polling of sceVideoOut, both with a timeout so nothing can block). Per second: frame period min/avg/max,
 *          late frames, sleep overshoot; per variant: standard deviation and percentiles. The audio part is a matrix: the SDL
 *          device and DIRECT sceAudioOut ports (MAIN with the system user, MAIN with the real user, BGM, float, pad speaker),
 *          each with a different number of beeps, the port state read back (0 = not connected to any output) and a screen
 *          flash while the tone is supposed to sound. sceVideoOut is loaded with sceSysmoduleLoadModuleInternal(VIDEO_OUT) and
 *          its functions are resolved with sceKernelDlsym (the linked imports stay as a fallback). Review notes: the final
 *          summary lists done/skipped/failed/not-run variants (R1); a step stack keeps the parent step marked while a nested
 *          step runs (R2).
 *  PS4-1f: console run of 01.04 (9 Nov): the picture and pacing are SOLVED (own pacing avg 16667 us, stddev 3-4 us, 0 late; the
 *          sceVideoOut vblank event next to the GL window works; a 256x384 streaming texture is fine; one say() costs ~7 ms).
 *          The owner heard NOTHING. SDL's device played (339 callbacks, paced at 46/s, so its sceAudioOutOutput blocks like a
 *          working port). Every direct variant crashed right after sceAudioOutOpen succeeded; the log shows the crash is the
 *          FIRST call after the open and set-volume, which is sceAudioOutGetPortState (not sceAudioOutOutput: the output thread
 *          was never created). This build resolves every sceAudioOut function with sceKernelDlsym on the loaded libSceAudioOut
 *          (the sceVideoOut method of PS4-1e), logs which names the module exports, calls the three state queries only when
 *          they were found and each in its own crash-safe step, logs "calling X" before every call, logs the first
 *          sceAudioOutOutput returns with their blocking time, tests which user id each port type accepts (open table), has the
 *          pad speaker on port type 4, and runs the audio matrix first, without a GL window if there is none (so the gd
 *          package can play it too). The settled pacing variants are optional now (file probe_sdl.full).
 */
#include <SDL.h>
#include <math.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <pthread.h>
#include <orbis/AudioOut.h>
#include <orbis/Pad.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>

#define BUILD "01.05"
#define LOGDIR "/data/octoblast_test"
#define LOGFILE LOGDIR "/probe_sdl.log"
static FILE* g_log;
static char g_skip[512];

/* PS4-1e round 1 (MF1): on this console one say() costs ~10 ms (klog + file + fflush). A log line inside the timed frame loop
 * therefore stalls the frame and the stall lands in the NEXT period (01.03/01.04 logs: 'fN done' lines 26 ms apart while the
 * sleep was 16 ms). While g_defer is set, say() only formats into a memory buffer (a few us); the buffer is written out by
 * defer_flush() after the loop (or by the watchdog when the main thread is stuck). The frame loop contains NO real log call. */
#define DEFER_MAX (96 * 1024)
static char g_dfbuf[DEFER_MAX];
static volatile size_t g_dlen;
static volatile int g_defer;
static int g_ddropped;
static volatile int g_dflushing;

static void say_now(const char* buf) {
  sceKernelDebugOutText(0, "[probe_sdl] ");
  sceKernelDebugOutText(0, buf);
  sceKernelDebugOutText(0, "\n");
  if (g_log) {
    fputs(buf, g_log);
    fputc('\n', g_log);
    fflush(g_log);
  }
}

static void say(const char* fmt, ...) {
  char buf[640];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (g_defer) {
    size_t n = strlen(buf);
    if (g_dlen + n + 1 < DEFER_MAX) {
      memcpy(g_dfbuf + g_dlen, buf, n);
      g_dfbuf[g_dlen + n] = 0; /* one NUL-terminated record per line */
      g_dlen += n + 1;
    } else {
      ++g_ddropped;
    }
    return;
  }
  say_now(buf);
}

/* write out the deferred lines (main thread, after the loop) */
static void defer_flush(void) {
  g_defer = 0;
  size_t n = g_dlen, o = 0;
  int cnt = 0;
  while (o < n) {
    say_now(g_dfbuf + o);
    o += strlen(g_dfbuf + o) + 1;
    ++cnt;
  }
  g_dlen = 0;
  if (g_ddropped) say("  (%d deferred log lines dropped: buffer full)", g_ddropped);
  g_ddropped = 0;
  (void)cnt;
}

static void slurp(const char* leaf, char* out, size_t n) {
  char p[256];
  snprintf(p, sizeof p, LOGDIR "/%s", leaf);
  out[0] = 0;
  FILE* f = fopen(p, "r");
  if (!f) return;
  size_t k = fread(out, 1, n - 1, f);
  out[k] = 0;
  fclose(f);
}

static void spit(const char* leaf, const char* v, const char* mode) {
  char p[256];
  snprintf(p, sizeof p, LOGDIR "/%s", leaf);
  FILE* f = fopen(p, mode);
  if (!f) return;
  fputs(v, f);
  fflush(f);
  fclose(f);
}

/* Steps are crash-safe: "begin" is logged and recorded BEFORE the step; a step still marked running at the next launch is
 * skipped from then on. PS4-1e (R2): steps nest (a variant contains vo-load, fb-open, ...); a stack keeps the PARENT marked
 * running when a nested step ends, so a crash after a nested step is still attributed to the right step. */
static char g_stk[6][64];
static int g_sp;

static void state_write(void) {
  char st[96];
  if (g_sp > 0) snprintf(st, sizeof st, "running %s\n", g_stk[g_sp - 1]);
  else snprintf(st, sizeof st, "idle\n");
  spit("probe_sdl.state", st, "w");
}

static int step_begin(const char* name) {
  char key[80];
  snprintf(key, sizeof key, "[%s]", name);
  if (strstr(g_skip, key)) {
    say("step %s: SKIPPED (it crashed the previous launch)", name);
    return 0;
  }
  if (g_sp < 6) {
    snprintf(g_stk[g_sp], sizeof g_stk[g_sp], "%s", name);
    ++g_sp;
  }
  state_write();
  say("step %s: begin", name);
  return 1;
}
static void step_end(const char* name, int ok) {
  say("step %s: %s", name, ok ? "ok" : "FAILED (returned an error, no crash)");
  if (g_sp > 0) --g_sp;
  state_write();
}

/* end the process the way homebrew on the console does; never return from main (first run: SIGSYS in libkernel) */
static void finish(int code) {
  say("probe_sdl: ending (code %d), LoadExec exit", code);
  if (g_log) fclose(g_log);
  g_log = NULL;
  spit("probe_sdl.state", "done\n", "w");
  sceSystemServiceLoadExec("exit", NULL);
  for (;;) sceKernelSleep(1);
}

/* ---- numbers: process type, memory, modules ---- */
typedef int32_t (*avail_dmem_fn)(off_t, off_t, size_t, off_t*, size_t*);

static void memsnap(const char* label) {
  size_t flex = 0, dtotal = sceKernelGetDirectMemorySize(), dsz = 0;
  off_t dstart = 0;
  int32_t rf = sceKernelAvailableFlexibleMemorySize((size_t)&flex); /* header declares the argument as size_t; it is the out pointer */
  int32_t rd = ((avail_dmem_fn)sceKernelAvailableDirectMemorySize)(0, (off_t)dtotal, 0, &dstart, &dsz);
  say("mem[%s]: flexible available %llu MB (ret 0x%x), direct total %llu MB, direct available largest block %llu MB at 0x%llx (ret 0x%x)",
      label, (unsigned long long)(flex >> 20), (unsigned)rf, (unsigned long long)(dtotal >> 20),
      (unsigned long long)(dsz >> 20), (unsigned long long)dstart, (unsigned)rd);
}

static void sysinfo(void) {
  OrbisAppInfo ai;
  memset(&ai, 0, sizeof ai);
  int32_t r = sceKernelGetAppInfo(getpid(), &ai);
  say("appinfo: ret 0x%x AppId 0x%x AppType %d TitleId %.10s", (unsigned)r, (unsigned)ai.AppId, (int)ai.AppType, ai.TitleId);
  say("system: neo %d, cpu freq %d Hz, tsc freq %llu, fs sandbox word '%s'", (int)sceKernelIsNeoMode(),
      (int)sceKernelGetCpuFrequency(), (unsigned long long)sceKernelGetTscFrequency(), sceKernelGetFsSandboxRandomWord());
  memsnap("start");
}

static void list_modules(void) {
  OrbisKernelModule h[256];
  size_t n = 0;
  memset(h, 0, sizeof h);
  int32_t r = sceKernelGetModuleList(h, 256, &n);
  say("modules: ret 0x%x, %zu loaded", (unsigned)r, n);
  char line[600];
  line[0] = 0;
  for (size_t i = 0; i < n && i < 256; ++i) {
    OrbisKernelModuleInfo mi;
    memset(&mi, 0, sizeof mi);
    mi.size = sizeof mi;
    if (sceKernelGetModuleInfo(h[i], &mi) != 0) continue;
    if (strlen(line) + strlen(mi.name) + 3 > 480) {
      say("modules: %s", line);
      line[0] = 0;
    }
    strcat(line, mi.name);
    strcat(line, " ");
  }
  if (line[0]) say("modules: %s", line);
}

/* how much plain malloc gives (touches every page; the step is crash-safe because it runs last and is state-tracked) */
static void memtest(void) {
  enum { CH = 32, MAXCH = 40 }; /* up to 1280 MB */
  void* p[MAXCH];
  int n = 0;
  for (; n < MAXCH; ++n) {
    p[n] = malloc((size_t)CH << 20);
    if (!p[n]) break;
    memset(p[n], 0x5a, (size_t)CH << 20);
  }
  say("memtest: malloc gave %d x %d MB = %d MB (limit of the test is %d MB)", n, (int)CH, n * (int)CH, (int)CH * (int)MAXCH);
  for (int i = 0; i < n; ++i) free(p[i]);
}

/* ---- clocks: SDL_GetTicks, sceKernelGetProcessTime and the TSC (all three agreed on the console) ---- */
static SDL_AudioDeviceID ad_g;
static uint64_t g_tsc0, g_tscfreq;
static double tsc_us(void) { return (double)(sceKernelReadTsc() - g_tsc0) * 1e6 / (double)g_tscfreq; }

/* ---- progress marks and the watchdog thread ---- */
static volatile const char* g_where = "init";   /* what the main thread is about to call */
static volatile uint64_t g_where_tsc;           /* raw TSC at that moment */
static volatile const char* g_vname = "-";
static volatile int g_wd_on;                    /* the watchdog only judges while a variant runs */
static volatile int g_frame;
static volatile uint32_t g_acb;                 /* SDL audio callbacks so far */
static volatile uint32_t g_dcb;                 /* direct sceAudioOut outputs so far */
static volatile int g_quit;                     /* OPTIONS seen */
static int g_logfd = -1;
#define WHERE(s) do { g_where = (s); g_where_tsc = sceKernelReadTsc(); } while (0)

static void tsay(const char* tag, const char* fmt, ...) { /* thread-safe, no stdio: one write() per line */
  char buf[600];
  int n = snprintf(buf, sizeof buf, "[%s] ", tag);
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf + n, sizeof buf - (size_t)n - 2, fmt, ap);
  va_end(ap);
  sceKernelDebugOutText(0, "[probe_sdl] ");
  sceKernelDebugOutText(0, buf);
  sceKernelDebugOutText(0, "\n");
  size_t len = strlen(buf);
  buf[len++] = '\n';
  if (g_logfd >= 0) (void)!write(g_logfd, buf, len);
}
#define wd_say(...) tsay("wd", __VA_ARGS__)

static int32_t g_padh = -1;
static int32_t g_userid = -1;
static uint32_t g_pad_prev;
static int g_touch_lines;

static void pad_init(void) {
  int32_t uid = -1;
  int r = sceUserServiceGetInitialUser(&uid);
  g_userid = uid;
  g_padh = scePadGetHandle(uid, 0, 0);
  say("pad direct: initial user ret 0x%x id 0x%x, scePadGetHandle -> %d", (unsigned)r, (unsigned)uid, (int)g_padh);
  if (g_padh < 0) {
    int32_t h = scePadOpen(uid, 0, 0, NULL);
    say("pad direct: scePadOpen -> 0x%x", (unsigned)h);
    if (h > 0) g_padh = h;
  }
}

static const char* const kBtn[] = {"?0", "L3", "R3", "OPTIONS", "UP", "RIGHT", "DOWN", "LEFT", "L2", "R2", "L1", "R1",
                                   "TRIANGLE", "CIRCLE", "CROSS", "SQUARE", "?16", "?17", "?18", "?19", "TOUCHPAD"};

static void btn_names(uint32_t m, char* out, size_t n) {
  out[0] = 0;
  for (int i = 1; i < 21; ++i)
    if ((m >> i) & 1u) {
      if (out[0]) strncat(out, "+", n - strlen(out) - 1);
      strncat(out, kBtn[i], n - strlen(out) - 1);
    }
  if (!out[0]) snprintf(out, n, "none");
}

/* scePadReadState straight from libScePad (the handle SDL opened): works without the SDL event pump, and gives the touch pad.
 * Returns 1 when OPTIONS went down. rgb/tx/ty are updated for the picture. */
static int pad_poll(const char* tag, int* r, int* g, int* b, int* tx, int* ty, int w, int h, int logit) {
  static int rets;
  if (g_padh < 0) return 0;
  OrbisPadData d;
  memset(&d, 0, sizeof d);
  int32_t rc = scePadReadState(g_padh, &d);
  if (rets < 3 && logit) {
    say("pad direct[%s]: scePadReadState -> 0x%x, connected %d, buttons 0x%x, fingers %d", tag, (unsigned)rc, (int)d.connected,
        (unsigned)d.buttons, (int)d.touch.fingers);
    ++rets;
  }
  if (rc != 0) return 0;
  int opt = 0;
  uint32_t cur = d.buttons;
  if (cur != g_pad_prev) {
    char nm[160];
    btn_names(cur, nm, sizeof nm);
    if (logit) say("pad direct[%s]: buttons 0x%05x (%s)", tag, (unsigned)cur, nm);
    if ((cur & ORBIS_PAD_BUTTON_OPTIONS) && !(g_pad_prev & ORBIS_PAD_BUTTON_OPTIONS)) opt = 1;
    if (cur) {
      *r = (int)((cur * 53u) & 255u);
      *g = (int)((cur * 97u) & 255u);
      *b = (int)((cur * 29u) & 255u);
    }
    g_pad_prev = cur;
  }
  if (d.touch.fingers > 0) {
    int x = d.touch.touch[0].x, y = d.touch.touch[0].y;
    *tx = x * w / 1920;
    *ty = y * h / 942;
    static int lx = -999, ly = -999;
    if (logit && g_touch_lines < 40 && (abs(x - lx) > 150 || abs(y - ly) > 150)) {
      say("pad direct[%s]: touch finger0 %d,%d (fingers %d)", tag, x, y, (int)d.touch.fingers);
      lx = x;
      ly = y;
      ++g_touch_lines;
    }
  }
  return opt;
}

static void* wd_main(void* arg) {
  (void)arg;
  double next_alive = 5e6, last_stuck = 0;
  int exit_tries = 0;
  double exit_at = 0;
  uint32_t acb_mark = 0;
  wd_say("watchdog thread started");
  for (;;) {
    sceKernelUsleep(100000);
    double now = tsc_us();
    double since = (double)(sceKernelReadTsc() - g_where_tsc) * 1e6 / (double)g_tscfreq;
    if (now >= next_alive) {
      next_alive = now + 5e6;
      wd_say("alive: variant %s, main at '%s' (%.1f s), frame %d, ticks %u, proc %llu us, tsc %.0f us, audio cbs %u, direct outputs %u", g_vname,
             g_where, since / 1e6, g_frame, (unsigned)SDL_GetTicks(), (unsigned long long)sceKernelGetProcessTime(), now, (unsigned)g_acb,
             (unsigned)g_dcb);
    }
    if (!g_wd_on) { last_stuck = 0; exit_tries = 0; continue; }
    if (since >= 3e6) {
      if (now - last_stuck >= 2e6) {
        last_stuck = now;
        wd_say("STUCK: main thread has been in '%s' for %.1f s (variant %s, frame %d); audio callbacks %u (%+d since the last report)",
               g_where, since / 1e6, g_vname, g_frame, (unsigned)g_acb, (int)((uint32_t)g_acb - acb_mark));
        acb_mark = g_acb;
        if (g_defer && g_dlen && !g_dflushing) { /* main is stuck inside the loop: its deferred lines would be lost, write them from here */
          g_dflushing = 1;
          size_t n = g_dlen, o = 0;
          wd_say("deferred main-thread lines (the loop was stuck, %u bytes):", (unsigned)n);
          while (o < n) { wd_say("  d: %s", g_dfbuf + o); o += strlen(g_dfbuf + o) + 1; }
        }
      }
      /* OPTIONS still works while the main thread is stuck: read the pad from here */
      static uint32_t wprev;
      OrbisPadData d;
      memset(&d, 0, sizeof d);
      if (g_padh >= 0 && scePadReadState(g_padh, &d) == 0) {
        if ((d.buttons & ORBIS_PAD_BUTTON_OPTIONS) && !(wprev & ORBIS_PAD_BUTTON_OPTIONS)) {
          wd_say("OPTIONS seen while stuck: leaving through LoadExec");
          exit_at = now - 1;
          exit_tries = 1;
          sceSystemServiceLoadExec("exit", NULL);
        }
        wprev = d.buttons;
      }
      if (since >= 12e6 && now >= exit_at && exit_tries < 3) {
        ++exit_tries;
        exit_at = now + 4e6;
        wd_say("STUCK for %.1f s: leaving through sceSystemServiceLoadExec(exit), try %d (the state file keeps 'running %s', the next launch skips it)",
               since / 1e6, exit_tries, g_vname);
        sceSystemServiceLoadExec("exit", NULL);
        wd_say("LoadExec returned (the process is still alive; press the PS button)");
      }
    }
  }
  return NULL;
}

static void start_watchdog(void) {
  pthread_t t;
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_attr_setstacksize(&at, 256 * 1024);
  int rc = pthread_create(&t, &at, wd_main, NULL);
  say("watchdog: pthread_create -> %d", rc);
}

/* ---- sceVideoOut (PS4-1e): module load + dlsym, the linked imports only as a fallback ----
 * 01.03 crashed at the first sceVideoOutOpen with PRX_NOT_RESOLVED_FUNCTION: libSceVideoOut.sprx is not in the module list of
 * a process that only links -lSceVideoOut (the list of that run has libSceAudioOut, libScePad, libSceUserService ... but neither
 * libSceVideoOut nor libSceSysUtil). The OpenOrbis net_http/piglet samples load such system modules explicitly with
 * sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_*); VIDEO_OUT is 0x80000022. Prototypes declared here with asm labels
 * so that no code ever takes the ADDRESS of an imported function (that would be a load-time relocation) and the header's
 * void-returning declarations do not matter. */
extern int32_t blt_sysmod_load_internal(uint32_t id) __asm__("sceSysmoduleLoadModuleInternal");
extern int32_t blt_vo_add_vblank(OrbisKernelEqueue q, int32_t h, void* ud) __asm__("sceVideoOutAddVblankEvent");
extern int32_t blt_vo_get_vblank(int32_t h, void* st) __asm__("sceVideoOutGetVblankStatus");

static int32_t plt_Open(int32_t u, int32_t t, int32_t i, const void* p) { return sceVideoOutOpen(u, t, i, p); }
static int32_t plt_Close(int32_t h) { return sceVideoOutClose(h); }
static int32_t plt_AddFlipEvent(OrbisKernelEqueue q, int32_t h, void* ud) { return sceVideoOutAddFlipEvent(q, h, ud); }
static int32_t plt_AddVblankEvent(OrbisKernelEqueue q, int32_t h, void* ud) { return blt_vo_add_vblank(q, h, ud); }
static int32_t plt_GetVblankStatus(int32_t h, void* st) { return blt_vo_get_vblank(h, st); }
static void plt_SetBufferAttribute(void* a, uint32_t f, uint32_t t, uint32_t as, uint32_t w, uint32_t hh, uint32_t p) {
  sceVideoOutSetBufferAttribute(a, f, t, as, w, hh, p);
}
static int32_t plt_RegisterBuffers(int32_t h, int32_t s, void* const* b, int32_t n, const OrbisVideoOutBufferAttribute* a) {
  return sceVideoOutRegisterBuffers(h, s, b, n, a);
}
static int32_t plt_SetFlipRate(int32_t h, int32_t r) { return sceVideoOutSetFlipRate(h, r); }
static int32_t plt_SubmitFlip(int32_t h, int32_t i, uint32_t m, int64_t a) { return sceVideoOutSubmitFlip(h, i, m, a); }
static int32_t plt_GetFlipStatus(int32_t h, OrbisVideoOutFlipStatus* s) { return sceVideoOutGetFlipStatus(h, s); }

static struct {
  int ok;
  int32_t (*Open)(int32_t, int32_t, int32_t, const void*);
  int32_t (*Close)(int32_t);
  int32_t (*AddFlipEvent)(OrbisKernelEqueue, int32_t, void*);
  int32_t (*AddVblankEvent)(OrbisKernelEqueue, int32_t, void*);
  int32_t (*GetVblankStatus)(int32_t, void*);
  void (*SetBufferAttribute)(void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
  int32_t (*RegisterBuffers)(int32_t, int32_t, void* const*, int32_t, const OrbisVideoOutBufferAttribute*);
  int32_t (*SetFlipRate)(int32_t, int32_t);
  int32_t (*SubmitFlip)(int32_t, int32_t, uint32_t, int64_t);
  int32_t (*GetFlipStatus)(int32_t, OrbisVideoOutFlipStatus*);
} g_vo;
static int g_vo_state; /* 0 not tried, 1 ok, 2 unavailable */

/* handle of the loaded module whose name starts with <prefix> (0 = none) */
static uint32_t mod_find(const char* prefix, char* nm, size_t n) {
  OrbisKernelModule h[256];
  size_t cnt = 0;
  memset(h, 0, sizeof h);
  if (sceKernelGetModuleList(h, 256, &cnt) != 0) return 0;
  for (size_t i = 0; i < cnt && i < 256; ++i) {
    OrbisKernelModuleInfo mi;
    memset(&mi, 0, sizeof mi);
    mi.size = sizeof mi;
    if (sceKernelGetModuleInfo(h[i], &mi) != 0) continue;
    if (strncmp(mi.name, prefix, strlen(prefix)) == 0) {
      snprintf(nm, n, "%s", mi.name);
      return (uint32_t)h[i];
    }
  }
  return 0;
}
static uint32_t vo_find_module(char* nm, size_t n) { return mod_find("libSceVideoOut", nm, n); }

/* one exported function of a loaded module through sceKernelDlsym (NULL = module not loaded or name not exported) */
static void* mod_sym(const char* prefix, const char* name) {
  char nm[300];
  uint32_t m = mod_find(prefix, nm, sizeof nm);
  void* p = NULL;
  if (!m || sceKernelDlsym((int32_t)m, name, &p) != 0) return NULL;
  return p;
}

#define VO_RES(field, sym, plt, napi, nplt)                                                  \
  do {                                                                                        \
    void* p_ = NULL;                                                                          \
    int rc_ = sceKernelDlsym((int32_t)mod, sym, &p_);                                         \
    if (rc_ == 0 && p_) { g_vo.field = (__typeof__(g_vo.field))p_; ++(napi); say("  vo: " sym " dlsym -> %p", p_); } \
    else { g_vo.field = plt; ++(nplt); say("  vo: " sym " dlsym failed (0x%x): the linked import is used", (unsigned)rc_); } \
  } while (0)

static int vo_load(void) {
  char nm[300];
  nm[0] = 0;
  int32_t r = blt_sysmod_load_internal(0x80000022u);
  say("vo: sceSysmoduleLoadModuleInternal(INTERNAL_VIDEO_OUT 0x80000022) -> 0x%x", (unsigned)r);
  uint32_t mod = vo_find_module(nm, sizeof nm);
  if (!mod) {
    char p[300];
    snprintf(p, sizeof p, "/%s/common/lib/libSceVideoOut.sprx", sceKernelGetFsSandboxRandomWord());
    uint32_t m = (uint32_t)sceKernelLoadStartModule(p, 0, NULL, 0, NULL, NULL);
    say("vo: sceKernelLoadStartModule(%s) -> 0x%x", p, (unsigned)m);
    mod = vo_find_module(nm, sizeof nm);
  }
  if (!mod) {
    uint32_t m = (uint32_t)sceKernelLoadStartModule("/system/common/lib/libSceVideoOut.sprx", 0, NULL, 0, NULL, NULL);
    say("vo: sceKernelLoadStartModule(/system/common/lib/libSceVideoOut.sprx) -> 0x%x", (unsigned)m);
    mod = vo_find_module(nm, sizeof nm);
  }
  if (!mod) {
    say("vo: libSceVideoOut is NOT in the module list after the loads: no sceVideoOut path (variants that need it are skipped)");
    list_modules();
    return 0;
  }
  say("vo: module '%s' handle 0x%x is loaded", nm, (unsigned)mod);
  int napi = 0, nplt = 0;
  VO_RES(Open, "sceVideoOutOpen", plt_Open, napi, nplt);
  VO_RES(Close, "sceVideoOutClose", plt_Close, napi, nplt);
  VO_RES(AddFlipEvent, "sceVideoOutAddFlipEvent", plt_AddFlipEvent, napi, nplt);
  VO_RES(AddVblankEvent, "sceVideoOutAddVblankEvent", plt_AddVblankEvent, napi, nplt);
  VO_RES(GetVblankStatus, "sceVideoOutGetVblankStatus", plt_GetVblankStatus, napi, nplt);
  VO_RES(SetBufferAttribute, "sceVideoOutSetBufferAttribute", plt_SetBufferAttribute, napi, nplt);
  VO_RES(RegisterBuffers, "sceVideoOutRegisterBuffers", plt_RegisterBuffers, napi, nplt);
  VO_RES(SetFlipRate, "sceVideoOutSetFlipRate", plt_SetFlipRate, napi, nplt);
  VO_RES(SubmitFlip, "sceVideoOutSubmitFlip", plt_SubmitFlip, napi, nplt);
  VO_RES(GetFlipStatus, "sceVideoOutGetFlipStatus", plt_GetFlipStatus, napi, nplt);
  say("vo: %d functions through sceKernelDlsym, %d through the linked imports", napi, nplt);
  g_vo.ok = 1;
  return 1;
}

static int vo_ensure(void) {
  if (g_vo_state == 0) {
    g_vo_state = 2;
    if (step_begin("vo-load")) {
      WHERE("vo-load");
      int ok = vo_load();
      step_end("vo-load", ok);
      if (ok) g_vo_state = 1;
    } else {
      say("vo: the module load crashed before: sceVideoOut variants are skipped");
    }
  }
  return g_vo_state == 1;
}

/* ---- sceVideoOut fallback (no GL, no Piglet): CPU framebuffer, OpenOrbis samples/graphics method ---- */
#define FB_W 1920
#define FB_H 1080
#define FB_N 2
static struct {
  int video;
  OrbisKernelEqueue q;
  void* mem;
  off_t off;
  size_t size;
  uint32_t* buf[FB_N];
  int cur;
  int64_t frame;
} g_fb;

static int fb_open(void) {
  int rc;
  g_fb.video = g_vo.Open(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, 0);
  say("fb: sceVideoOutOpen -> %d", g_fb.video);
  if (g_fb.video < 0) return 0;
  rc = sceKernelCreateEqueue(&g_fb.q, "probe flip queue");
  say("fb: sceKernelCreateEqueue -> 0x%x", (unsigned)rc);
  if (rc < 0) return 0;
  rc = g_vo.AddFlipEvent(g_fb.q, g_fb.video, 0);
  say("fb: sceVideoOutAddFlipEvent -> 0x%x", (unsigned)rc);
  size_t align = 0x200000, want = (size_t)FB_W * FB_H * 4 * FB_N;
  g_fb.size = (want + align - 1) / align * align;
  rc = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), g_fb.size, align, 3, &g_fb.off);
  say("fb: sceKernelAllocateDirectMemory(%llu MB) -> 0x%x, offset 0x%llx", (unsigned long long)(g_fb.size >> 20), (unsigned)rc,
      (unsigned long long)g_fb.off);
  if (rc < 0) return 0;
  rc = sceKernelMapDirectMemory(&g_fb.mem, g_fb.size, 0x33, 0, g_fb.off, align);
  say("fb: sceKernelMapDirectMemory -> 0x%x, address %p", (unsigned)rc, g_fb.mem);
  if (rc < 0) return 0;
  for (int i = 0; i < FB_N; ++i) g_fb.buf[i] = (uint32_t*)((char*)g_fb.mem + (size_t)i * FB_W * FB_H * 4);
  OrbisVideoOutBufferAttribute attr;
  memset(&attr, 0, sizeof attr);
  g_vo.SetBufferAttribute(&attr, 0x80000000, 1, 0, FB_W, FB_H, FB_W);
  void* ptrs[FB_N] = {g_fb.buf[0], g_fb.buf[1]};
  rc = g_vo.RegisterBuffers(g_fb.video, 0, ptrs, FB_N, &attr);
  say("fb: sceVideoOutRegisterBuffers -> 0x%x", (unsigned)rc);
  if (rc != 0) return 0;
  g_vo.SetFlipRate(g_fb.video, 0);
  g_fb.cur = 0;
  g_fb.frame = 0;
  return 1;
}

static void fb_rect(uint32_t* b, int x0, int y0, int w, int h, int r, int g, int bl) {
  uint32_t px = 0x80000000u + ((uint32_t)r << 16) + ((uint32_t)g << 8) + (uint32_t)bl;
  if (x0 < 0) { w += x0; x0 = 0; }
  if (y0 < 0) { h += y0; y0 = 0; }
  if (x0 + w > FB_W) w = FB_W - x0;
  if (y0 + h > FB_H) h = FB_H - y0;
  for (int y = y0; y < y0 + h; ++y) {
    uint32_t* row = b + (size_t)y * FB_W;
    for (int x = x0; x < x0 + w; ++x) row[x] = px;
  }
}

static void fb_present(void) {
  g_vo.SubmitFlip(g_fb.video, g_fb.cur, ORBIS_VIDEO_OUT_FLIP_VSYNC, g_fb.frame);
  for (;;) {
    OrbisVideoOutFlipStatus fs;
    g_vo.GetFlipStatus(g_fb.video, &fs);
    if (fs.flipArg == g_fb.frame) break;
    OrbisKernelEvent ev;
    int cnt = 0;
    OrbisKernelUseconds to = 100000; /* never wait forever: a missing flip event must not hang the probe */
    if (sceKernelWaitEqueue(g_fb.q, &ev, 1, &cnt, &to) != 0) break;
  }
  g_fb.frame++;
  g_fb.cur = (g_fb.cur + 1) % FB_N;
}

/* ---- real vblank while the GL window is up (variants p-vbl-eq, p-vbl-poll) ---- */
static struct {
  int ok;
  int video;
  OrbisKernelEqueue q;
  uint64_t last;
} g_vb;

static int vb_open(void) {
  if (g_vb.ok) return 1;
  if (!g_vo.ok) return 0;
  g_vb.video = g_vo.Open(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, 0);
  say("vb: sceVideoOutOpen (next to the GL window) -> %d", g_vb.video);
  if (g_vb.video < 0) return 0;
  int rc = sceKernelCreateEqueue(&g_vb.q, "probe vblank queue");
  say("vb: sceKernelCreateEqueue -> 0x%x", (unsigned)rc);
  if (rc < 0) return 0;
  rc = g_vo.AddVblankEvent(g_vb.q, g_vb.video, NULL);
  say("vb: sceVideoOutAddVblankEvent -> 0x%x", (unsigned)rc);
  uint64_t st[8];
  memset(st, 0, sizeof st);
  rc = g_vo.GetVblankStatus(g_vb.video, st);
  say("vb: sceVideoOutGetVblankStatus -> 0x%x: count %llu, processTime %llu, tsc %llu (%llx %llx)", (unsigned)rc, (unsigned long long)st[0],
      (unsigned long long)st[1], (unsigned long long)st[2], (unsigned long long)st[3], (unsigned long long)st[4]);
  g_vb.last = st[0];
  g_vb.ok = 1; /* the event queue may work even if the status call does not */
  return 1;
}

static void vb_close(void) {
  if (g_vb.ok && g_vo.ok && g_vo.Close) {
    say("vb: calling sceVideoOutClose(handle %d)", g_vb.video);
    int rc = g_vo.Close(g_vb.video);
    say("vb: sceVideoOutClose -> 0x%x", (unsigned)rc);
    rc = sceKernelDeleteEqueue(g_vb.q);
    say("vb: sceKernelDeleteEqueue -> 0x%x", (unsigned)rc);
  }
  g_vb.ok = 0;
}

/* ---- tone generator (PS4-1e): n beeps of 0.25 s with 0.25 s pauses, then 1 s of silence, repeated. The beep count says which
 * variant is playing; the screen flashes while the tone is supposed to sound. ---- */
static volatile int g_beeps = 1;
static volatile int g_tone_on;
static volatile int g_peak;

static void gen_tone(void* out, int frames, int ch, int isfloat, uint64_t* pos) {
  int n = g_beeps;
  double cyc = n * 0.5 + 1.0;
  int on = 0, pk = 0;
  for (int i = 0; i < frames; ++i) {
    double t = (double)(*pos + (uint64_t)i) / 48000.0;
    double c = fmod(t, cyc), a = 0.0;
    if (c < n * 0.5) {
      double in = fmod(c, 0.5);
      if (in < 0.25) {
        a = 1.0;
        if (in < 0.005) a = in / 0.005;
        else if (in > 0.245) a = (0.25 - in) / 0.005;
      }
    }
    if (a > 0.0) on = 1;
    double s = sin(2.0 * M_PI * 440.0 * t) * a * 0.30;
    if (isfloat) {
      float* f = (float*)out;
      for (int k = 0; k < ch; ++k) f[i * ch + k] = (float)s;
      int pv = abs((int)(s * 32767.0)); /* RV3: the float variant used to report peak 0 */
      if (pv > pk) pk = pv;
    } else {
      int16_t v = (int16_t)(s * 32767.0);
      int16_t* p = (int16_t*)out;
      for (int k = 0; k < ch; ++k) p[i * ch + k] = v;
      if (abs(v) > pk) pk = abs(v);
    }
  }
  *pos += (uint64_t)frames;
  g_tone_on = on;
  if (pk > g_peak) g_peak = pk;
}

static uint64_t g_sdl_pos;
static double g_cbt[16]; /* PS4-1f: time of the first callbacks: ~21333 us apart = SDL's sceAudioOutOutput blocks like a working port */
static volatile int g_cbn;
static void audio_cb(void* user, Uint8* stream, int len) {
  (void)user;
  int cn = g_cbn;
  if (cn < 16) { g_cbt[cn] = tsc_us(); g_cbn = cn + 1; }
  ++g_acb;
  gen_tone(stream, len / 4, 2, 0, &g_sdl_pos);
}

/* ---- sceAudioOut (PS4-1f): every function resolved with sceKernelDlsym on the loaded libSceAudioOut, like sceVideoOut in PS4-1e ----
 * 01.04: every direct variant crashed right after sceAudioOutOpen (+ SetVolume) returned. The next call was
 * sceAudioOutGetPortState (the output thread, which calls sceAudioOutOutput, was never created: its pthread_create line is
 * missing), so the suspect is that one import (the 01.04 module list HAS libSceAudioOut.sprx, and SDL's own sceAudioOutOutput
 * is paced at 46 callbacks/s, so Open/Output/Close are fine). A name that the module does not export stays NULL here and is
 * never called; the three state queries also run in their own crash-safe step. Nothing takes the address of an import. */
static int32_t plt_ao_Open(int32_t u, int32_t p, int32_t i, uint32_t len, uint32_t rate, uint32_t fmt) {
  return sceAudioOutOpen(u, (enum OrbisAudioOutPort)p, i, len, rate, fmt);
}
static int32_t plt_ao_Close(int32_t h) { return sceAudioOutClose(h); }
static int32_t plt_ao_Output(int32_t h, const void* b) { return sceAudioOutOutput(h, b); }
static int32_t plt_ao_SetVolume(int32_t h, int32_t f, int32_t* v) { return sceAudioOutSetVolume(h, f, v); }

static struct {
  int ok;
  int32_t (*Open)(int32_t, int32_t, int32_t, uint32_t, uint32_t, uint32_t);
  int32_t (*Close)(int32_t);
  int32_t (*Output)(int32_t, const void*);
  int32_t (*SetVolume)(int32_t, int32_t, int32_t*);
  int32_t (*GetPortState)(int32_t, void*);           /* NULL = not exported: never called */
  int32_t (*GetSystemState)(void*);                  /* NULL = not exported */
  int32_t (*GetLastOutputTime)(int32_t, uint64_t*);  /* NULL = not exported */
} g_ao;
static int g_ao_state; /* 0 not tried, 1 ok, 2 unavailable */

/* the exports of the stub libSceAudioOut.so (what the toolchain thinks the module has): which of them the console module really has */
static const char* const kAoNames[] = {
    "sceAudioOutInit", "sceAudioOutOpen", "sceAudioOutClose", "sceAudioOutOutput", "sceAudioOutOutputs", "sceAudioOutSetVolume",
    "sceAudioOutGetPortState", "sceAudioOutGetSystemState", "sceAudioOutGetLastOutputTime", "sceAudioOutGetInfo",
    "sceAudioOutGetInfoOpenNum", "sceAudioOutGetHandleStatusInfo", "sceAudioOutOpenEx", "sceAudioOutPtOpen", "sceAudioOutPtClose",
    "sceAudioOutPtGetLastOutputTime", "sceAudioOutSetMixLevelPadSpk", "sceAudioOutSetMainOutput", "sceAudioOutSetConnections",
    "sceAudioOutSetPortConnections", "sceAudioOutSetPortStatuses", "sceAudioOutSetVolumeDown", "sceAudioOutSetHeadphoneOutMode",
    "sceAudioOutSetJediJackVolume", "sceAudioOutSetJediSpkVolume", "sceAudioOutSetUsbVolume", "sceAudioOutSuspendResume",
    "sceAudioOutSysGetSystemInfo", "sceAudioOutSysConfigureOutputMode", "sceAudioOutExGetSystemInfo", "sceAudioOutExConfigureOutputMode",
    "sceAudioOutMasteringInit", "sceAudioOutMasteringGetState", "sceAudioOutMasteringSetParam", "sceAudioOutMasteringTerm",
    "sceAudioOutA3dInit", "sceAudioOutA3dControl", "sceAudioOutA3dExit", "sceAudioOutMbusInit", "sceAudioOutChangeAppModuleState",
    "sceAudioOutSystemControlGet", "sceAudioOutSystemControlSet", "sceAudioOutGetFocusEnablePid",
    "sceAudioOutAttachToApplicationByPid", "sceAudioOutDetachFromApplicationByPid", "sceAudioOutStartSharePlay",
    "sceAudioOutStopSharePlay", "sceAudioOutStartAuxBroadcast", "sceAudioOutStopAuxBroadcast",
};

#define AO_RES(field, sym, plt, napi, nplt)                                                                         \
  do {                                                                                                               \
    void* p_ = NULL;                                                                                                 \
    int rc_ = sceKernelDlsym((int32_t)mod, sym, &p_);                                                                \
    if (rc_ == 0 && p_) { g_ao.field = (__typeof__(g_ao.field))p_; ++(napi); say("  ao: " sym " dlsym -> %p", p_); } \
    else { g_ao.field = plt; ++(nplt); say("  ao: " sym " dlsym FAILED (0x%x): the linked import is used", (unsigned)rc_); } \
  } while (0)
#define AO_OPT(field, sym)                                                                                           \
  do {                                                                                                               \
    void* p_ = NULL;                                                                                                 \
    int rc_ = sceKernelDlsym((int32_t)mod, sym, &p_);                                                                \
    if (rc_ == 0 && p_) { g_ao.field = (__typeof__(g_ao.field))p_; say("  ao: " sym " dlsym -> %p", p_); }          \
    else { g_ao.field = NULL; say("  ao: " sym " is NOT EXPORTED by the loaded module (dlsym 0x%x): it is never called", (unsigned)rc_); } \
  } while (0)

static int ao_load(void) {
  char nm[300];
  nm[0] = 0;
  int32_t r = blt_sysmod_load_internal(0x80000001u); /* ORBIS_SYSMODULE_INTERNAL_AUDIOOUT (SDL loaded it already: a non-zero 'already loaded' code is fine) */
  say("ao: sceSysmoduleLoadModuleInternal(INTERNAL_AUDIOOUT 0x80000001) -> 0x%x", (unsigned)r);
  uint32_t mod = mod_find("libSceAudioOut", nm, sizeof nm);
  if (!mod) {
    say("ao: libSceAudioOut is NOT in the module list: no direct sceAudioOut path");
    list_modules();
    return 0;
  }
  say("ao: module '%s' handle 0x%x is loaded", nm, (unsigned)mod);
  int napi = 0, nplt = 0;
  AO_RES(Open, "sceAudioOutOpen", plt_ao_Open, napi, nplt);
  AO_RES(Close, "sceAudioOutClose", plt_ao_Close, napi, nplt);
  AO_RES(Output, "sceAudioOutOutput", plt_ao_Output, napi, nplt);
  AO_RES(SetVolume, "sceAudioOutSetVolume", plt_ao_SetVolume, napi, nplt);
  say("ao: the 4 core functions: %d through sceKernelDlsym, %d through the linked imports", napi, nplt);
  AO_OPT(GetPortState, "sceAudioOutGetPortState");
  AO_OPT(GetSystemState, "sceAudioOutGetSystemState");
  AO_OPT(GetLastOutputTime, "sceAudioOutGetLastOutputTime");
  /* the whole export table of the stub, 2 lines of names: 'x' = found in the loaded module, '-' = not exported there */
  char fnd[700], mis[700];
  fnd[0] = mis[0] = 0;
  int nf = 0, nm_ = 0;
  for (size_t i = 0; i < sizeof kAoNames / sizeof kAoNames[0]; ++i) {
    void* p = NULL;
    int rc = sceKernelDlsym((int32_t)mod, kAoNames[i], &p);
    const char* shortn = kAoNames[i] + 11; /* strip "sceAudioOut" */
    if (rc == 0 && p) {
      ++nf;
      if (strlen(fnd) + strlen(shortn) + 2 < sizeof fnd) { strcat(fnd, shortn); strcat(fnd, " "); }
    } else {
      ++nm_;
      if (strlen(mis) + strlen(shortn) + 2 < sizeof mis) { strcat(mis, shortn); strcat(mis, " "); }
    }
  }
  say("ao: export table of the stub: %d found in the loaded module: %s", nf, fnd);
  say("ao: export table of the stub: %d NOT found: %s", nm_, mis);
  g_ao.ok = 1;
  return 1;
}

static int ao_ensure(void) {
  if (g_ao_state == 0) {
    g_ao_state = 2;
    if (step_begin("ao-load")) {
      WHERE("ao-load");
      int ok = ao_load();
      step_end("ao-load", ok);
      if (ok) g_ao_state = 1;
    } else {
      say("ao: the module load / dlsym step crashed before: no direct sceAudioOut variants");
    }
  }
  return g_ao_state == 1;
}

/* ---- direct sceAudioOut (bypasses SDL's audio driver): the matrix that finds why the SDL tone was silent ---- */
typedef struct {
  const char* id;
  int port;     /* sceAudioOut port type (Sony SDK): 0 MAIN, 1 BGM, 2 VOICE, 3 PERSONAL, 4 PADSPK, 127 AUX (01.04 used 5 for the pad speaker: wrong, RV2) */
  int user_sys; /* 1: user id 0xFF (SYSTEM, what SDL uses), 0: the real initial user */
  int idx_pad;  /* open index: 0, or the scePadGetHandle value (PADSPK) */
  int fmt;      /* 0 S16 mono, 1 S16 stereo, 4 float stereo */
  int ch, bytes, len;
  int setvol;   /* call sceAudioOutSetVolume(0 dB) after the open */
} DAud;
static const DAud kAud[] = {
    {"main-sys", 0, 1, 0, 1, 2, 2, 1024, 0},  /* what SDL does, but with our own call and no SetVolume */
    {"main-vol", 0, 1, 0, 1, 2, 2, 1024, 1},  /* + sceAudioOutSetVolume 0 dB on both channels */
    {"main-256", 0, 1, 0, 1, 2, 2, 256, 1},   /* grain 256, what the Sony samples use */
    {"bgm", 1, 1, 0, 1, 2, 2, 1024, 1},       /* BGM port */
    {"float", 0, 1, 0, 4, 2, 4, 1024, 1},     /* float stereo on MAIN */
    {"padspk0", 4, 0, 0, 0, 1, 2, 256, 1},    /* controller speaker: port type 4, real user, index 0, mono, 256 grains */
    {"padspkh", 4, 0, 1, 0, 1, 2, 256, 1},    /* same with index = pad handle */
};
#define NAUD ((int)(sizeof kAud / sizeof kAud[0]))

static volatile int g_dstop;
static volatile int g_dlastret;
static int32_t g_dh = -1;
static const DAud* g_dcur;
static void* g_dbuf;
static pthread_t g_dth;
static int g_dth_on;

static void* daudio_main(void* arg) {
  (void)arg;
  const DAud* d = g_dcur;
  uint64_t pos = 0;
  int lines = 0;
  uint32_t n = 0;
  int32_t lastr = 0x7fffffff;
  tsay("ad", "output thread started: first sceAudioOutOutput(handle 0x%x) follows", (unsigned)g_dh);
  while (!g_dstop) {
    gen_tone(g_dbuf, d->len, d->ch, d->bytes == 4, &pos);
    double t0 = tsc_us();
    int32_t r = g_ao.Output(g_dh, g_dbuf);
    double dt = tsc_us() - t0;
    ++g_dcb;
    g_dlastret = r;
    /* immediate log (own thread, no frame loop): the first 8 returns with how long the call blocked, every change, every 200th */
    if (lines < 40 && (n < 8 || r != lastr || n % 200 == 0)) {
      tsay("ad", "sceAudioOutOutput #%u -> %d (0x%x), blocked %.0f us (one grain of %d frames = %.0f us)", (unsigned)n, (int)r, (unsigned)r, dt, d->len,
           d->len * 1e6 / 48000.0);
      ++lines;
    }
    lastr = r;
    ++n;
    if (r < 0) sceKernelUsleep(20000);
  }
  tsay("ad", "output thread ends after %u outputs, last return %d", (unsigned)n, (int)lastr);
  return NULL;
}

/* the three state queries: found by dlsym only, each in its own crash-safe step, "calling" logged first (the log is immediate here) */
static void daud_state(const char* when) {
  if (!g_ao.ok) return;
  if (!g_ao.GetPortState) {
    say("  audio direct %s: sceAudioOutGetPortState is not exported by the module: not called", when);
  } else if (step_begin("ao-portstate")) {
    OrbisAudioOutPostState ps;
    memset(&ps, 0, sizeof ps);
    say("  audio direct %s: calling sceAudioOutGetPortState(handle 0x%x)", when, (unsigned)g_dh);
    WHERE("ao-GetPortState");
    int32_t rc = g_ao.GetPortState(g_dh, &ps);
    say("  audio direct %s: sceAudioOutGetPortState -> 0x%x: output 0x%x (0 = connected to NO output), channel %u, volume %d, flag 0x%llx", when,
        (unsigned)rc, (unsigned)ps.output, (unsigned)ps.channel, (int)ps.volume, (unsigned long long)ps.flag);
    step_end("ao-portstate", rc == 0);
  }
  if (!g_ao.GetSystemState) {
    say("  audio direct %s: sceAudioOutGetSystemState is not exported by the module: not called", when);
  } else if (step_begin("ao-sysstate")) {
    OrbisAudioOutSystemState ss;
    memset(&ss, 0, sizeof ss);
    say("  audio direct %s: calling sceAudioOutGetSystemState", when);
    WHERE("ao-GetSystemState");
    int32_t rc = g_ao.GetSystemState(&ss);
    say("  audio direct %s: sceAudioOutGetSystemState -> 0x%x: loudness %f", when, (unsigned)rc, (double)ss.loudness);
    step_end("ao-sysstate", rc == 0);
  }
  if (!g_ao.GetLastOutputTime) {
    say("  audio direct %s: sceAudioOutGetLastOutputTime is not exported by the module: not called", when);
  } else if (step_begin("ao-lastout")) {
    uint64_t lt = 0;
    say("  audio direct %s: calling sceAudioOutGetLastOutputTime(handle 0x%x)", when, (unsigned)g_dh);
    WHERE("ao-GetLastOutputTime");
    int32_t rc = g_ao.GetLastOutputTime(g_dh, &lt);
    say("  audio direct %s: sceAudioOutGetLastOutputTime -> 0x%x: %llu", when, (unsigned)rc, (unsigned long long)lt);
    step_end("ao-lastout", rc == 0);
  }
}

/* PS4-1f (3): which user id does each port type accept? One quiet open + close per row (no tone), each in its own crash-safe step.
 * 01.04: MAIN with the real user id 0x15c4ad68 -> 0x809b0001, MAIN with SYSTEM (0xFF) opened fine; PADSPK with port 5 -> 0x8026000a. */
typedef struct { int port, user_sys, idx_pad, fmt, len; } OpenRow;
static int g_ot_done;

static void ao_user_ids(void) {
  if (!step_begin("ao-ids")) return;
  WHERE("ao-ids");
  int32_t ini = -1, fg = -1;
  int r1 = sceUserServiceGetInitialUser(&ini);
  say("ids: sceUserServiceGetInitialUser -> 0x%x, user id 0x%x", (unsigned)r1, (unsigned)ini);
  int32_t (*get_fg)(int32_t*) = (int32_t (*)(int32_t*))mod_sym("libSceUserService", "sceUserServiceGetForegroundUser");
  if (get_fg) {
    int r2 = get_fg(&fg);
    say("ids: sceUserServiceGetForegroundUser -> 0x%x, user id 0x%x", (unsigned)r2, (unsigned)fg);
  } else {
    say("ids: sceUserServiceGetForegroundUser is not exported (dlsym): not called");
  }
  OrbisUserServiceLoginUserIdList ll;
  memset(&ll, 0xff, sizeof ll);
  int r3 = sceUserServiceGetLoginUserIdList(&ll);
  say("ids: sceUserServiceGetLoginUserIdList -> 0x%x: 0x%x 0x%x 0x%x 0x%x (-1 = empty slot); SYSTEM = 0x%x; pad handle %d", (unsigned)r3,
      (unsigned)ll.userId[0], (unsigned)ll.userId[1], (unsigned)ll.userId[2], (unsigned)ll.userId[3], (unsigned)ORBIS_USER_SERVICE_USER_ID_SYSTEM,
      (int)g_padh);
  step_end("ao-ids", 1);
}

static void ao_open_table(void) {
  static const OpenRow rows[] = {
      {0, 1, 0, 1, 256}, {0, 0, 0, 1, 256}, {1, 1, 0, 1, 256}, {1, 0, 0, 1, 256}, {2, 1, 0, 0, 256}, {2, 0, 0, 0, 256},
      {3, 1, 0, 1, 256}, {3, 0, 0, 1, 256}, {4, 1, 0, 0, 256}, {4, 0, 0, 0, 256}, {4, 0, 1, 0, 256},
  };
  static const char* const pn[] = {"MAIN", "BGM", "VOICE", "PERSONAL", "PADSPK"};
  ao_user_ids();
  for (size_t i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
    const OpenRow* o = &rows[i];
    char name[48];
    snprintf(name, sizeof name, "ao-ot-%d-%s%s", o->port, o->user_sys ? "sys" : "usr", o->idx_pad ? "-h" : "");
    if (!step_begin(name)) continue;
    int32_t uid = o->user_sys ? ORBIS_USER_SERVICE_USER_ID_SYSTEM : g_userid;
    int32_t idx = o->idx_pad ? (g_padh > 0 ? g_padh : 0) : 0;
    say("  open table: calling sceAudioOutOpen(user 0x%x (%s), port type %d %s, index %d, grain %d, 48000 Hz, format %d)", (unsigned)uid,
        o->user_sys ? "SYSTEM" : "real user", o->port, pn[o->port], (int)idx, o->len, o->fmt);
    WHERE("ao-open-table");
    int32_t h = g_ao.Open(uid, o->port, idx, (uint32_t)o->len, 48000, (uint32_t)o->fmt);
    say("  open table: -> %d (0x%x) %s", (int)h, (unsigned)h, h >= 1 ? "ACCEPTED" : "REFUSED");
    if (h >= 1) {
      int rc = g_ao.Close(h);
      say("  open table: sceAudioOutClose -> 0x%x", (unsigned)rc);
    }
    step_end(name, h >= 1);
  }
}

static int daud_start(const DAud* d) {
  if (!ao_ensure()) {
    say("  audio direct[%s]: no sceAudioOut functions (see the 'ao:' lines)", d->id);
    return 0;
  }
  if (!g_ot_done) { /* once, with SDL's MAIN port closed */
    g_ot_done = 1;
    ao_open_table();
  }
  int32_t uid = d->user_sys ? ORBIS_USER_SERVICE_USER_ID_SYSTEM : g_userid;
  int32_t idx = d->idx_pad ? (g_padh > 0 ? g_padh : 0) : 0;
  say("  audio direct[%s]: calling sceAudioOutOpen(user 0x%x, port type %d, index %d, grain %d, 48000 Hz, format %d)", d->id, (unsigned)uid, d->port,
      (int)idx, d->len, d->fmt);
  WHERE("ao-Open");
  g_dh = g_ao.Open(uid, d->port, idx, (uint32_t)d->len, 48000, (uint32_t)d->fmt);
  say("  audio direct[%s]: sceAudioOutOpen -> %d (0x%x)", d->id, (int)g_dh, (unsigned)g_dh);
  if (g_dh < 1) return 0;
  if (d->setvol) {
    int32_t vol[8];
    for (int i = 0; i < 8; ++i) vol[i] = 32768; /* SCE_AUDIO_OUT_VOLUME_0DB */
    int32_t flag = d->ch == 1 ? 1 : 3;          /* L (and R) channel */
    say("  audio direct[%s]: calling sceAudioOutSetVolume(handle 0x%x, flag 0x%x, 0 dB = 32768)", d->id, (unsigned)g_dh, (unsigned)flag);
    WHERE("ao-SetVolume");
    int32_t rc = g_ao.SetVolume(g_dh, flag, vol);
    say("  audio direct[%s]: sceAudioOutSetVolume -> 0x%x", d->id, (unsigned)rc);
  }
  g_dbuf = memalign(256, (size_t)d->len * (size_t)d->ch * (size_t)d->bytes);
  if (!g_dbuf) {
    say("  audio direct[%s]: no buffer", d->id);
    g_ao.Close(g_dh);
    g_dh = -1;
    return 0;
  }
  memset(g_dbuf, 0, (size_t)d->len * (size_t)d->ch * (size_t)d->bytes);
  g_dcur = d;
  g_dstop = 0;
  g_dcb = 0;
  /* the tone starts BEFORE the state queries: if one of them traps, the listener has heard what there was to hear */
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_attr_setstacksize(&at, 256 * 1024);
  int rc = pthread_create(&g_dth, &at, daudio_main, NULL);
  say("  audio direct[%s]: output thread pthread_create -> %d", d->id, rc);
  g_dth_on = rc == 0;
  if (!g_dth_on) {
    g_ao.Close(g_dh);
    g_dh = -1;
    free(g_dbuf);
    g_dbuf = NULL;
    return 0;
  }
  return 1;
}

static void daud_stop(void) {
  if (g_dth_on) {
    g_dstop = 1;
    WHERE("audio-thread-join");
    pthread_join(g_dth, NULL);
    g_dth_on = 0;
  }
  if (g_dh >= 1) {
    daud_state("at the end");
    say("  audio direct: calling sceAudioOutClose(handle 0x%x)", (unsigned)g_dh);
    WHERE("ao-Close");
    int rc = g_ao.Close(g_dh);
    say("  audio direct: sceAudioOutClose -> 0x%x", (unsigned)rc);
    g_dh = -1;
  }
  free(g_dbuf);
  g_dbuf = NULL;
}

/* Piglet configuration table of the patched SDL (ps4/patches/sdl_piglet_config.py) */
static const char* const kVariants[] = {"sample", "sdl", "sample-po0", "comp-small", "sdl-small", "sample-skip", "sdl-skip"};
#define NVARIANTS ((int)(sizeof kVariants / sizeof kVariants[0]))

static SDL_Window* g_win;
static SDL_Renderer* g_ren;
static char g_variant_ok[40];

/* one attempt: (re)initialise video so PS4_PigletInit applies the hinted configuration, then window + renderer.
 * PS4-1e: the renderer is made WITHOUT SDL_RENDERER_PRESENTVSYNC (the GLES2 renderer then sets swap interval 0): interval 1
 * blocks forever in the first present on this console. */
static int try_window(const char* variant, const char* tag, int redo_video) {
  char name[64];
  snprintf(name, sizeof name, "window-%s", tag);
  if (!step_begin(name)) return 0;
  SDL_SetHint("SDL_PS4_PIGLET_CONFIG", variant);
  if (redo_video) {
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) < 0) say("SDL_InitSubSystem(VIDEO) failed: %s", SDL_GetError());
  }
  memsnap(name);
  g_win = SDL_CreateWindow("octoblast_test_probe", 0, 0, 1280, 720, 0);
  if (!g_win) {
    say("SDL_CreateWindow failed (%s): %s", variant, SDL_GetError());
    step_end(name, 0);
    return 0;
  }
  g_ren = SDL_CreateRenderer(g_win, 0, SDL_RENDERER_ACCELERATED);
  if (!g_ren) {
    say("SDL_CreateRenderer failed (%s): %s", variant, SDL_GetError());
    SDL_DestroyWindow(g_win);
    g_win = NULL;
    step_end(name, 0);
    return 0;
  }
  say("window + renderer ok with Piglet config variant %s (swap interval after creation: %d)", variant, SDL_GL_GetSwapInterval());
  snprintf(g_variant_ok, sizeof g_variant_ok, "%s", variant);
  step_end(name, 1);
  return 1;
}

static void try_load(const char* path) {
  uint32_t m = (uint32_t)sceKernelLoadStartModule(path, 0, NULL, 0, NULL, NULL);
  say("preload: sceKernelLoadStartModule(%s) -> 0x%x", path, (unsigned)m);
}

/* ---- the loop variants: one launch walks the whole table; each one is a crash-safe step "v-<id>" ---- */
enum { R_NONE, R_SDL, R_FB, R_AUTO }; /* R_AUTO: the GL window if there is one, else no drawing at all (the audio variants must run in the gd package too) */
enum { P_NONE, P_SLEEP, P_USLEEP, P_SPIN };
enum { VB_NONE, VB_EQ, VB_POLL };
enum { A_OFF, A_SDL, A_D0 }; /* A_D0 + i = direct sceAudioOut variant kAud[i] */
typedef struct {
  const char* id;
  const char* what;
  int render; /* R_* */
  int pace;   /* P_*: own 60 Hz pacing after the present (swap interval is always 0) */
  int tex;    /* streaming 256x384 texture drawn every frame (like the two NDS screens) */
  int vbl;    /* VB_*: wait for the real vblank after the present */
  int audio;  /* A_* */
  int ms;     /* time limit */
  int opt;    /* 1: settled in 01.04, only runs when the file probe_sdl.full exists */
} Variant;
static const Variant kLoop[] = {
    /* audio first: this is what the walk is for (PS4-1f). Beep count = audio variant number: SDL 1, direct 2..8 */
    {"a-sdl", "tone 1: SDL audio device (what 01.04 played silently), own 60 Hz pacing; listen for 1 beep", R_AUTO, P_SLEEP, 0, VB_NONE, A_SDL, 7000, 0},
    {"a-d-main-sys", "tone 2: direct sceAudioOut MAIN, user SYSTEM, S16 stereo, default volume; 2 beeps", R_AUTO, P_SLEEP, 0, VB_NONE, A_D0 + 0, 7000, 0},
    {"a-d-main-vol", "tone 3: direct MAIN, user SYSTEM, + sceAudioOutSetVolume 0 dB; 3 beeps", R_AUTO, P_SLEEP, 0, VB_NONE, A_D0 + 1, 7000, 0},
    {"a-d-main-256", "tone 4: direct MAIN, user SYSTEM, grain 256 (Sony sample), volume; 4 beeps", R_AUTO, P_SLEEP, 0, VB_NONE, A_D0 + 2, 7000, 0},
    {"a-d-bgm", "tone 5: direct BGM port + volume; 5 beeps", R_AUTO, P_SLEEP, 0, VB_NONE, A_D0 + 3, 7000, 0},
    {"a-d-float", "tone 6: direct MAIN, float stereo + volume; 6 beeps", R_AUTO, P_SLEEP, 0, VB_NONE, A_D0 + 4, 7000, 0},
    {"a-d-padspk0", "tone 7: controller speaker, port type 4, real user, index 0; 7 beeps, listen at the DualShock", R_AUTO, P_SLEEP, 0, VB_NONE, A_D0 + 5, 7000, 0},
    {"a-d-padspkh", "tone 8: controller speaker, port type 4, real user, index = pad handle; 8 beeps, listen at the DualShock", R_AUTO, P_SLEEP, 0, VB_NONE, A_D0 + 6, 7000, 0},
    /* regression checks of the settled picture path (needs the GL window) */
    {"p-sleep", "swap interval 0 + own 60 Hz pacing: sleep to deadline-1.5 ms, then spin on the TSC (01.04: avg 16667 us, sd 3-4 us, 0 late)", R_SDL, P_SLEEP, 0, VB_NONE, A_OFF, 6000, 0},
    {"p-vbl-eq", "swap interval 0 + wait for the sceVideoOut vblank EVENT after each present (01.04: 0 timeouts, ~16.68 ms)", R_SDL, P_NONE, 0, VB_EQ, A_OFF, 6000, 0},
    /* settled in 01.04: only with probe_sdl.full */
    {"p-free", "swap interval 0, no pacing (baseline; 01.03 measured ~118 fps)", R_SDL, P_NONE, 0, VB_NONE, A_OFF, 3000, 1},
    {"p-usleep", "swap interval 0 + own pacing with plain sceKernelUsleep to the deadline (no spin)", R_SDL, P_USLEEP, 0, VB_NONE, A_OFF, 5000, 1},
    {"p-spin", "swap interval 0 + own pacing by pure TSC spinning (CPU floor: jitter of the best case)", R_SDL, P_SPIN, 0, VB_NONE, A_OFF, 4000, 1},
    {"p-tex", "like p-sleep, plus a streaming 256x384 texture upload and scaled copy every frame (the NDS screens)", R_SDL, P_SLEEP, 1, VB_NONE, A_OFF, 6000, 1},
    {"p-vbl-poll", "swap interval 0 + poll sceVideoOutGetVblankStatus count with 0.3 ms sleeps (40 ms limit)", R_SDL, P_NONE, 0, VB_POLL, A_OFF, 5000, 1},
    {"fb", "sceVideoOut CPU framebuffer 1920x1080 with vsync flips (after taking Piglet down), no tone", R_FB, P_NONE, 0, VB_NONE, A_OFF, 6000, 1},
};
#define NLOOP ((int)(sizeof kLoop / sizeof kLoop[0]))

/* results per variant, for the final summary (R1) */
enum { RS_NONE, RS_DONE, RS_PREV, RS_SKIP, RS_NOGL, RS_NOVO, RS_FAIL, RS_OPT };
static const char* const kRsName[] = {"not-run", "done", "done-earlier", "skipped(crash)", "skipped(no-GL)", "skipped(no-VideoOut)", "failed", "optional(off)"};
static int g_vres[NLOOP];
static char g_vsum[NLOOP][200];

typedef unsigned (*egl_swapint_fn)(void*, int);
static char g_done[512];
static int g_full; /* file probe_sdl.full exists: also run the settled pacing variants and fb */

/* ---- frame statistics ---- */
typedef struct { double n, sum, sumsq, mn, mx; } Acc;
static void acc_reset(Acc* a) { a->n = a->sum = a->sumsq = 0; a->mn = 1e18; a->mx = 0; }
static void acc_add(Acc* a, double v) {
  a->n += 1; a->sum += v; a->sumsq += v * v;
  if (v < a->mn) a->mn = v;
  if (v > a->mx) a->mx = v;
}
static double acc_avg(const Acc* a) { return a->n > 0 ? a->sum / a->n : 0.0; }
static double acc_sd(const Acc* a) {
  if (a->n < 2) return 0.0;
  double m = a->sum / a->n, var = a->sumsq / a->n - m * m;
  return var > 0 ? sqrt(var) : 0.0;
}
static int cmp_f(const void* x, const void* y) {
  float a = *(const float*)x, b = *(const float*)y;
  return a < b ? -1 : a > b;
}
#define PER_MAX 4096
static float g_per[PER_MAX];
#define PERIOD_US (1e6 / 60.0)

static void run_variant_inner(int vi) {
  const Variant* v = &kLoop[vi];
  char name[48];
  snprintf(name, sizeof name, "v-%s", v->id);
  char key[64];
  snprintf(key, sizeof key, "[%s]", v->id);
  g_vsum[vi][0] = 0;
  if (v->opt && !g_full) {
    g_vres[vi] = RS_OPT;
    return;
  }
  if (v->render == R_SDL && !g_ren) {
    say("variant %s: SKIPPED (no GL window)", v->id);
    g_vres[vi] = RS_NOGL;
    return;
  }
  if (strstr(g_done, key)) {
    say("variant %s: already done in an earlier launch, not repeated (delete probe_sdl.done for a full run)", v->id);
    g_vres[vi] = RS_PREV;
    return;
  }
  if ((v->vbl != VB_NONE || v->render == R_FB) && !vo_ensure()) {
    say("variant %s: SKIPPED (sceVideoOut is not available)", v->id);
    g_vres[vi] = RS_NOVO;
    return;
  }
  if (v->render == R_FB && g_ren) {
    /* take Piglet down: destroy renderer and window, quit the video subsystem (audio and pad stay) */
    if (step_begin("gl-teardown")) {
      WHERE("gl-teardown");
      vb_close();
      SDL_DestroyRenderer(g_ren);
      SDL_DestroyWindow(g_win);
      g_ren = NULL;
      g_win = NULL;
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      step_end("gl-teardown", 1);
    } else {
      say("variant %s: SKIPPED (the GL teardown crashed before)", v->id);
      g_vres[vi] = RS_SKIP;
      return;
    }
  }
  if (!step_begin(name)) {
    g_vres[vi] = RS_SKIP;
    return;
  }
  say("---- variant %s: %s (limit %d ms)", v->id, v->what, v->ms);
  int use_fb = 0;
  if (v->render == R_FB) {
    if (step_begin("fb-open")) {
      use_fb = fb_open();
      step_end("fb-open", use_fb);
    }
    if (!use_fb) {
      say("variant %s: no sceVideoOut path", v->id);
      step_end(name, 0);
      g_vres[vi] = RS_FAIL;
      return;
    }
  }
  if (v->vbl != VB_NONE) {
    int ok = 0;
    if (step_begin("vb-open")) {
      WHERE("vb-open");
      ok = vb_open();
      step_end("vb-open", ok);
    }
    if (!ok) {
      say("variant %s: no vblank source", v->id);
      step_end(name, 0);
      g_vres[vi] = RS_NOVO;
      return;
    }
  }
  int w = use_fb ? FB_W : 1280, h = use_fb ? FB_H : 720;
  if (g_win && !use_fb) SDL_GetWindowSize(g_win, &w, &h);

  int rmode = v->render == R_AUTO ? (g_ren ? R_SDL : R_NONE) : v->render; /* R_NONE: no drawing, the loop only paces and polls the pad */
  if (rmode == R_NONE) say("  (no GL window: this variant runs without drawing; the audio part does not need one)");
  /* audio for this variant */
  int dstarted = 0, sdl_tone = 0;
  g_beeps = v->audio == A_OFF ? 1 : (v->audio == A_SDL ? 1 : v->audio - A_D0 + 2);
  g_peak = 0;
  if (v->audio == A_SDL) {
    if (ad_g) {
      SDL_PauseAudioDevice(ad_g, 0);
      sdl_tone = 1;
      say("  audio: SDL device unpaused, status %d (1 = playing), spec was 48000 Hz S16 stereo 1024", (int)SDL_GetAudioDeviceStatus(ad_g));
    } else {
      say("  audio: no SDL device (the open failed earlier)");
    }
  } else if (v->audio >= A_D0) {
    if (ad_g) { /* one MAIN port at a time: close SDL's device first */
      if (step_begin("sdl-audio-close")) {
        WHERE("SDL_CloseAudioDevice");
        SDL_CloseAudioDevice(ad_g);
        ad_g = 0;
        step_end("sdl-audio-close", 1);
      }
    }
    WHERE("daud_start");
    dstarted = daud_start(&kAud[v->audio - A_D0]);
    if (!dstarted) say("  audio direct: could not start (see the lines above); the variant still runs as a picture test");
  }

  g_frame = 0;
  WHERE("variant-start");
  if (rmode == R_SDL) {
    WHERE("SDL_GL_SetSwapInterval");
    int rc = SDL_GL_SetSwapInterval(0);
    say("  SDL_GL_SetSwapInterval(0) -> %d; SDL_GL_GetSwapInterval -> %d; current GL context %p", rc, SDL_GL_GetSwapInterval(), SDL_GL_GetCurrentContext());
  }
  SDL_Texture* tex = NULL;
  uint32_t* texpx = NULL;
  if (v->tex && rmode == R_SDL) {
    WHERE("SDL_CreateTexture");
    tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 256, 384);
    texpx = (uint32_t*)malloc(256 * 384 * 4);
    say("  streaming texture 256x384 ARGB8888 -> %p (%s)", (void*)tex, tex ? "ok" : SDL_GetError());
  }

  int r = 40, g = 40, b = 40, tx = w / 2, ty = h / 2, bx = 100, by = 100, bdx = 7, bdy = 5;
  uint32_t tk0 = SDL_GetTicks();
  uint64_t pu0 = sceKernelGetProcessTime();
  double tu0 = tsc_us();
  int frame = 0, sec_seen = 0, sec_frames = 0;
  double pres_sum = 0, pres_max = 0, pres_cnt = 0;
  const char* reason = "?";
  g_pad_prev = 0;
  Acc sec_acc, all_acc, ov_acc, ov_all;
  acc_reset(&sec_acc); acc_reset(&all_acc); acc_reset(&ov_acc); acc_reset(&ov_all);
  int nper = 0, late = 0, late_sec = 0, vb_timeouts = 0, vb_skipped = 0;
  int hist[7] = {0};
  double deadline = tsc_us() + PERIOD_US, last_top = 0;
  int ended_by_options = 0;
  uint32_t dcb_mark = 0, acb_mark = 0;
  uint64_t vb_first = 0, vb_last = 0;
  g_dlen = 0; g_ddropped = 0; g_dflushing = 0;
  /* no real log call until the loop ends in the picture variants; the audio variants log live (a crash must not eat the evidence, K8) */
  g_defer = v->audio == A_OFF;
  int queried = 0;
  g_cbn = 0;
  for (;;) {
    uint32_t tk = SDL_GetTicks() - tk0;
    uint64_t pu = sceKernelGetProcessTime() - pu0;
    double tu = tsc_us() - tu0;
    double lim = (double)v->ms * 1000.0;
    if (tk >= (uint32_t)v->ms) { reason = "SDL ticks"; break; }
    if ((double)pu >= lim) { reason = "process time"; break; }
    if (tu >= lim) { reason = "TSC"; break; }
    if (g_quit) { reason = "OPTIONS"; ended_by_options = 1; break; }
    int first = frame < 10 && v->audio == A_OFF; /* the f0-f9 detail lines are for the picture variants */
    double t0 = tsc_us();
    if (frame > 0) { /* frame period = time between two frame starts, pacing included */
      double per = t0 - last_top;
      acc_add(&sec_acc, per);
      acc_add(&all_acc, per);
      int bk = per < 15000 ? 0 : per < 16200 ? 1 : per < 17200 ? 2 : per < 18500 ? 3 : per < 25000 ? 4 : per < 34000 ? 5 : 6;
      ++hist[bk];
      if (nper < PER_MAX) g_per[nper++] = (float)per;
    }
    last_top = t0;
    WHERE("pump");
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      if (e.type == SDL_CONTROLLERBUTTONDOWN) {
        say("sdl event: button %s", SDL_GameControllerGetStringForButton((SDL_GameControllerButton)e.cbutton.button));
        if (e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) g_quit = 1;
      } else if (e.type == SDL_QUIT) {
        g_quit = 1;
      }
    }
    double t1 = tsc_us();
    WHERE("pad-read");
    if (pad_poll(v->id, &r, &g, &b, &tx, &ty, w, h, 1)) g_quit = 1;
    double t2 = tsc_us();
    bx += bdx; by += bdy;
    if (bx < 0 || bx > w - 96) bdx = -bdx;
    if (by < 0 || by > h - 96) bdy = -bdy;
    int secs = (int)(tu / 1e6);
    if (rmode == R_SDL) {
      WHERE("render");
      SDL_SetRenderDrawColor(g_ren, (Uint8)r, (Uint8)g, (Uint8)b, 255);
      SDL_RenderClear(g_ren);
      SDL_Rect sq = {tx - 32, ty - 32, 64, 64};
      SDL_SetRenderDrawColor(g_ren, 255, 255, 255, 255);
      SDL_RenderFillRect(g_ren, &sq);
      SDL_Rect mv = {bx, by, 96, 96};                               /* moving yellow square: frames advance */
      SDL_SetRenderDrawColor(g_ren, 255, 255, 0, 255);
      SDL_RenderFillRect(g_ren, &mv);
      if (tex && texpx) {
        for (int y = 0; y < 384; ++y)
          for (int x = 0; x < 256; ++x) texpx[y * 256 + x] = 0xff000000u | (uint32_t)(((x + frame) & 255) << 16) | (uint32_t)(((y + frame / 2) & 255) << 8) | (uint32_t)((x ^ y) & 255);
        SDL_UpdateTexture(tex, NULL, texpx, 256 * 4);
        SDL_Rect dst = {400, 0, 480, 720};
        SDL_RenderCopy(g_ren, tex, NULL, &dst);
      }
      SDL_SetRenderDrawColor(g_ren, 0, 255, 0, 255);                /* green seconds bar along the bottom */
      for (int i = 0; i < secs && i < 60; ++i) { SDL_Rect s = {16 + i * 20, h - 40, 16, 24}; SDL_RenderFillRect(g_ren, &s); }
      SDL_SetRenderDrawColor(g_ren, 80, 120, 255, 255);             /* blue blocks top left = number of the variant */
      for (int i = 0; i <= vi; ++i) { SDL_Rect s = {16 + i * 28, 16, 22, 22}; SDL_RenderFillRect(g_ren, &s); }
      if (v->audio != A_OFF) {                                      /* orange blocks = beep count; magenta band while the tone sounds */
        SDL_SetRenderDrawColor(g_ren, 255, 140, 0, 255);
        for (int i = 0; i < g_beeps; ++i) { SDL_Rect s = {16 + i * 28, 48, 22, 22}; SDL_RenderFillRect(g_ren, &s); }
        if (g_tone_on) {
          SDL_SetRenderDrawColor(g_ren, 255, 0, 255, 255);
          SDL_Rect s = {w - 300, 16, 284, 54};
          SDL_RenderFillRect(g_ren, &s);
        }
      }
    } else if (v->render == R_FB) {
      WHERE("fb-draw");
      uint32_t* bf = g_fb.buf[g_fb.cur];
      fb_rect(bf, 0, 0, FB_W, FB_H, r, g, b);
      fb_rect(bf, tx - 32, ty - 32, 64, 64, 255, 255, 255);
      fb_rect(bf, bx, by, 96, 96, 255, 255, 0);
      for (int i = 0; i < secs && i < 90; ++i) fb_rect(bf, 16 + i * 20, FB_H - 40, 16, 24, 0, 255, 0);
      for (int i = 0; i <= vi; ++i) fb_rect(bf, 16 + i * 28, 16, 22, 22, 80, 120, 255);
    }
    double t3 = tsc_us();
    if (first)
      say("  f%d before present: pump %.0f us, pad %.0f us, draw %.0f us (ticks %u ms, proc %llu us, tsc %.0f us)", frame, t1 - t0, t2 - t1,
          t3 - t2, (unsigned)tk, (unsigned long long)pu, tu);
    if (rmode == R_SDL) {
      WHERE("SDL_RenderPresent");
      SDL_RenderPresent(g_ren);
    } else if (rmode == R_FB) {
      WHERE("fb_present(sceVideoOutSubmitFlip+wait)");
      fb_present();
    }
    double t4 = tsc_us();
    double pt = t4 - t3; /* the present call itself */
    pres_sum += pt; pres_cnt += 1; if (pt > pres_max) pres_max = pt;
    /* the real vblank, when asked for (with a timeout: this cannot block) */
    if (v->vbl == VB_EQ) {
      WHERE("vblank-event-wait");
      OrbisKernelEvent ev;
      int cnt = 0;
      OrbisKernelUseconds to = 40000;
      int rc = sceKernelWaitEqueue(g_vb.q, &ev, 1, &cnt, &to);
      if (rc != 0 || cnt == 0) ++vb_timeouts;
      if (frame < 5) say("  f%d vblank event wait -> 0x%x, count %d, waited %.0f us", frame, (unsigned)rc, cnt, tsc_us() - t4);
    } else if (v->vbl == VB_POLL) {
      WHERE("vblank-poll");
      uint64_t st[8];
      int got = 0;
      for (;;) {
        memset(st, 0, sizeof st);
        int rc = g_vo.GetVblankStatus(g_vb.video, st);
        if (rc < 0) break;
        if (st[0] != g_vb.last) { got = 1; if (st[0] > g_vb.last + 1) vb_skipped += (int)(st[0] - g_vb.last - 1); g_vb.last = st[0]; break; }
        if (tsc_us() - t4 > 40000) break;
        sceKernelUsleep(300);
      }
      if (!got) ++vb_timeouts;
      if (!vb_first) vb_first = st[0];
      vb_last = st[0];
      if (frame < 5) say("  f%d vblank poll: count %llu, processTime %llu, waited %.0f us", frame, (unsigned long long)st[0], (unsigned long long)st[1], tsc_us() - t4);
    }
    /* own pacing (swap interval 0 returns at once) */
    if (v->pace != P_NONE) {
      WHERE("pace");
      double now = tsc_us();
      if (now > deadline + 500.0) { /* the frame took longer than a period */
        ++late; ++late_sec;
        if (now - deadline > PERIOD_US) deadline = now;
      }
      double remain = deadline - now;
      if (v->pace == P_SLEEP || v->pace == P_USLEEP) {
        double want = v->pace == P_SLEEP ? remain - 1500.0 : remain;
        if (want > 100.0) {
          double s0 = tsc_us();
          sceKernelUsleep((unsigned)want);
          double ov = (tsc_us() - s0) - want;
          acc_add(&ov_acc, ov);
          acc_add(&ov_all, ov);
        }
      }
      while (tsc_us() < deadline) { /* spin (the whole wait for P_SPIN, the last 1.5 ms for P_SLEEP, a rare tail for P_USLEEP) */
      }
      deadline += PERIOD_US;
    }
    if (dstarted && !queried && tu > 2.0e6) { /* the port state while the tone has been playing for 2 s */
      queried = 1;
      WHERE("ao-query");
      daud_state("while playing (2 s)");
    }
    WHERE("frame-end");
    double t5 = tsc_us();
    ++frame; ++sec_frames; g_frame = frame;
    if (first)
      say("  f%d done: present %.0f us, frame %.0f us; ticks %u ms, proc %llu us, tsc %.0f us", frame - 1, pt, t5 - t0,
          (unsigned)(SDL_GetTicks() - tk0), (unsigned long long)(sceKernelGetProcessTime() - pu0), t5 - tu0);
    int sec_now = (int)((tsc_us() - tu0) / 1e6);
    if (sec_now != sec_seen) {
      sec_seen = sec_now;
      say("  %s sec %d: frames %d (+%d), ticks %u ms, proc %llu us, tsc %.0f us; present avg %.0f max %.0f us; period min %.0f avg %.0f max %.0f us, late %d, "
          "sleep overshoot avg %.0f max %.0f us; audio cbs +%u, direct +%u",
          v->id, sec_now, frame, sec_frames, (unsigned)(SDL_GetTicks() - tk0), (unsigned long long)(sceKernelGetProcessTime() - pu0),
          tsc_us() - tu0, pres_cnt ? pres_sum / pres_cnt : 0.0, pres_max, sec_acc.n ? sec_acc.mn : 0.0, acc_avg(&sec_acc), sec_acc.mx, late_sec,
          ov_acc.n ? acc_avg(&ov_acc) : 0.0, ov_acc.n ? ov_acc.mx : 0.0, (unsigned)(g_acb - acb_mark), (unsigned)(g_dcb - dcb_mark));
      acb_mark = g_acb; dcb_mark = g_dcb;
      sec_frames = 0; late_sec = 0;
      pres_sum = pres_cnt = 0;
      pres_max = 0;
      acc_reset(&sec_acc); acc_reset(&ov_acc);
      if (v->audio != A_OFF)
        say("  %s audio: tone peak %d (S16 units, 32767 = full scale), direct last return %d", v->id, (int)g_peak, (int)g_dlastret);
    }
  }
  WHERE("variant-end");
  defer_flush();
  say("  %s: the lines above this one that start with '  f<N>', '  %s sec' or 'sdl event' were buffered in memory during the loop (timestamps are inside them); no log call ran between frame start and pacing end", v->id, v->id);
  /* audio and texture off */
  if (sdl_tone && ad_g) SDL_PauseAudioDevice(ad_g, 1);
  if (dstarted) daud_stop();
  if (tex) SDL_DestroyTexture(tex);
  free(texpx);
  uint32_t tk = SDL_GetTicks() - tk0;
  uint64_t pu = sceKernelGetProcessTime() - pu0;
  double tu = tsc_us() - tu0;
  say("---- variant %s end (%s): %d frames; SDL ticks %u ms (%.1f fps), process time %llu us (%.1f fps), TSC %.0f us (%.1f fps); audio cbs %u, direct outputs %u",
      v->id, reason, frame, (unsigned)tk, tk ? frame * 1000.0 / tk : 0.0, (unsigned long long)pu, pu ? frame * 1e6 / (double)pu : 0.0, tu,
      tu > 0 ? frame * 1e6 / tu : 0.0, (unsigned)g_acb, (unsigned)g_dcb);
  double p50 = 0, p99 = 0, p999 = 0;
  if (nper > 0) {
    qsort(g_per, (size_t)nper, sizeof g_per[0], cmp_f);
    p50 = g_per[nper / 2];
    p99 = g_per[(int)((nper - 1) * 0.99)];
    p999 = g_per[(int)((nper - 1) * 0.999)];
  }
  /* skip the warm-up second in the headline numbers? No: they are over the whole variant; the per-second lines show the warm-up */
  say("  %s PACING: %d periods, min %.0f avg %.0f max %.0f us, stddev %.0f us; p50 %.0f p99 %.0f p99.9 %.0f us; late frames %d; sleep overshoot avg %.0f max %.0f us",
      v->id, (int)all_acc.n, all_acc.n ? all_acc.mn : 0.0, acc_avg(&all_acc), all_acc.mx, acc_sd(&all_acc), p50, p99, p999, late,
      ov_all.n ? acc_avg(&ov_all) : 0.0, ov_all.n ? ov_all.mx : 0.0);
  say("  %s histogram of frame periods: <15 ms %d, 15-16.2 %d, 16.2-17.2 %d, 17.2-18.5 %d, 18.5-25 %d, 25-34 %d, >34 ms %d", v->id, hist[0], hist[1], hist[2],
      hist[3], hist[4], hist[5], hist[6]);
  if (v->vbl != VB_NONE)
    say("  %s vblank: %d timeouts of %d frames%s", v->id, vb_timeouts, frame,
        v->vbl == VB_POLL ? "" : " (a timeout = no event within 40 ms)");
  if (v->vbl == VB_POLL)
    say("  %s vblank poll: count %llu -> %llu over %d frames (%d vblanks missed between two polls)", v->id, (unsigned long long)vb_first,
        (unsigned long long)vb_last, frame, vb_skipped);
  if (v->audio != A_OFF)
    say("  %s audio end: tone peak %d (S16 units), SDL callbacks %u, direct outputs %u", v->id, (int)g_peak, (unsigned)g_acb, (unsigned)g_dcb);
  if (sdl_tone && g_cbn > 1) { /* callbacks ~21333 us apart (1024 frames at 48 kHz) = SDL's sceAudioOutOutput blocks like a working port */
    char cl[400];
    cl[0] = 0;
    for (int i = 1; i < g_cbn && i < 12; ++i) {
      char one[24];
      snprintf(one, sizeof one, "%.0f ", g_cbt[i] - g_cbt[i - 1]);
      strncat(cl, one, sizeof cl - strlen(cl) - 1);
    }
    say("  %s SDL callback spacing (us, first %d): %s", v->id, g_cbn - 1 < 11 ? g_cbn - 1 : 11, cl);
  }
  if (v->vbl != VB_NONE && g_vb.ok) { /* RV4: close the second display handle (and its queue) per variant */
    if (step_begin("vb-close")) {
      WHERE("vb-close");
      vb_close();
      step_end("vb-close", 1);
    }
  }
  snprintf(g_vsum[vi], sizeof g_vsum[vi], "%.1f fps, period avg %.0f max %.0f sd %.0f p99 %.0f us, late %d", tu > 0 ? frame * 1e6 / tu : 0.0, acc_avg(&all_acc),
           all_acc.mx, acc_sd(&all_acc), p99, late);
  step_end(name, 1);
  if (ended_by_options) { /* cut short by OPTIONS: not counted as done, the next launch runs it again */
    g_vres[vi] = RS_NONE;
    return;
  }
  { char k2[80]; snprintf(k2, sizeof k2, "[%s]\n", v->id); strncat(g_done, k2, sizeof g_done - strlen(g_done) - 1); spit("probe_sdl.done", g_done, "w"); }
  g_vres[vi] = RS_DONE;
}

/* the watchdog judges the whole variant including its preparation (vo-load, vb-open, fb-open, audio open, teardown) */
static void run_variant(int vi) {
  g_vname = kLoop[vi].id;
  WHERE("variant-prep");
  g_wd_on = 1;
  run_variant_inner(vi);
  g_wd_on = 0;
  WHERE("between-variants");
}

/* R1 (PS4-1d review): one summary line at the end of every launch that says what ran, what was skipped, what failed and what is left;
 * "ALL VARIANTS DONE" only when nothing was skipped or failed. */
static void print_summary(void) {
  int cnt[8] = {0};
  char lists[8][300];
  for (int i = 0; i < 8; ++i) lists[i][0] = 0;
  for (int i = 0; i < NLOOP; ++i) {
    int s = g_vres[i];
    ++cnt[s];
    if (strlen(lists[s]) + strlen(kLoop[i].id) + 2 < sizeof lists[s]) {
      strcat(lists[s], kLoop[i].id);
      strcat(lists[s], " ");
    }
    if (s != RS_OPT) say("  summary %-16s %-22s %s", kLoop[i].id, kRsName[s], g_vsum[i]);
  }
  say("SUMMARY (build " BUILD "): %d variants: done %d [%s], done-earlier %d [%s], skipped %d [%s%s%s], failed %d [%s], not-run %d [%s], optional-off %d (create probe_sdl.full to run them)", NLOOP,
      cnt[RS_DONE], lists[RS_DONE], cnt[RS_PREV], lists[RS_PREV], cnt[RS_SKIP] + cnt[RS_NOGL] + cnt[RS_NOVO], lists[RS_SKIP], lists[RS_NOGL],
      lists[RS_NOVO], cnt[RS_FAIL], lists[RS_FAIL], cnt[RS_NONE], lists[RS_NONE], cnt[RS_OPT]);
  int bad = cnt[RS_SKIP] + cnt[RS_NOGL] + cnt[RS_NOVO] + cnt[RS_FAIL];
  if (cnt[RS_NONE] > 0) {
    say("WALK INCOMPLETE: %d variants not run yet (OPTIONS was pressed): start the app again to continue (probe_sdl.done keeps the finished ones)", cnt[RS_NONE]);
  } else {
    unlink(LOGDIR "/probe_sdl.done");
    if (bad == 0) say("ALL VARIANTS DONE (probe_sdl.done removed: the next launch is a full run again)");
    else say("WALK COMPLETE WITH PROBLEMS: %d skipped or failed (see the list above; the skip list stays in probe_sdl.skip, delete it to retry them); probe_sdl.done removed", bad);
  }
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  mkdir(LOGDIR, 0777);
  char st[96];
  slurp("probe_sdl.state", st, sizeof st);
  slurp("probe_sdl.skip", g_skip, sizeof g_skip);
  slurp("probe_sdl.done", g_done, sizeof g_done);
  { FILE* ff = fopen(LOGDIR "/probe_sdl.full", "r"); g_full = ff != NULL; if (ff) fclose(ff); }
  if (strncmp(st, "running ", 8) == 0) {
    char bad[80];
    snprintf(bad, sizeof bad, "[%s]", st + 8);
    char* nl = strchr(bad, '\n');
    if (nl) { nl[0] = ']'; nl[1] = 0; }
    if (!strstr(g_skip, bad) && strlen(g_skip) + strlen(bad) + 2 < sizeof g_skip) {
      strcat(g_skip, bad);
      strcat(g_skip, "\n");
      spit("probe_sdl.skip", g_skip, "w");
    }
  }
  g_log = fopen(LOGFILE, "a");
  g_logfd = open(LOGFILE, O_WRONLY | O_APPEND);
  g_tsc0 = sceKernelReadTsc();
  g_tscfreq = sceKernelGetTscFrequency();
  if (!g_tscfreq) g_tscfreq = 1593994522ull;
  SDL_version ver;
  SDL_GetVersion(&ver);
  say("==== probe_sdl: start (build " BUILD "), SDL %d.%d.%d, state was '%.40s', skip '%s', done '%s'", ver.major, ver.minor, ver.patch,
      st[0] ? st : "none", g_skip, g_done);
  sysinfo();
  SDL_SetHint("SDL_PS4_LOGFILE", LOGFILE); /* our patched SDL mirrors its own log (Piglet config, read-back) into the log file */

  /* step sdl_init: all subsystems, first with the Piglet config variant "sample" */
  SDL_SetHint("SDL_PS4_PIGLET_CONFIG", kVariants[0]);
  int inited = 0;
  if (step_begin("sdl_init")) {
    inited = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) == 0;
    if (!inited) say("SDL_Init failed: %s", SDL_GetError());
    step_end("sdl_init", inited);
  }
  if (!inited) {
    /* the audio and pad parts may still work without video */
    if (step_begin("sdl_init_novideo")) {
      inited = SDL_Init(SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) == 0;
      if (!inited) say("SDL_Init (no video) failed: %s", SDL_GetError());
      step_end("sdl_init_novideo", inited);
    }
  }
  if (!inited) finish(1);
  memsnap("after sdl_init");
  if (step_begin("modules")) {
    list_modules();
    step_end("modules", 1);
  }

  /* windows: the Piglet configuration table, then (once) after preloading libSceComposite */
  for (int vi = 0; vi < NVARIANTS && !g_ren; ++vi) try_window(kVariants[vi], kVariants[vi], vi > 0);
  if (!g_ren && step_begin("preload-composite")) {
    char p[300];
    snprintf(p, sizeof p, "/%s/common/lib/libSceComposite.sprx", sceKernelGetFsSandboxRandomWord());
    try_load(p);
    try_load("/system/common/lib/libSceComposite.sprx");
    try_load("libSceComposite.sprx");
    step_end("preload-composite", 1);
    try_window("sdl", "sdl+composite-preloaded", 1);
    if (!g_ren) try_window("sample", "sample+composite-preloaded", 1);
  }
  memsnap("after windows");

  if (g_ren) {
    SDL_RendererInfo ri;
    if (SDL_GetRendererInfo(g_ren, &ri) == 0) say("renderer: %s, flags 0x%x", ri.name, (unsigned)ri.flags);
    int w = 0, h = 0;
    SDL_GetWindowSize(g_win, &w, &h);
    say("window %d x %d", w, h);
  } else {
    say("NO GL WINDOW with any of %d Piglet variants: only the variants without GL and the sceVideoOut one will run", NVARIANTS);
  }

  /* step audio: the SDL device, opened PAUSED; the variant a-sdl switches the tone on */
  if (step_begin("audio")) {
    SDL_AudioSpec want, got;
    SDL_zero(want);
    SDL_zero(got);
    want.freq = 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = audio_cb;
    ad_g = SDL_OpenAudioDevice(NULL, 0, &want, &got, 0);
    if (ad_g == 0) {
      say("SDL_OpenAudioDevice failed: %s", SDL_GetError());
    } else {
      say("audio: %d Hz, %d ch, %d samples, fmt 0x%x, size %u bytes (paused until a variant wants the tone)", got.freq, got.channels, got.samples,
          (unsigned)got.format, (unsigned)got.size);
    }
    step_end("audio", ad_g != 0);
  }

  /* step pad: SDL game controller (as before) and the direct libScePad handle */
  SDL_GameController* pad = NULL;
  if (step_begin("pad")) {
    say("joysticks: %d", SDL_NumJoysticks());
    for (int i = 0; i < SDL_NumJoysticks() && !pad; ++i)
      if (SDL_IsGameController(i)) pad = SDL_GameControllerOpen(i);
    say("pad %s", pad ? SDL_GameControllerName(pad) : "none");
    pad_init();
    step_end("pad", pad != NULL);
  }

  /* the loop variants */
  start_watchdog();
  { /* MF1: what one say() costs on this console (it was ~10 ms in the 01.03 logs); the frame loop does not call it */
    double c0 = tsc_us();
    for (int i = 0; i < 5; ++i) say("  say-cost probe line %d (this line is only here to time say())", i);
    double c1 = tsc_us();
    say("LOG COST: one say() takes %.0f us on this console (5 calls timed); inside the frame loop say() only formats into a memory buffer, so the frame periods do not contain log stalls", (c1 - c0) / 5.0);
  }
  say("PICTURE PATH: blue blocks top left on screen = number of the running variant; orange blocks = beep count; magenta band = the tone is supposed to sound now");
  for (int vi = 0; vi < NLOOP && !g_quit; ++vi) run_variant(vi);
  if (g_quit) say("OPTIONS pressed: the remaining variants are left for the next launch (probe_sdl.done keeps the finished ones)");
  print_summary();

  if (ad_g) SDL_CloseAudioDevice(ad_g);
  memsnap("end");
  if (step_begin("memtest")) {
    memtest();
    step_end("memtest", 1);
  }
  say("RESULT: %s; Piglet variant %s; SDL audio %s; pad %s; see the 'variant ... end' lines and the SUMMARY", g_ren ? "GL window was made" : "no GL window (or taken down for the fb variant)",
      g_variant_ok, ad_g ? "ok" : "closed or failed", pad ? "ok" : "no");
  /* no SDL_Quit / destroy calls: the process ends through LoadExec; keep the exit path short */
  finish(0);
  return 0;
}
