// R2: a thread in its start-up trap (phase 2) at the latch is not done; its
// first real release still ends the trap. The worker's attested start region
// ends at a recursive mutex's inner unlock (phase 2 armed). M skipped earlier
// (against V, see v_main); it latches the mode (__tsan_phase_latch_off) and
// releases (the hooks settle), and creates U. The worker's first hook after the latch is an acquire (a load of
// the registered y: it stays quiet), then its first real release (the outer
// unlock), which ends the trap. M then dlopens libB, built with the inline hit
// test and without quiet words (its inline word keeps bit 31), and the worker
// calls into it: an atomic store of y, then a plain write of y in the same
// epoch. U then stores y atomically, unordered with that write: stock reports
// the plain write, and so does this build. The mutant done-ignores-quiet makes
// the worker done at the acquire, so its release skips PhaseRelease and the
// trap stays: the atomic store stays quiet and leaves an atomic record, the
// inline word with bit 31 (is_atomic) hits it, the plain write is never
// recorded, and the race is lost. Control (-DNOATOMIC: no atomic record to
// hit): the mutant reports the race, so the loss is the hit's.
// RUN: rm -rf %t-dir && mkdir -p %t-dir/na
// RUN: %clang_tsan -O1 -fPIC -shared %s -DLIB_B -o %t-dir/libr2b.so -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 \
// RUN:   -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-guard-spec=%S/phase_guard_r2_phase2.spec
// RUN: %clang_tsan -O1 %s -o %t -ldl -rdynamic -mllvm -tsan-phase-quiet-words -mllvm -tsan-phase-guard-spec=%S/phase_guard_r2_phase2.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %deflake %run %t %t-dir/libr2b.so 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=done-ignores-quiet %run %t %t-dir/libr2b.so 2>&1 \
// RUN:   | FileCheck %s --check-prefix=MUTANT
// RUN: %clang_tsan -O1 -fPIC -shared %s -DLIB_B -DNOATOMIC -o %t-dir/na/libr2b.so -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 \
// RUN:   -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-guard-spec=%S/phase_guard_r2_phase2.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=done-ignores-quiet %deflake %run %t %t-dir/na/libr2b.so 2>&1 \
// RUN:   | FileCheck %s --check-prefix=CONTROL
// RUN: %clang_tsan -O1 -fPIC -shared %s -DLIB_B -o %t-dir/libr2b-stock.so && %clang_tsan -O1 %s -o %t.stock -ldl -rdynamic
// RUN: %deflake %run %t.stock %t-dir/libr2b-stock.so 2>&1 | FileCheck %s --check-prefix=STOCK
#ifdef LIB_B
#include <stdatomic.h>
extern _Atomic long y;
__attribute__((noinline)) void b_touch(void) {
#ifndef NOATOMIC
  atomic_store_explicit(&y, 1, memory_order_relaxed);
#endif
  *(volatile long *)&y = 2; // a plain write, in the same epoch
}
#else
#ifndef _GNU_SOURCE
#define _GNU_SOURCE // PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP
#endif
#include "test.h"
#include <dlfcn.h>
#include <stdatomic.h>

int __tsan_phase_skipping(void) __attribute__((weak));
void __tsan_phase_latch_off(void) __attribute__((weak));
int __tsan_phase_thread_done(void) __attribute__((weak));
_Atomic long y;
// M's acquire and release go through a mutex only M takes (an atomic only M
// touches is left uninstrumented by the escape analysis lit injects).
static pthread_mutex_t mm = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t rm = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
invisible_barrier_t b1, b2, b3, b4, b5;
void (*touch)(void);
int w_done;
// W makes no recorded access between its first real release and the plain
// write under test: one would end the start-up trap the mutant leaves armed.
// These two go around TSan (plain accesses: no_sanitize still instruments
// atomics).
__attribute__((no_sanitize("thread"))) static void set_w_done(int v) {
  *(volatile int *)&w_done = v;
}
__attribute__((no_sanitize("thread"))) static void call_touch(void) {
  void (*f)(void) = *(void (*volatile *)(void))&touch;
  f();
}

