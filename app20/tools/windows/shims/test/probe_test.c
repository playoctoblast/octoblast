/* app20/tools/windows/shims/test/probe_test.c -- TEST-ONLY link object for blt2.exe variants (R3 guard checks).
 * NEVER part of a package: only app20/tools/windows/shims/vm_shim_variants.sh links it, into executables named
 * blt2_probe*.exe / blt2_noguard*.exe in a VM test folder; build_vm.sh refuses an executable that contains its marker.
 *
 * One test hook, off unless asked for: the foreign-thread access-violation probe (environment
 * BLT2_SHIMTEST_FOREIGN_AV_MS=<ms>): a thread that has never run the emulated console waits <ms>, registers a LAST
 * vectored handler of its own, then reads address 0x10. That handler recovers the thread (it plays the role of a driver's
 * __except). With melonDS's handler unguarded (no veh_guard.o) the process dies of the recursion described in
 * veh_guard.c; with the guard it survives and prints "probe survived".
 */
#if !defined(__x86_64__)
#error "probe_test.c is for the x86_64 Windows build only"
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../shim_trace.h"

/* a marker build_vm.sh greps for: a packaged blt2.exe must never contain it */
__attribute__((used)) static const char blt2_shimtest_marker[] = "BLT2-SHIMTEST-NOT-FOR-PACKAGES";

static void st_line2(const char* a, const char* b)
{
    blt2_ws_line l = {{0}, 0};
    blt2_ws_s(&l, a);
    if (b) blt2_ws_s(&l, b);
    blt2_ws_emit(&l);
}


/* ---- foreign-thread access-violation probe ---- */
static volatile DWORD g_st_probe_tid;
static void* volatile g_st_probe_resume;
static volatile LONG g_st_recovered;

static LONG WINAPI st_probe_last_handler(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && GetCurrentThreadId() == g_st_probe_tid &&
        ep->ExceptionRecord->NumberParameters >= 2 && ep->ExceptionRecord->ExceptionInformation[1] == 0x10 &&
        g_st_probe_resume != NULL) {
        ep->ContextRecord->Rip = (DWORD64)(ULONG_PTR)g_st_probe_resume;
        InterlockedExchange(&g_st_recovered, 1);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD WINAPI st_probe_thread(LPVOID arg)
{
    const DWORD ms = (DWORD)(ULONG_PTR)arg;
    blt2_ws_line l = {{0}, 0};
    PVOID h;
    Sleep(ms);
    g_st_probe_tid = GetCurrentThreadId();
    /* registered through blt2.exe's AddVectoredExceptionHandler slot (the guard's wrapper in a guarded build passes a
     * non-melonDS handler through unchanged); last in the chain, after melonDS's first-position handler */
    h = AddVectoredExceptionHandler(0, st_probe_last_handler);
    blt2_ws_s(&l, "[shimtest] foreign-thread probe: thread ");
    blt2_ws_dec(&l, (unsigned long long)g_st_probe_tid);
    blt2_ws_s(&l, " reads address 0x10 (a first-chance access violation outside the emulator thread)");
    blt2_ws_emit(&l);
    __asm__ volatile(
        "leaq 1f(%%rip), %%rax\n\t"
        "movq %%rax, %0\n\t"
        "movl 0x10, %%eax\n"
        "1:\n\t"
        : "=m"(g_st_probe_resume)
        :
        : "rax", "memory");
    if (h) RemoveVectoredExceptionHandler(h);
    blt2_ws_s(&l, "[shimtest] foreign-thread probe survived (recovered by its own handler: ");
    blt2_ws_dec(&l, (unsigned long long)g_st_recovered);
    blt2_ws_s(&l, ")");
    blt2_ws_emit(&l);
    return 0;
}

__attribute__((constructor)) static void st_init(void)
{
    char buf[16];
    DWORD n = GetEnvironmentVariableA("BLT2_SHIMTEST_FOREIGN_AV_MS", buf, (DWORD)sizeof buf);
    (void)blt2_shimtest_marker;
    st_line2("[shimtest] TEST BUILD (never packaged)", NULL);
    if (n > 0 && n < (DWORD)sizeof buf) {
        DWORD ms = 0;
        DWORD i;
        HANDLE t;
        for (i = 0; i < n && buf[i] >= '0' && buf[i] <= '9'; ++i) ms = ms * 10 + (DWORD)(buf[i] - '0');
        t = CreateThread(NULL, 0, st_probe_thread, (LPVOID)(ULONG_PTR)ms, 0, NULL);
        if (t) CloseHandle(t);
    }
}
