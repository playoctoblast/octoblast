/* app20/tools/windows/shims/acp_utf8_shim.c -- UTF-8 paths for blt2.exe where Windows ignores the UTF-8 manifest
 * (review finding RV-1, docs/WIN_SHIMS.md).
 *
 * Why: the app keeps every path in std::string as UTF-8 (fs::u8path / u8string) and hands those strings to narrow C
 * runtime calls (fopen, std::ifstream(std::string), stat). The 2.0.1 manifest (app20/cmake/windows/blt2.manifest,
 * activeCodePage UTF-8) makes the process ANSI code page UTF-8, so both sides agree; but only Windows 10 1903 and later
 * honour it. On Windows 10 before 1903 (and 8, 8.1; not supported targets of the package any more, but the same code page rules) the ANSI code page stays the legacy one (Turkish: 1254) and:
 *   - getenv("APPDATA") returns C:\Users\<name>\AppData\Roaming in that code page; a Turkish letter in <name> (o-umlaut =
 *     0xF6 ...) is invalid UTF-8, fs::u8path throws in the AppMachine constructor (settings_store.cpp user_data_dir_for),
 *     nothing catches it: blt2.exe aborts at start. A letter the code page lacks becomes a best-fit ASCII letter
 *     ("S" for S-cedilla on 1252), i.e. a wrong folder;
 *   - fopen / stat / CreateFileA read a UTF-8 path in the legacy code page: a ROM, BIOS or save under a folder with a
 *     Turkish letter cannot be opened.
 *
 * What: this object takes over blt2.exe's four narrow path entry points, as veh_guard.c does for one
 * kernel32 function: it defines the import slot (__imp_X, what every dllimport call reads) and the function symbol X
 * (what the import-library thunk would define), so the linker never pulls the import member:
 *   getenv       (msvcrt; app20 code, wp2/net_src)        fopen    (msvcrt; app code, melonDS Platform::OpenFile,
 *   _stat64      (msvcrt; mingw stat() <- melonDS FileExists)        libstdc++'s narrow std::filebuf::open)
 *   CreateFileA  (kernel32; only mingw's stat() fallback)
 * (checked on the live 2.2.1 blt2.exe: these are its only narrow path imports; argv is already UTF-8 through SDL2main).
 *
 *   - ANSI code page = UTF-8 (GetACP() == 65001: Windows 10 1903+ / 11 with the manifest): every call goes straight to the
 *     real function. Nothing changes there; the live 2.2.1 behaviour, the data folder and every file stay the same.
 *   - legacy ANSI code page (Windows 10 before 1903 ...): the narrow strings are made to mean UTF-8, as the manifest promises:
 *       fopen / _stat64 / CreateFileA with a path that has a byte >= 0x80 and is valid UTF-8: converted to UTF-16 and
 *       opened with _wfopen / _wstat64 / CreateFileW. Anything else (ASCII, or legacy bytes) goes to the real function.
 *       getenv: when the variable's real (UTF-16) value has a non-ASCII character and the C runtime's narrow value is
 *       not already UTF-8 text, the UTF-8 form of the real value is returned (interned: the pointer stays valid). A
 *       narrow value that is valid UTF-8 with non-ASCII bytes was put there by the program itself (_putenv_s of a room
 *       or player name, an input-config path): it is returned unchanged, as the C runtime returns it.
 *   So on such a Windows the data folder is %APPDATA%\Bomberman Land Touch 2 with the real user name, the same folder as on
 *   Windows 10/11, and a game folder or user name with Turkish letters works.
 *
 * Trace (opt-in, shim_trace.h): BLT2_WINSHIM_TRACE=1 prints the code page decision and the first conversions (no
 * path or value text). Wiring: compiled to a bare object, linked through CMAKE_EXE_LINKER_FLAGS by
 * app20/tools/windows/build_vm.sh (BLT2_WIN_SHIMS=1, the release default), outside every room-identity input (nothing
 * below app20/tools/ is hashed). x86_64 only. Our code, no Nintendo material.
 */
#if !defined(__x86_64__)
#error "acp_utf8_shim.c is for the x86_64 Windows build only"
#endif

