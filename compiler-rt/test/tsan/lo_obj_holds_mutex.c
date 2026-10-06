// RUN: %clang_tsan -O1 %s -o %t && %run %t 2>&1 | FileCheck %s
// __tsan_holds_mutex, the run-time test behind -tsan-lo-obj-spec: true only
// for a mutex the calling thread holds for writing, as the interceptors
// recorded it. Every false answer is a safe one (the checks run).
#include "test.h"
#include <time.h>

int __tsan_holds_mutex(void *addr);
int __tsan_lo_obj_held(void *owner, unsigned long lock_off, int lock_is_ptr);
void __tsan_lo_obj_enable(void);
void AnnotateIgnoreSyncBegin(const char *f, int l);
void AnnotateIgnoreSyncEnd(const char *f, int l);

static pthread_mutex_t other_held = PTHREAD_MUTEX_INITIALIZER;
static void *HoldOther(void *x) {
  pthread_mutex_lock(&other_held);
  barrier_wait(&barrier);  // main tries to lock it now
  barrier_wait(&barrier);
  pthread_mutex_unlock(&other_held);
  return 0;
}

// An owner with the mutex embedded at an offset, and one pointing to it.
typedef struct {
  long pad;
  pthread_mutex_t mu;
} Embedded;
typedef struct {
  long pad;
  pthread_mutex_t *mu;
} Pointing;

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;

static void *Other(void *x) {
  // Held by main, not by this thread.
  fprintf(stderr, "other %d\n", __tsan_holds_mutex(&m));
  return 0;
}

