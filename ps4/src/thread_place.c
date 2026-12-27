/* ps4/src/thread_place.c -- see thread_place.h. PS4 only (libkernel: scePthreadSetaffinity / scePthreadGetaffinity /
 * scePthreadSelf / sceKernelGetCurrentCpu). No lock: arming, the pthread_create calls being placed and disarming all
 * happen on the thread that builds the console; the records are read after the threads ran (atomic flag). */
#include "thread_place.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include <orbis/libkernel.h>

/* the toolchain header declares these as `void f()`: own prototypes under the real symbol names */
extern int ps4tp_setaff(OrbisPthread thread, uint64_t mask) __asm__("scePthreadSetaffinity");
extern int ps4tp_getaff(OrbisPthread thread, uint64_t* mask) __asm__("scePthreadGetaffinity");
extern int __real_pthread_create(pthread_t* t, const pthread_attr_t* a, void* (*fn)(void*), void* arg);

struct ps4tp_rec {
  uint64_t want, got;
  int rc_set, rc_get, cpu;
  int filled;
};
static uint64_t g_masks[PS4TP_MAX];
static int g_n = 0, g_next = 0;
static struct ps4tp_rec g_rec[PS4TP_MAX];

struct ps4tp_tramp {
  void* (*fn)(void*);
  void* arg;
  int slot;
};

static void* ps4tp_main(void* p) {
  struct ps4tp_tramp t = *(struct ps4tp_tramp*)p;
  free(p);
  struct ps4tp_rec* r = &g_rec[t.slot];
  r->rc_set = ps4tp_setaff(scePthreadSelf(), r->want);
  sceKernelUsleep(200); /* a scheduling point, so the thread is on its core before it says where it runs */
  uint64_t got = 0;
  r->rc_get = ps4tp_getaff(scePthreadSelf(), &got);
  r->got = got;
  r->cpu = sceKernelGetCurrentCpu();
  __atomic_store_n(&r->filled, 1, __ATOMIC_RELEASE);
  return t.fn(t.arg);
}

int __wrap_pthread_create(pthread_t* th, const pthread_attr_t* a, void* (*fn)(void*), void* arg) {
  if (g_next >= g_n) return __real_pthread_create(th, a, fn, arg);
  struct ps4tp_tramp* t = (struct ps4tp_tramp*)malloc(sizeof *t);
  if (!t) return __real_pthread_create(th, a, fn, arg);
  const int slot = g_next++;
  memset(&g_rec[slot], 0, sizeof g_rec[slot]);
  g_rec[slot].want = g_masks[slot];
  g_rec[slot].cpu = -1;
  t->fn = fn;
  t->arg = arg;
  t->slot = slot;
  const int rc = __real_pthread_create(th, a, ps4tp_main, t);
  if (rc != 0) free(t);
  return rc;
}

void ps4tp_arm(const uint64_t* masks, int n) {
  if (n > PS4TP_MAX) n = PS4TP_MAX;
  if (n < 0) n = 0;
  if (n) memcpy(g_masks, masks, sizeof(uint64_t) * (size_t)n);
  g_next = 0;
  g_n = n;
}

int ps4tp_disarm(void) {
  const int used = g_next;
  g_n = 0;
  return used;
}

int ps4tp_record(int i, uint64_t* want, uint64_t* got, int* rc_set, int* rc_get, int* cpu) {
  if (i < 0 || i >= PS4TP_MAX || !__atomic_load_n(&g_rec[i].filled, __ATOMIC_ACQUIRE)) return 0;
  *want = g_rec[i].want;
  *got = g_rec[i].got;
  *rc_set = g_rec[i].rc_set;
  *rc_get = g_rec[i].rc_get;
  *cpu = g_rec[i].cpu;
  return 1;
}