void *t_main(void *arg) {
  pthread_mutex_lock(&rm);
  pthread_mutex_lock(&rm);
  pthread_mutex_unlock(&rm); // the region's end; releases nothing: phase 2
  barrier_wait(&b1);         // M latches, the hooks settle
  barrier_wait(&b2);
  (void)atomic_load_explicit(&y, memory_order_acquire); // registered: stays quiet
  set_w_done(__tsan_phase_thread_done ? __tsan_phase_thread_done() : -1);
  pthread_mutex_unlock(&rm); // the first real release: ends the start-up trap
  barrier_wait(&b3);         // M dlopens libB
  barrier_wait(&b4);
  call_touch();
  barrier_wait(&b5);         // invisible: orders nothing for U
  return 0;
}

static void *u_main(void *arg) {
  barrier_wait(&b5);
  atomic_store_explicit(&y, 3, memory_order_relaxed);
  return 0;
}

// V lets M skip before W exists (an attested thread in its start-up trap is
// not yet quiet, so M cannot skip while W is there): V is quiet after its
// flag's release, M skips, and M's creation of W ends that skip interval. V
// leaves its quiet period by acquiring vgo, which M releases after it.
_Atomic int vflag, vgo;
invisible_barrier_t bv;
static void *v_main(void *arg) {
  atomic_store_explicit(&vflag, 1, memory_order_seq_cst); // quiet
  barrier_wait(&bv);
  (void)atomic_load_explicit(&vgo, memory_order_acquire);
  return 0;
}

int main(int argc, char **argv) {
  barrier_init(&b1, 2);
  barrier_init(&b2, 2);
  barrier_init(&b3, 2);
  barrier_init(&b4, 2);
  barrier_init(&b5, 2);
  barrier_init(&bv, 2);
  pthread_t v, t, u;
  pthread_create(&v, 0, v_main, 0);
  while (atomic_load_explicit(&vflag, memory_order_seq_cst) == 0) {
  }
  usleep(20000);
  pthread_mutex_lock(&mm); // M evaluates: V quiet and acknowledged, M skips
  int at = __tsan_phase_skipping ? __tsan_phase_skipping() : -1;
  pthread_mutex_unlock(&mm);
  pthread_create(&t, 0, t_main, 0); // ends M's skip interval
  barrier_wait(&b1);                // W is in its start-up trap
  if (__tsan_phase_latch_off)
    __tsan_phase_latch_off();
  pthread_mutex_lock(&mm);
  pthread_mutex_unlock(&mm); // the hooks settle (M skipped since the first creation)
  atomic_store_explicit(&vgo, 1, memory_order_release);
  pthread_create(&u, 0, u_main, 0);
  barrier_wait(&b2);
  barrier_wait(&b3);
  void *h = dlopen(argv[1], RTLD_NOW);
  if (!h) {
    fprintf(stderr, "dlopen: %s\n", dlerror());
    return 1;
  }
  touch = (void (*)(void))dlsym(h, "b_touch");
  barrier_wait(&b4);
  pthread_join(t, 0);
  pthread_join(u, 0);
  barrier_wait(&bv);
  pthread_join(v, 0);
  fprintf(stderr, "SKIP at=%d w_done=%d\n", at, w_done);
  fprintf(stderr, "DONE\n");
  return 0;
}
#endif

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: SKIP at=1 w_done=0
// CHECK: DONE

// MUTANT-NOT: WARNING: ThreadSanitizer: data race
// MUTANT: SKIP at=1 w_done=1
// MUTANT: DONE

// CONTROL: WARNING: ThreadSanitizer: data race
// CONTROL: SKIP at=1 w_done=1
// CONTROL: DONE

// STOCK: WARNING: ThreadSanitizer: data race
// STOCK: DONE