int main() {
  // A module compiled with -tsan-lo-obj-spec calls this from its constructor;
  // this test calls the owner test by hand (lo_obj_enable.c: without it, every
  // answer is "not held").
  __tsan_lo_obj_enable();
  fprintf(stderr, "unlocked %d\n", __tsan_holds_mutex(&m));
  pthread_mutex_lock(&m);
  fprintf(stderr, "locked %d\n", __tsan_holds_mutex(&m));
  pthread_t t;
  pthread_create(&t, 0, Other, 0);
  pthread_join(t, 0);
  pthread_mutex_unlock(&m);
  fprintf(stderr, "after unlock %d\n", __tsan_holds_mutex(&m));

  pthread_mutexattr_t a;
  pthread_mutexattr_init(&a);
  pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_t r;
  pthread_mutex_init(&r, &a);
  pthread_mutex_lock(&r);
  pthread_mutex_lock(&r);
  pthread_mutex_unlock(&r);
  fprintf(stderr, "recursive once %d\n", __tsan_holds_mutex(&r));
  pthread_mutex_unlock(&r);
  fprintf(stderr, "recursive none %d\n", __tsan_holds_mutex(&r));

  pthread_rwlock_rdlock(&rw);
  fprintf(stderr, "read-locked %d\n", __tsan_holds_mutex(&rw));
  pthread_rwlock_unlock(&rw);
  pthread_rwlock_wrlock(&rw);
  fprintf(stderr, "write-locked %d\n", __tsan_holds_mutex(&rw));
  pthread_rwlock_unlock(&rw);

  // The per-thread set keeps 16 mutexes and drops the oldest on overflow: the
  // dropped one then reads as not held, which is the safe answer.
  enum { N = 20 };
  static pthread_mutex_t many[N];
  for (int i = 0; i < N; i++) {
    pthread_mutex_init(&many[i], 0);
    pthread_mutex_lock(&many[i]);
  }
  fprintf(stderr, "oldest of %d %d, newest %d\n", N,
          __tsan_holds_mutex(&many[0]), __tsan_holds_mutex(&many[N - 1]));
  for (int i = N - 1; i >= 0; i--)
    pthread_mutex_unlock(&many[i]);

  // __tsan_lo_obj_held: the owner is read only inside a live heap block.
  Embedded *e = (Embedded *)calloc(1, sizeof(Embedded));
  pthread_mutex_init(&e->mu, 0);
  pthread_mutex_t *pm = (pthread_mutex_t *)calloc(1, sizeof(pthread_mutex_t));
  pthread_mutex_init(pm, 0);
  Pointing *p = (Pointing *)calloc(1, sizeof(Pointing));
  p->mu = pm;
  unsigned long eo = __builtin_offsetof(Embedded, mu);
  unsigned long po = __builtin_offsetof(Pointing, mu);
  pthread_mutex_lock(&e->mu);
  pthread_mutex_lock(pm);
  fprintf(stderr, "held embedded %d pointing %d\n", __tsan_lo_obj_held(e, eo, 0),
          __tsan_lo_obj_held(p, po, 1));
  Embedded on_stack;
  pthread_mutex_init(&on_stack.mu, 0);
  pthread_mutex_lock(&on_stack.mu);
  fprintf(stderr, "stack owner %d\n", __tsan_lo_obj_held(&on_stack, eo, 0));
  pthread_mutex_unlock(&on_stack.mu);
  // Values an owner field holds before it is set: none may be read.
  fprintf(stderr, "null %d unmapped %d past the block %d\n",
          __tsan_lo_obj_held(0, po, 1),
          __tsan_lo_obj_held((void *)0x7e5700001230ull, po, 1),
          __tsan_lo_obj_held(p, 4096, 1));
  pthread_mutex_unlock(pm);
  pthread_mutex_unlock(&e->mu);
  fprintf(stderr, "released embedded %d pointing %d\n",
          __tsan_lo_obj_held(e, eo, 0), __tsan_lo_obj_held(p, po, 1));
  pthread_mutex_lock(pm);
  Pointing *gone = (Pointing *)calloc(1, sizeof(Pointing));
  gone->mu = pm;
  free(gone);
  fprintf(stderr, "freed owner %d\n", __tsan_lo_obj_held(gone, po, 1));
  pthread_mutex_unlock(pm);
  // An owner in a large (secondary-allocator) block: never read, not held.
  Embedded *big = (Embedded *)calloc(1, 1 << 20);
  pthread_mutex_init(&big->mu, 0);
  pthread_mutex_lock(&big->mu);
  fprintf(stderr, "large block %d\n", __tsan_lo_obj_held(big, eo, 0));
  pthread_mutex_unlock(&big->mu);

  // A lock taken inside an ignore-sync region orders nothing: not held.
  pthread_mutex_lock(pm);
  fprintf(stderr, "before ignore %d\n", __tsan_lo_obj_held(p, po, 1));
  pthread_mutex_unlock(pm);
  AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
  pthread_mutex_lock(pm);
  AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
  fprintf(stderr, "taken under ignore_sync %d\n", __tsan_lo_obj_held(p, po, 1));
  pthread_mutex_unlock(pm);

  // A failed trylock takes nothing.
  barrier_init(&barrier, 2);
  pthread_t h;
  pthread_create(&h, 0, HoldOther, 0);
  barrier_wait(&barrier);
  int busy = pthread_mutex_trylock(&other_held);
  fprintf(stderr, "trylock failed %d held %d\n", busy != 0,
          __tsan_holds_mutex(&other_held));
  barrier_wait(&barrier);
  pthread_join(h, 0);

  // pthread_cond_timedwait gives the mutex back before it returns.
  pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_nsec += 1000000;
  if (ts.tv_nsec >= 1000000000) {
    ts.tv_sec++;
    ts.tv_nsec -= 1000000000;
  }
  pthread_mutex_lock(pm);
  pthread_cond_timedwait(&cv, pm, &ts);
  fprintf(stderr, "after cond wait %d\n", __tsan_lo_obj_held(p, po, 1));
  pthread_mutex_unlock(pm);

  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: unlocked 0
// CHECK: locked 1
// CHECK: other 0
// CHECK: after unlock 0
// CHECK: recursive once 1
// CHECK: recursive none 0
// CHECK: read-locked 0
// CHECK: write-locked 1
// CHECK: oldest of 20 0, newest 1
// CHECK: held embedded 1 pointing 1
// CHECK: stack owner 0
// CHECK: null 0 unmapped 0 past the block 0
// CHECK: released embedded 0 pointing 0
// CHECK: freed owner 0
// CHECK: large block 0
// CHECK: before ignore 1
// CHECK: taken under ignore_sync 0
// CHECK: trylock failed 1 held 0
// CHECK: after cond wait 1
// CHECK-NOT: WARNING: ThreadSanitizer
// CHECK: DONE
