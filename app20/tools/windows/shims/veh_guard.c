/* app20/tools/windows/shims/veh_guard.c -- containment of a pre-existing melonDS crash (audit R3) for blt2.exe (docs/WIN_SHIMS.md).
 *
 * The defect (every Windows build since 2.0): melonDS registers its fastmem fault handler as the
 * FIRST vectored exception handler of the process (ARMJIT_Memory::RegisterFaultHandler, AddVectoredExceptionHandler(1,
 * ExceptionHandler)), and that handler reads NDS::Current->CurCPU for every access violation. NDS::Current is
 * thread_local and only set on the thread that runs the emulated console (NDS::RunFrame / RunSliceT). A first-chance
 * access violation on any other thread (a graphics or audio driver probing memory under __try/__except, an injected
 * overlay, ...) therefore dereferences NULL inside the handler; that second access violation is dispatched to the same
 * handler again, and the process dies of the recursion. Fixing it in the core (a NULL check) would change
 * wp2/patches, an identity input: the room identity of the fixed build would no longer match live 2.2.1.
 *
 * The containment, without touching any identity input: this object takes over blt2.exe's import slot of
 * AddVectoredExceptionHandler (melonDS's RegisterFaultHandler is its only caller in blt2.exe, checked on the 2.2.1
 * binary). When melonDS registers its handler, the guard below is registered instead, at the same place in the chain;
 * any other handler is registered unchanged. The guard:
 *   - an access violation on a thread where NDS::Current is NULL: EXCEPTION_CONTINUE_SEARCH, which is what melonDS's
 *     handler would return for any fault it does not own (its FaultHandler only takes faults inside JIT code, and JIT
 *     code only runs on the emulator thread, after RunFrame/RunSliceT set NDS::Current); the next handler, the
 *     thread's own __except or the unhandled-exception path then sees the fault as if melonDS were not installed;
 *   - everything else (every fault on the emulator thread, every other exception code): melonDS's handler, unchanged.
 * So the fastmem behaviour of Windows 10/11 is the same as live; only the crash disappears.
 *
 * The two melonDS symbols are bound at link time by their C++ names (the link fails if they ever change). This is C,
 * so NDS::Current is read as the same native TLS variable the core reads (MinGW-w64 GCC: _tls_index + %gs:0x58).
 * Trace (opt-in, shim_trace.h): BLT2_WINSHIM_TRACE=1 reports the substitution and the first faults of each kind.
 * Our code, no Nintendo material; outside every room-identity input (app20/tools/ (anything below it)).
 */
#if !defined(__x86_64__)
#error "veh_guard.c is for the x86_64 Windows build only"
#endif

#define WIN32_LEAN_AND_MEAN
/* keep <windows.h>'s dllimport declaration of AddVectoredExceptionHandler out of the way of our definition below */
#define AddVectoredExceptionHandler blt2_ws_hidden_AddVectoredExceptionHandler
#include <windows.h>
#undef AddVectoredExceptionHandler

#include "shim_trace.h"

/* melonDS: static LONG ARMJIT_Memory::ExceptionHandler(EXCEPTION_POINTERS*) and static thread_local NDS* NDS::Current
 * (melonDS-2.0/src/ARMJIT_Memory.h, NDS.h; 906e9eb + wp2/patches 0001-0004) */
extern LONG WINAPI blt2_melonds_exception_handler(EXCEPTION_POINTERS* ep)
    __asm__("_ZN7melonDS13ARMJIT_Memory16ExceptionHandlerEP19_EXCEPTION_POINTERS");
extern __thread void* blt2_melonds_nds_current __asm__("_ZN7melonDS3NDS7CurrentE");

typedef PVOID (WINAPI *blt2_add_veh_fn)(ULONG first, PVECTORED_EXCEPTION_HANDLER handler);

static volatile LONG g_blt2_passed, g_blt2_forwarded;

