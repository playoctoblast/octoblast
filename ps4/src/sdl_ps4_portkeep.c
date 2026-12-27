/* ps4/src/sdl_ps4_portkeep.c -- [3.5 PS4-SES-PORT] the game's SDL audio device keeps ONE console output port for the process.
 *
 * Console 2 Dec 2026 (TEST 03.61): SDL's PS4 driver opened a sceAudioOut MAIN port with every SDL_OpenAudioDevice (one per game:
 * app20 session/sdl_io.cpp opens the device with the session and closes it at its end) and closed it in CloseDevice. Every close
 * returned 0 (the stock driver logs a failed close; no such line), yet the port numbers fell with every open (0x20000006, ...03,
 * ...00) and after 8 output opens of the run (5 voice room outputs + 3 game devices) the 9th was refused (0x80260005): from about
 * the 4th game the PS4 had no game sound. So the driver no longer closes its port: CloseDevice keeps it, and the next OpenDevice
 * with the same grain and format takes it again (no console call). Between games nobody outputs to it (an idle port is silent).
 * The shared session code (sdl_io.cpp) is untouched: the desktop, the Switch and Android open and close as before, and the room
 * identity does not change.
 *
 * This file is plain C with the console calls as macros, so ps4/tests/sdl_portkeep_test.cpp runs the same code against a fake
 * port table on the Mac. ps4/patches/sdl_ps4audio_patch.py copies it into the SDL copy as src/audio/ps4/SDL_ps4portkeep_impl.h
 * and defines, before including it:
 *   PS4PK_OPEN(len, param)  sceAudioOutOpen(SYSTEM user, MAIN, 0, len, 48000, param) -> handle (> 0) or the error code
 *   PS4PK_CLOSE(h)          sceAudioOutClose(h) -> 0 or the error code
 *   PS4PK_LOG(...)          one printf-style line (SDL_Log: klog + sdl_log.txt; and stderr = app20.log)
 *   PS4PK_KEEP()            1 = keep the port (default), 0 = the old open / close per device (hint SDL_PS4_AUDIO_KEEPPORT=0,
 *                           set by the TEST word "portreopen")
 *   PS4PK_SILENCE(h)        writes one silent grain to the port (sceAudioOutOutput of zeros; blocks one grain, 21 ms): a kept
 *                           port gets two before it goes idle, so the last thing it played is silence, never a cut-off sound
 * Only SDL's own open / close path calls these (the main thread, one device at a time): no lock.
 */

#ifndef PS4PK_TYPES_DONE
#define PS4PK_TYPES_DONE
#include <stdint.h>
#endif

static int32_t ps4pk_port = -1;          /* the console port kept for the process (-1: none) */
static unsigned ps4pk_len, ps4pk_param;  /* what it was opened with */
static unsigned ps4pk_opens, ps4pk_open_fails, ps4pk_closes, ps4pk_reuses, ps4pk_keeps;
static int32_t ps4pk_last_rc;

/* the port for one SDL device: the kept one when it fits, else a console open. <= 0 = the console's error code */
static int32_t ps4pk_acquire(unsigned len, unsigned param)
{
    int32_t h;
    if (ps4pk_port > 0 && PS4PK_KEEP() && ps4pk_len == len && ps4pk_param == param) {
        ++ps4pk_reuses;
        PS4PK_LOG("PS4AUD port: REUSE port 0x%x (kept since the last device; console opens %u, re-uses %u)\n", (unsigned)ps4pk_port,
                  ps4pk_opens, ps4pk_reuses);
        return ps4pk_port;
    }
    if (ps4pk_port > 0) {   /* another grain or format (never seen): the kept port goes first */
        const int32_t crc = PS4PK_CLOSE(ps4pk_port);
        ++ps4pk_closes;
        PS4PK_LOG("PS4AUD port: CLOSE port 0x%x rc 0x%08x (kept one did not fit: len %u param %u -> %u %u; closes %u)\n",
                  (unsigned)ps4pk_port, (unsigned)crc, ps4pk_len, ps4pk_param, len, param, ps4pk_closes);
        ps4pk_port = -1;
    }
    h = PS4PK_OPEN(len, param);
    if (h < 1) {
        ++ps4pk_open_fails;
        ps4pk_last_rc = h;
        PS4PK_LOG("PS4AUD port: OPEN FAILED rc 0x%08x (len %u param %u; console opens %u, failed %u)\n", (unsigned)h, len, param,
                  ps4pk_opens, ps4pk_open_fails);
        return h;
    }
    ++ps4pk_opens;
    ps4pk_port = h;
    ps4pk_len = len;
    ps4pk_param = param;
    PS4PK_LOG("PS4AUD port: OPEN port 0x%x rc ok (len %u param %u; console opens %u)%s\n", (unsigned)h, len, param, ps4pk_opens,
              PS4PK_KEEP() ? "; kept for the run" : "; PORTREOPEN: closed with the device");
    return h;
}

/* the SDL device closes: the port is kept (not closed), unless keeping is off. h <= 0: a device whose open failed (no port). */
static void ps4pk_release(int32_t h)
{
    int32_t crc;
    if (h < 1) {
        PS4PK_LOG("PS4AUD port: close after a FAILED open: no port to close\n");
        return;
    }
    if (h == ps4pk_port && PS4PK_KEEP()) {
        PS4PK_SILENCE(h);
        PS4PK_SILENCE(h);
        ++ps4pk_keeps;
        PS4PK_LOG("PS4AUD port: KEEP port 0x%x open for the next device (not closed; keeps %u)\n", (unsigned)h, ps4pk_keeps);
        return;
    }
    crc = PS4PK_CLOSE(h);
    ++ps4pk_closes;
    PS4PK_LOG("PS4AUD port: CLOSE port 0x%x rc 0x%08x (closes %u)\n", (unsigned)h, (unsigned)crc, ps4pk_closes);
    if (h == ps4pk_port) ps4pk_port = -1;
}

/* the counters: v[0] console opens, v[1] refused opens, v[2] console closes, v[3] re-uses, v[4] keeps at close, v[5] the kept port
   (-1 none), v[6] the last refusal's code. Returns how many were written. */
static int ps4pk_stats(int32_t *v, int n)
{
    const int32_t all[7] = {(int32_t)ps4pk_opens, (int32_t)ps4pk_open_fails, (int32_t)ps4pk_closes, (int32_t)ps4pk_reuses,
                            (int32_t)ps4pk_keeps, ps4pk_port, ps4pk_last_rc};
    int i;
    for (i = 0; i < n && i < 7; ++i) v[i] = all[i];
    return i;
}
