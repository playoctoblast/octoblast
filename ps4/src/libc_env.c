/* ps4/src/libc_env.c -- [3.7 X-KONSOL H-128] the process environment read by one thread while another changes it.
 *
 * EngineSession::create sets and clears some forty variables. It now runs beside the drawing loop (host/common/session_starter.h; the
 * «Analiz» job builds its session the same way), and that loop reads variables on its frames. The toolchain's musl has no lock there:
 * setenv reallocs the table getenv walks and frees the string getenv may just have returned (POSIX leaves both to the caller). newlib
 * (Switch) and Apple's libc lock the table themselves.
 * The wraps hold one lock for each call, and getenv returns a copy that is never freed (each different value is kept once: a few
 * hundred short strings in a run), so a pointer it gave stays good whatever another thread sets.
 *
 * Link with --wrap=getenv --wrap=setenv --wrap=unsetenv --wrap=putenv (ps4_use_libc_shims()). Host unit test: ps4/tests/libc_env_test.cpp
 * renames the wraps and supplies a model of musl's unlocked functions. */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

extern char* __real_getenv(const char* name);
extern int __real_setenv(const char* name, const char* value, int overwrite);
extern int __real_unsetenv(const char* name);
extern int __real_putenv(char* s);

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   /* zero on the console, as every std::mutex of the program */

struct kept {
    struct kept* next;
    char s[];
};
static struct kept* g_kept[64];

static char* keep(const char* v) {   /* under g_mu */
    unsigned h = 5381;
    for (const char* p = v; *p; ++p) h = h * 33u + (unsigned char)*p;
    struct kept** b = &g_kept[h % 64u];
    for (struct kept* k = *b; k; k = k->next)
        if (strcmp(k->s, v) == 0) return k->s;
    const size_t n = strlen(v) + 1;
    struct kept* k = (struct kept*)malloc(sizeof *k + n);
    if (!k) return NULL;
    memcpy(k->s, v, n);
    k->next = *b;
    *b = k;
    return k->s;
}

char* __wrap_getenv(const char* name) {
    pthread_mutex_lock(&g_mu);
    char* v = __real_getenv(name);
    if (v) v = keep(v);
    pthread_mutex_unlock(&g_mu);
    return v;
}
int __wrap_setenv(const char* name, const char* value, int overwrite) {
    pthread_mutex_lock(&g_mu);
    const int r = __real_setenv(name, value, overwrite);
    pthread_mutex_unlock(&g_mu);
    return r;
}
int __wrap_unsetenv(const char* name) {
    pthread_mutex_lock(&g_mu);
    const int r = __real_unsetenv(name);
    pthread_mutex_unlock(&g_mu);
    return r;
}
int __wrap_putenv(char* s) {
    pthread_mutex_lock(&g_mu);
    const int r = __real_putenv(s);
    pthread_mutex_unlock(&g_mu);
    return r;
}