static LONG WINAPI blt2_veh_guard(EXCEPTION_POINTERS* ep)
{
    if (ep != NULL && ep->ExceptionRecord != NULL && ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        blt2_melonds_nds_current == NULL) {
        if (blt2_ws_trace_on()) {
            const LONG n = InterlockedIncrement(&g_blt2_passed);
            if (n <= 8 || (n & 1023) == 0) {
                const DWORD err = GetLastError();
                blt2_ws_line l = {{0}, 0};
                blt2_ws_s(&l, "[win-shim] VEH guard: access violation ");
                blt2_ws_dec(&l, (unsigned long long)n);
                blt2_ws_s(&l, " at pc=");
                blt2_ws_hex(&l, (unsigned long long)(ULONG_PTR)ep->ExceptionRecord->ExceptionAddress);
                blt2_ws_s(&l, " on thread ");
                blt2_ws_dec(&l, (unsigned long long)GetCurrentThreadId());
                blt2_ws_s(&l, " without an emulated console: not melonDS's, passed on");
                blt2_ws_emit(&l);
                SetLastError(err);
            }
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }
    {
        const LONG r = blt2_melonds_exception_handler(ep);
        if (blt2_ws_trace_on() && ep != NULL && ep->ExceptionRecord != NULL &&
            ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
            const LONG n = InterlockedIncrement(&g_blt2_forwarded);
            if (n <= 8 || (n & 4095) == 0) {
                const DWORD err = GetLastError();
                blt2_ws_line l = {{0}, 0};
                blt2_ws_s(&l, "[win-shim] VEH guard: emulator-thread access violation ");
                blt2_ws_dec(&l, (unsigned long long)n);
                blt2_ws_s(&l, r == EXCEPTION_CONTINUE_EXECUTION ? " -> melonDS handled it (fastmem fault)"
                                                                : " -> melonDS passed it on");
                blt2_ws_emit(&l);
                SetLastError(err);
            }
        }
        return r;
    }
}

static PVOID volatile g_blt2_real_add_veh;

static blt2_add_veh_fn blt2_resolve_add_veh(void)
{
    PVOID f = g_blt2_real_add_veh;
    if (f == NULL) {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");   /* exported since Windows XP */
        f = k32 ? (PVOID)GetProcAddress(k32, "AddVectoredExceptionHandler") : NULL;
        if (f != NULL) InterlockedCompareExchangePointer(&g_blt2_real_add_veh, f, NULL);
    }
    return (blt2_add_veh_fn)f;
}

PVOID WINAPI blt2_ws_AddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER handler)
    __asm__("AddVectoredExceptionHandler");
PVOID WINAPI blt2_ws_AddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER handler)
{
    const blt2_add_veh_fn real = blt2_resolve_add_veh();
    const int guarded = handler == blt2_melonds_exception_handler;
    PVOID h;
    if (real == NULL) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return NULL;
    }
    h = real(first, guarded ? blt2_veh_guard : handler);
    if (blt2_ws_trace_on()) {
        const DWORD err = GetLastError();
        blt2_ws_line l = {{0}, 0};
        blt2_ws_s(&l, guarded ? "[win-shim] VEH guard registered in place of melonDS's fault handler (first="
                              : "[win-shim] vectored handler registered unchanged (first=");
        blt2_ws_dec(&l, (unsigned long long)first);
        blt2_ws_s(&l, h ? ")" : ") FAILED");
        blt2_ws_emit(&l);
        SetLastError(err);
    }
    return h;
}

/* the import slot every dllimport call reads (melonDS: call *__imp_AddVectoredExceptionHandler(%rip)) */
blt2_add_veh_fn blt2_ws_imp_AddVectoredExceptionHandler __asm__("__imp_AddVectoredExceptionHandler") =
    blt2_ws_AddVectoredExceptionHandler;

__attribute__((constructor)) static void blt2_ws_veh_init(void)
{
    (void)blt2_resolve_add_veh();
}