#define WIN32_LEAN_AND_MEAN
/* keep any header declaration of the four functions out of the way of the definitions below */
#define getenv blt2_acp_hidden_getenv
#define fopen blt2_acp_hidden_fopen
#define _stat64 blt2_acp_hidden__stat64
#define CreateFileA blt2_acp_hidden_CreateFileA
#include <windows.h>
#undef getenv
#undef fopen
#undef _stat64
#undef CreateFileA

#include <string.h>

#include "shim_trace.h"

typedef char* (__cdecl *blt2_getenv_fn)(const char* name);
typedef void* (__cdecl *blt2_fopen_fn)(const char* path, const char* mode);
typedef void* (__cdecl *blt2_wfopen_fn)(const wchar_t* path, const wchar_t* mode);
typedef int (__cdecl *blt2_stat_fn)(const char* path, void* st);
typedef int (__cdecl *blt2_wstat_fn)(const wchar_t* path, void* st);
typedef HANDLE (WINAPI *blt2_createfilea_fn)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

/* the real functions, looked up once at run time (the import slots are ours, so they cannot be imported by name) */
enum { F_GETENV, F_FOPEN, F_WFOPEN, F_STAT64, F_WSTAT64, F_CREATEFILEA, F_COUNT };
static const char* const k_blt2_acp_names[F_COUNT] = {"getenv", "fopen", "_wfopen", "_stat64", "_wstat64", "CreateFileA"};
static PVOID volatile g_blt2_acp_fn[F_COUNT];

static PVOID blt2_acp_fn(int i)
{
    PVOID f = g_blt2_acp_fn[i];
    if (f == NULL) {
        /* msvcrt.dll and kernel32.dll are static imports of blt2.exe: always loaded, exports since Windows XP */
        HMODULE m = GetModuleHandleW(i == F_CREATEFILEA ? L"kernel32.dll" : L"msvcrt.dll");
        f = m ? (PVOID)GetProcAddress(m, k_blt2_acp_names[i]) : NULL;
        if (f != NULL) InterlockedCompareExchangePointer(&g_blt2_acp_fn[i], f, NULL);
    }
    return f;
}

/* 1 = the ANSI code page is UTF-8 (pass-through), 2 = legacy (convert); 0 = not decided yet */
static volatile LONG g_blt2_acp_mode;

static int blt2_acp_legacy(void)
{
    LONG s = g_blt2_acp_mode;
    if (s == 0) {
        const DWORD err = GetLastError();
        const UINT cp = GetACP();
        s = cp == CP_UTF8 ? 1 : 2;
        if (InterlockedCompareExchange(&g_blt2_acp_mode, s, 0) == 0 && blt2_ws_trace_on()) {
            blt2_ws_line l = {{0}, 0};
            blt2_ws_s(&l, "[win-shim] ANSI code page ");
            blt2_ws_dec(&l, (unsigned long long)cp);
            blt2_ws_s(&l, s == 1 ? " (UTF-8 manifest honoured): getenv/fopen/_stat64/CreateFileA pass through"
                                 : " (legacy, UTF-8 manifest ignored): UTF-8 paths and environment values are converted");
            blt2_ws_emit(&l);
        }
        SetLastError(err);
        s = g_blt2_acp_mode;
    }
    return s == 2;
}

static int blt2_acp_has_high(const char* s)
{
    for (; *s; ++s) {
        if ((unsigned char)*s >= 0x80) return 1;
    }
    return 0;
}

static void* blt2_acp_alloc(size_t n) { return HeapAlloc(GetProcessHeap(), 0, n); }
static void blt2_acp_free(void* p)
{
    if (p != NULL) HeapFree(GetProcessHeap(), 0, p);
}

/* strict UTF-8 (MB_ERR_INVALID_CHARS) -> UTF-16; NULL when invalid or out of memory */
static wchar_t* blt2_acp_utf8_to_wide(const char* s)
{
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t* w;
    if (n <= 0) return NULL;
    w = (wchar_t*)blt2_acp_alloc((size_t)n * sizeof(wchar_t));
    if (w == NULL) return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) != n) {
        blt2_acp_free(w);
        return NULL;
    }
    return w;
}

static int blt2_acp_valid_utf8(const char* s)
{
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0) > 0;
}

/* trace: the first conversions of each kind, then every 1024th (counts only, never the text) */
static volatile LONG g_blt2_acp_count[F_COUNT];

