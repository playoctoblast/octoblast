/* app20/tools/windows/shims/shim_trace.h -- the opt-in trace of the Windows link shims (veh_guard.c, acp_utf8_shim.c).
 *
 * Off unless the environment has BLT2_WINSHIM_TRACE set to something other than "0": then the shims write one-line
 * diagnostics to stderr (blt2.exe is a console program). Without the variable nothing is written and nothing else changes.
 * kernel32 only (GetEnvironmentVariableA, GetStdHandle, WriteFile: Windows XP and later), no C runtime, so it also works
 * in a constructor and inside a vectored exception handler. Each object that includes this header gets its own copy.
 */
#ifndef BLT2_SHIM_TRACE_H
#define BLT2_SHIM_TRACE_H

#include <windows.h>

static __inline__ int blt2_ws_trace_on(void)
{
    static volatile LONG state;   /* 0 = not read yet, 1 = off, 2 = on */
    LONG s = state;
    if (s == 0) {
        char buf[8];
        DWORD n = GetEnvironmentVariableA("BLT2_WINSHIM_TRACE", buf, (DWORD)sizeof buf);
        s = (n > 0 && n < (DWORD)sizeof buf && buf[0] != '0') ? 2 : 1;
        InterlockedExchange(&state, s);
    }
    return s == 2;
}

/* a tiny line builder: the trace must not depend on the C runtime */
typedef struct { char b[256]; unsigned n; } blt2_ws_line;

static __inline__ void blt2_ws_s(blt2_ws_line* l, const char* s)
{
    while (*s && l->n < sizeof l->b - 2) l->b[l->n++] = *s++;
}

static __inline__ void blt2_ws_hex(blt2_ws_line* l, unsigned long long v)
{
    char t[16];
    int k = 0;
    blt2_ws_s(l, "0x");
    do { t[k++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v && k < 16);
    while (k > 0 && l->n < sizeof l->b - 2) l->b[l->n++] = t[--k];
}

static __inline__ void blt2_ws_dec(blt2_ws_line* l, unsigned long long v)
{
    char t[20];
    int k = 0;
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < 20);
    while (k > 0 && l->n < sizeof l->b - 2) l->b[l->n++] = t[--k];
}

static __inline__ void blt2_ws_emit(blt2_ws_line* l)
{
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD w = 0;
    l->b[l->n++] = '\n';
    if (h != NULL && h != INVALID_HANDLE_VALUE) WriteFile(h, l->b, l->n, &w, NULL);
    l->n = 0;
}

#endif
