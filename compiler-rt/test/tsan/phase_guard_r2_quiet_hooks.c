// R2: a thread still quiet after the latch is not done, so its hot hooks keep
// recording. M skips while W is quiet, then latches the mode
// (__tsan_phase_latch_off) and releases (the hooks settle). W, still quiet,
// acquires the registered word (a may-stay access: it stays quiet), makes an
// uncovered blocking call (usleep: PhaseBlocking marks its wake) and creates U,
// which ends its quiet period with the check: W never acquired M's release, so
// a violation, whose cause is the blocking call. The mutant done-ignores-quiet
// makes W done at that acquire, so PhaseBlocking is not called and the cause
// reads spurious-or-unseen. Precision only: a quiet thread's skipped hooks
// record wakes, which nothing reads for soundness after the latch (A66 F3);
// the trap and the check at the creation run in both.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-phase-quiet-words -mllvm -tsan-phase-guard-spec=%S/phase_guard_r3_atomic.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=done-ignores-quiet %deflake %run %t 2>&1 \
// RUN:   | FileCheck %s --check-prefix=MUTANT
#include "test.h"
#include <stdatomic.h>

int __tsan_phase_skipping(void) __attribute__((weak));
void __tsan_phase_latch_off(void) __attribute__((weak));
int __tsan_phase_thread_done(void) __attribute__((weak));
_Atomic int flag, go;
_Atomic long word;

static void *nothing(void *arg) { return 0; }

static void *waiter(void *arg) {
  atomic_store_explicit(&flag, 1, memory_order_seq_cst); // begins its quiet period
  barrier_wait(&barrier);                                 // invisible: M skips
  barrier_wait(&barrier);                                 // M has latched
  (void)atomic_load_explicit(&word, memory_order_acquire); // registered: stays quiet
  int done = __tsan_phase_thread_done();
  usleep(1000);
  pthread_t u;
  pthread_create(&u, 0, nothing, 0); // ends the quiet period, with the check
  pthread_join(u, 0);
  fprintf(stderr, "W done-at-acquire=%d\n", done);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  pthread_t t;
  pthread_create(&t, 0, waiter, 0);
  while (atomic_load_explicit(&flag, memory_order_seq_cst) == 0) {
  }
  usleep(20000);
  (void)atomic_load_explicit(&flag, memory_order_seq_cst);
  int at = __tsan_phase_skipping();
  barrier_wait(&barrier);
  __tsan_phase_latch_off();
  atomic_store_explicit(&go, 1, memory_order_release); // the hooks settle
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "SKIP at=%d\n", at);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: phase-guard violation
// CHECK: W done-at-acquire=0
// CHECK: SKIP at=1
// CHECK: ThreadSanitizer: phase guard: {{.*}}violations=1 (spurious-or-unseen 0, wait-object 0, blocking 1)

// MUTANT: WARNING: ThreadSanitizer: phase-guard violation
// MUTANT: W done-at-acquire=1
// MUTANT: SKIP at=1
// MUTANT: ThreadSanitizer: phase guard: {{.*}}violations=1 (spurious-or-unseen 1, wait-object 0, blocking 0)