static void blt2_acp_trace(int i, int ok)
{
    if (blt2_ws_trace_on()) {
        const LONG n = InterlockedIncrement(&g_blt2_acp_count[i]);
        if (n <= 4 || (n & 1023) == 0) {
            const DWORD err = GetLastError();
            blt2_ws_line l = {{0}, 0};
            blt2_ws_s(&l, "[win-shim] ");
            blt2_ws_s(&l, k_blt2_acp_names[i]);
            blt2_ws_s(&l, i == F_GETENV ? ": system value handed out as UTF-8 (" : ": UTF-8 path converted to UTF-16 (");
            blt2_ws_dec(&l, (unsigned long long)n);
            blt2_ws_s(&l, ok ? ") -> ok" : ") -> failed");
            blt2_ws_emit(&l);
            SetLastError(err);
        }
    }
}

/* ------------------------------------------------------------------ getenv */

/* interned UTF-8 values: never freed, so a returned pointer stays valid like the C runtime's own */
typedef struct blt2_acp_env {
    struct blt2_acp_env* next;
    char* name;
    char* value;
} blt2_acp_env;
static blt2_acp_env* volatile g_blt2_acp_envs;

static char* blt2_acp_intern(const char* name, const char* value)
{
    blt2_acp_env* e;
    size_t nn = strlen(name) + 1, nv = strlen(value) + 1;
    for (e = g_blt2_acp_envs; e != NULL; e = e->next) {
        if (strcmp(e->name, name) == 0 && strcmp(e->value, value) == 0) return e->value;
    }
    e = (blt2_acp_env*)blt2_acp_alloc(sizeof *e + nn + nv);
    if (e == NULL) return NULL;
    e->name = (char*)(e + 1);
    e->value = e->name + nn;
    memcpy(e->name, name, nn);
    memcpy(e->value, value, nv);
    do {
        e->next = g_blt2_acp_envs;
    } while (InterlockedCompareExchangePointer((PVOID volatile*)&g_blt2_acp_envs, e, e->next) != e->next);
    return e->value;
}

char* __cdecl blt2_acp_getenv(const char* name) __asm__("getenv");
char* __cdecl blt2_acp_getenv(const char* name)
{
    const blt2_getenv_fn real = (blt2_getenv_fn)blt2_acp_fn(F_GETENV);
    char* b = real ? real(name) : NULL;
    if (b == NULL || name == NULL || !blt2_acp_legacy()) return b;
    if (blt2_acp_has_high(b) && blt2_acp_valid_utf8(b)) return b;   /* UTF-8 the program put there itself */
    {
        /* b is ASCII or legacy bytes: is the variable's real value non-ASCII? (stack buffers: no heap for the usual case) */
        const DWORD err = GetLastError();
        char* out = b;
        wchar_t wn[128], wbuf[520];
        wchar_t* w = wbuf;
        DWORD got = 0;
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, wn, 128) > 0) {
            got = GetEnvironmentVariableW(wn, wbuf, 520);
            if (got >= 520) {   /* longer than the stack buffer: got = the size needed */
                const DWORD need = got;
                w = (wchar_t*)blt2_acp_alloc((size_t)need * sizeof(wchar_t));
                got = w != NULL ? GetEnvironmentVariableW(wn, w, need) : 0;
                if (got >= need) got = 0;
            }
        }
        if (got > 0 && w != NULL) {
            int nonascii = 0;
            DWORD k;
            for (k = 0; k < got; ++k) {
                if (w[k] >= 0x80) nonascii = 1;
            }
            if (nonascii) {
                /* the C runtime's value is the legacy-code-page (or best-fit) form of w: hand out w as UTF-8 */
                const int nu = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
                char* u = nu > 0 ? (char*)blt2_acp_alloc((size_t)nu) : NULL;
                if (u != NULL && WideCharToMultiByte(CP_UTF8, 0, w, -1, u, nu, NULL, NULL) == nu) {
                    char* r = blt2_acp_intern(name, u);
                    if (r != NULL) out = r;
                    blt2_acp_trace(F_GETENV, r != NULL);
                }
                blt2_acp_free(u);
            }
        }
        if (w != wbuf) blt2_acp_free(w);
        SetLastError(err);
        return out;
    }
}
char* (__cdecl *blt2_acp_imp_getenv)(const char*) __asm__("__imp_getenv") = blt2_acp_getenv;

/* ------------------------------------------------------------------ fopen */

