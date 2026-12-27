/* app20/tools/windows/shims/test/acp_shim_test.c -- TEST ONLY: unit test of acp_utf8_shim.c (RV-1).
 * Never packaged; built and run by app20/tools/windows/shims/vm_acp_unit_test.sh in the VM:
 *   gcc -O2 -static acp_shim_test.c acp_utf8_shim.o -o acpt.exe                    legacy ANSI code page (no manifest)
 *   gcc -O2 -static acp_shim_test.c acp_utf8_shim.o blt2_manifest_rc.o -o acpt_utf8.exe   the app's UTF-8 manifest
 *   acpt.exe legacy|utf8 WORKDIR       (WORKDIR: an existing ASCII folder)
 * Environment set by the caller (MSYS2 hands them to the process as UTF-16, as Windows does for a user's profile):
 *   BLT2_ACPT_GK = "<anything>\Gökhan Yılmaz"   o-umlaut is in code page 1252/1254, dotless i only in 1254
 *   BLT2_ACPT_SU = "Şule"                            S-cedilla: not in 1252 (best fit "S")
 *   BLT2_ACPT_ASCII = "plain"
 * Every call below goes through the shim (this program's getenv / fopen / _stat64 / CreateFileA are the shim's); the C
 * runtime's own getenv is looked up separately to show what the app received before the shim. Prints one line per check
 * and "ACPT PASS" / "ACPT FAIL"; exit 0 only when every check passed.
 */
#if !defined(__x86_64__)
#error "acp_shim_test.c is for the x86_64 Windows build only"
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <wchar.h>

/* a marker build_vm.sh / the packaging scripts refuse: this executable must never be packaged */
__attribute__((used)) static const char acpt_marker[] = "BLT2-SHIMTEST-NOT-FOR-PACKAGES";

static int g_fail, g_n;

static void check(const char* what, int ok, const char* detail)
{
    ++g_n;
    if (!ok) ++g_fail;
    printf("%s  %s%s%s\n", ok ? "  ok  " : " FAIL ", what, detail ? "  -> " : "", detail ? detail : "");
}

static int valid_utf8(const char* s) { return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0) > 0; }

static void hex(const char* s, char* out, size_t cap)
{
    size_t k = 0;
    for (; *s && k + 4 < cap; ++s) {
        const unsigned char c = (unsigned char)*s;
        if (c >= 0x20 && c < 0x7f) out[k++] = (char)c;
        else k += (size_t)snprintf(out + k, cap - k, "\\x%02X", c);
    }
    out[k] = 0;
}

static int ends_with(const char* s, const char* tail)
{
    const size_t a = strlen(s), b = strlen(tail);
    return a >= b && memcmp(s + a - b, tail, b) == 0;
}

typedef char* (__cdecl *crt_getenv_fn)(const char*);

int main(int argc, char** argv)
{
    const char* want_mode;
    const char* work;
    const UINT acp = GetACP();
    const int legacy = acp != CP_UTF8;
    crt_getenv_fn crt_getenv;
    char buf[1024], d[512];
    /* UTF-8 spellings */
    const char* GK = "G\xC3\xB6khan Y\xC4\xB1lmaz";
    const char* SU = "\xC5\x9Eule";
    const char* SAV = "kay\xC4\xB1t.sav";
    wchar_t wwork[300], wdir[400], wfile[500];

    if (argc < 3) {
        fprintf(stderr, "usage: acpt legacy|utf8 WORKDIR\n");
        return 2;
    }
    want_mode = argv[1];
    work = argv[2];
    setvbuf(stdout, NULL, _IONBF, 0);
    snprintf(d, sizeof d, "GetACP() = %u", acp);
    check("ANSI code page is the expected kind", strcmp(want_mode, legacy ? "legacy" : "utf8") == 0, d);

    /* ---- what the C runtime alone hands the app (the RV-1 input) */
    {
        HMODULE m = GetModuleHandleW(L"msvcrt.dll");
        crt_getenv = m ? (crt_getenv_fn)(void*)GetProcAddress(m, "getenv") : NULL;
    }
    if (crt_getenv) {
        const char* raw = crt_getenv("BLT2_ACPT_GK");
        hex(raw ? raw : "(null)", buf, sizeof buf);
        if (legacy)
            check("C runtime alone: BLT2_ACPT_GK is NOT UTF-8 (fs::u8path would throw: RV-1 reproduced)", raw && !valid_utf8(raw), buf);
        else
            check("C runtime alone: BLT2_ACPT_GK is UTF-8 (manifest honoured)", raw && valid_utf8(raw) && ends_with(raw, GK), buf);
        raw = crt_getenv("BLT2_ACPT_SU");
        hex(raw ? raw : "(null)", buf, sizeof buf);
        check(legacy ? "C runtime alone: BLT2_ACPT_SU lost its S-cedilla (best fit / '?')" : "C runtime alone: BLT2_ACPT_SU is UTF-8",
              raw && (legacy ? strcmp(raw, SU) != 0 : strcmp(raw, SU) == 0), buf);
    } else {
        check("msvcrt getenv found", 0, NULL);
    }

    /* ---- getenv through the shim */
    {
        const char* a = getenv("BLT2_ACPT_GK");
        const char* b = getenv("BLT2_ACPT_GK");
        hex(a ? a : "(null)", buf, sizeof buf);
        check("getenv(BLT2_ACPT_GK) is the UTF-8 user name", a && valid_utf8(a) && ends_with(a, GK), buf);
        check("getenv(BLT2_ACPT_GK) twice: the same, stable pointer", a && a == b, NULL);
        a = getenv("BLT2_ACPT_SU");
        hex(a ? a : "(null)", buf, sizeof buf);
        check("getenv(BLT2_ACPT_SU) is the UTF-8 S-cedilla name", a && strcmp(a, SU) == 0, buf);
        a = getenv("BLT2_ACPT_ASCII");
        check("getenv(BLT2_ACPT_ASCII) unchanged (and the C runtime's own pointer)", a && strcmp(a, "plain") == 0 && (!crt_getenv || a == crt_getenv("BLT2_ACPT_ASCII")), a);
        check("getenv of an unset variable is NULL", getenv("BLT2_ACPT_NOT_SET_ANYWHERE") == NULL, NULL);
        /* a value the program sets itself in UTF-8 (the room / player name the session puts into NDS_WMNET_NAME) */
        _putenv_s("BLT2_ACPT_SET", "G\xC3\xB6khan'\xC4\xB1n odas\xC4\xB1");
        a = getenv("BLT2_ACPT_SET");
        hex(a ? a : "(null)", buf, sizeof buf);
        check("_putenv_s(UTF-8) then getenv: the same UTF-8 bytes back (program-set values untouched)",
              a && strcmp(a, "G\xC3\xB6khan'\xC4\xB1n odas\xC4\xB1") == 0, buf);
        _putenv_s("BLT2_ACPT_SET2", "ascii-only");
        a = getenv("BLT2_ACPT_SET2");
        check("_putenv_s(ASCII) then getenv", a && strcmp(a, "ascii-only") == 0, a);
    }

    /* ---- files under a folder named with Turkish letters */
    MultiByteToWideChar(CP_UTF8, 0, work, -1, wwork, 300);
    swprintf(wdir, 400, L"%ls\\Gökhan Yılmaz", wwork);
    _wmkdir(wdir);
    swprintf(wfile, 500, L"%ls\\kayıt.sav", wdir);
    _wremove(wfile);
    {
        char upath[1024], udir[1024], udir_slash[1024], missing[1024];
        FILE* f;
        snprintf(udir, sizeof udir, "%s\\%s", work, GK);
        snprintf(udir_slash, sizeof udir_slash, "%s\\%s\\", work, GK);
        snprintf(upath, sizeof upath, "%s\\%s\\%s", work, GK, SAV);
        snprintf(missing, sizeof missing, "%s\\%s\\yok-\xC3\xBC.bin", work, GK);
        f = fopen(upath, "wb");
        check("fopen(UTF-8 path, \"wb\")", f != NULL, NULL);
        if (f) {
            fwrite("BLT2", 1, 4, f);
            fclose(f);
        }
        {
            FILE* w = _wfopen(wfile, L"rb");
            char got[8] = {0};
            if (w) {
                fread(got, 1, 4, w);
                fclose(w);
            }
            check("the file has the right Unicode name (read back with _wfopen)", w && memcmp(got, "BLT2", 4) == 0, NULL);
        }
        f = fopen(upath, "rb");
        check("fopen(UTF-8 path, \"rb\")", f != NULL, NULL);
        if (f) fclose(f);
        {
            struct _stat64 st;
            memset(&st, 0, sizeof st);
            check("_stat64(UTF-8 file path): 0, 4 bytes", _stat64(upath, &st) == 0 && st.st_size == 4, NULL);
        }
        {
            struct stat st;   /* mingw's stat(): __mingw_fix_stat_path + _stat64 (melonDS Platform::FileExists) */
            memset(&st, 0, sizeof st);
            check("stat(UTF-8 folder path with a trailing backslash): 0, a directory",
                  stat(udir_slash, &st) == 0 && (st.st_mode & S_IFDIR) != 0, NULL);
            check("stat(UTF-8 folder path)", stat(udir, &st) == 0 && (st.st_mode & S_IFDIR) != 0, NULL);
        }
        {
            HANDLE h = CreateFileA(upath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            check("CreateFileA(UTF-8 path, OPEN_EXISTING)", h != INVALID_HANDLE_VALUE, NULL);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        }
        errno = 0;
        f = fopen(missing, "rb");
        check("fopen of a missing UTF-8 path: NULL, errno ENOENT", f == NULL && errno == ENOENT, NULL);
        if (f) fclose(f);
        {
            /* a path in the legacy code page itself (what any ANSI string from Windows would be): still opens */
            char acp_path[1024];
            wchar_t wacp[500];
            BOOL lossy = FALSE;
            swprintf(wacp, 500, L"%ls\\Gökhan.txt", wwork);
            {
                FILE* w = _wfopen(wacp, L"wb");
                if (w) {
                    fputs("x", w);
                    fclose(w);
                }
            }
            WideCharToMultiByte(CP_ACP, 0, wacp, -1, acp_path, (int)sizeof acp_path, NULL, legacy ? &lossy : NULL);
            f = lossy ? NULL : fopen(acp_path, "rb");
            hex(acp_path, buf, sizeof buf);
            check("fopen(path in the ANSI code page) still opens (legacy bytes go to the C runtime unchanged)", !lossy && f != NULL, buf);
            if (f) fclose(f);
            _wremove(wacp);
        }
        snprintf(buf, sizeof buf, "%s\\ascii-%u.txt", work, acp);
        f = fopen(buf, "w");
        check("fopen(ASCII path)", f != NULL, NULL);
        if (f) {
            fclose(f);
            remove(buf);
        }
    }
    _wremove(wfile);
    _wrmdir(wdir);
    printf("ACPT %s (%d checks, %d failed, mode %s, ACP %u)\n", g_fail ? "FAIL" : "PASS", g_n, g_fail, legacy ? "legacy" : "utf8", acp);
    return g_fail ? 1 : 0;
}