/* fopen modes are short ASCII strings ("rb", "r+b", "wb", "a", "rt,ccs=UTF-8"); anything else is left to the C runtime */
static int blt2_acp_widen_mode(const char* m, wchar_t* out, int cap)
{
    int i = 0;
    for (; m[i]; ++i) {
        if (i + 1 >= cap || (unsigned char)m[i] >= 0x80) return 0;
        out[i] = (wchar_t)(unsigned char)m[i];
    }
    out[i] = 0;
    return 1;
}

void* __cdecl blt2_acp_fopen(const char* path, const char* mode) __asm__("fopen");
void* __cdecl blt2_acp_fopen(const char* path, const char* mode)
{
    if (path != NULL && mode != NULL && blt2_acp_legacy() && blt2_acp_has_high(path)) {
        const blt2_wfopen_fn wf = (blt2_wfopen_fn)blt2_acp_fn(F_WFOPEN);
        wchar_t wm[64];
        wchar_t* wp = wf != NULL && blt2_acp_widen_mode(mode, wm, 64) ? blt2_acp_utf8_to_wide(path) : NULL;
        if (wp != NULL) {
            void* f = wf(wp, wm);
            blt2_acp_free(wp);
            blt2_acp_trace(F_FOPEN, f != NULL);
            return f;
        }
    }
    {
        const blt2_fopen_fn real = (blt2_fopen_fn)blt2_acp_fn(F_FOPEN);
        return real ? real(path, mode) : NULL;
    }
}
void* (__cdecl *blt2_acp_imp_fopen)(const char*, const char*) __asm__("__imp_fopen") = blt2_acp_fopen;

/* ------------------------------------------------------------------ _stat64 */

int __cdecl blt2_acp_stat64(const char* path, void* st) __asm__("_stat64");
int __cdecl blt2_acp_stat64(const char* path, void* st)
{
    if (path != NULL && blt2_acp_legacy() && blt2_acp_has_high(path)) {
        const blt2_wstat_fn ws = (blt2_wstat_fn)blt2_acp_fn(F_WSTAT64);
        wchar_t* wp = ws != NULL ? blt2_acp_utf8_to_wide(path) : NULL;
        if (wp != NULL) {
            const int r = ws(wp, st);
            blt2_acp_free(wp);
            blt2_acp_trace(F_STAT64, r == 0);
            return r;
        }
    }
    {
        const blt2_stat_fn real = (blt2_stat_fn)blt2_acp_fn(F_STAT64);
        return real ? real(path, st) : -1;
    }
}
int (__cdecl *blt2_acp_imp_stat64)(const char*, void*) __asm__("__imp__stat64") = blt2_acp_stat64;

/* ------------------------------------------------------------------ CreateFileA */

HANDLE WINAPI blt2_acp_CreateFileA(LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition,
                                   DWORD flags, HANDLE templ) __asm__("CreateFileA");
HANDLE WINAPI blt2_acp_CreateFileA(LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition,
                                   DWORD flags, HANDLE templ)
{
    if (path != NULL && blt2_acp_legacy() && blt2_acp_has_high(path)) {
        wchar_t* wp = blt2_acp_utf8_to_wide(path);
        if (wp != NULL) {
            const HANDLE h = CreateFileW(wp, access, share, sa, disposition, flags, templ);
            const DWORD err = GetLastError();
            blt2_acp_free(wp);
            blt2_acp_trace(F_CREATEFILEA, h != INVALID_HANDLE_VALUE);
            SetLastError(err);
            return h;
        }
    }
    {
        const blt2_createfilea_fn real = (blt2_createfilea_fn)blt2_acp_fn(F_CREATEFILEA);
        if (real == NULL) {
            SetLastError(ERROR_PROC_NOT_FOUND);
            return INVALID_HANDLE_VALUE;
        }
        return real(path, access, share, sa, disposition, flags, templ);
    }
}
HANDLE (WINAPI *blt2_acp_imp_CreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE)
    __asm__("__imp_CreateFileA") = blt2_acp_CreateFileA;

/* decide the code page and look the functions up before main(); the lazy paths above cover an earlier call */
__attribute__((constructor)) static void blt2_acp_init(void)
{
    int i;
    for (i = 0; i < F_COUNT; ++i) (void)blt2_acp_fn(i);
    (void)blt2_acp_legacy();
}
