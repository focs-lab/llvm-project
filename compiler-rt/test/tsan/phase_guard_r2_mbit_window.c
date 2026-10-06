// R2: the main thread's done check refuses done while its skip bit is set
// (A66 condition 5; A66b L1: the line itself). The window: M's acquire runs
// Evaluate, which sets the bit (W quiet and acknowledged), and before M's done
// check another thread latches the mode and settles the hooks. The test option
// phase_guard_test_done_pause holds that window open once: W, still quiet,
// waits until M is paused (__tsan_phase_testonly_done_paused, no sync), latches
// (__tsan_phase_latch_off), releases the registered word (a may-stay access:
// it stays quiet; the hooks settle) and resumes M. Real runtime: M is not done
// after that acquire, and its next acquire clears the bit (after=0). The mutant
// no-mbit-check deletes the bit test: M is done with its bit set, its next
// acquire's hook is not called, and M keeps skipping (after=1).
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-phase-quiet-words -mllvm -tsan-phase-guard-spec=%S/phase_guard_r3_atomic.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_done_pause=1 %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_done_pause=1:phase_guard_test_mutant=no-mbit-check \
// RUN:   %run %t 2>&1 | FileCheck %s --check-prefix=MUTANT
#include "test.h"
#include <stdatomic.h>

int __tsan_phase_skipping(void) __attribute__((weak));
void __tsan_phase_latch_off(void) __attribute__((weak));
int __tsan_phase_thread_done(void) __attribute__((weak));
int __tsan_phase_testonly_done_paused(void) __attribute__((weak));
void __tsan_phase_testonly_done_resume(void) __attribute__((weak));
_Atomic int flag;
_Atomic long word;
invisible_barrier_t b1, b2;
int w_seen;
// W makes no recorded access after the latch: one would end its quiet period
// with the check, and W never acquired M's release (a violation, not the
// subject here). This store goes around TSan (no_sanitize instruments atomics,
// so a plain volatile one).
__attribute__((no_sanitize("thread"))) static void set_w_seen(int v) {
  *(volatile int *)&w_seen = v;
}

static void *waiter(void *arg) {
  atomic_store_explicit(&flag, 1, memory_order_seq_cst); // begins its quiet period
  barrier_wait(&b1);                                      // invisible
  // A pure spin: no recorded access and no blocking call. A blocking call
  // (usleep) would mark W woken and unready, and if it came before M's acquire
  // evaluates, M would not skip and the window would never open (one run in
  // 2000 did that: M before=0, W saw-pause=0).
  int seen = 0;
  for (long i = 0; i < 4000000000L && !(seen = __tsan_phase_testonly_done_paused());
       i++)
    __builtin_ia32_pause();
  __tsan_phase_latch_off();
  atomic_store_explicit(&word, 1, memory_order_release); // registered: settles the hooks
  __tsan_phase_testonly_done_resume();
  set_w_seen(seen);
  barrier_wait(&b2);
  return 0;
}

int main() {
  barrier_init(&b1, 2);
  barrier_init(&b2, 2);
  pthread_t t;
  pthread_create(&t, 0, waiter, 0);
  while (atomic_load_explicit(&flag, memory_order_relaxed) == 0) {
  }
  usleep(20000);
  barrier_wait(&b1);
  (void)atomic_load_explicit(&flag, memory_order_acquire); // Evaluate: skips; held in the window
  int before = __tsan_phase_skipping();
  int done = __tsan_phase_thread_done();
  (void)atomic_load_explicit(&flag, memory_order_acquire); // the next acquire
  int after = __tsan_phase_skipping();
  barrier_wait(&b2);
  pthread_join(t, 0);
  fprintf(stderr, "W saw-pause=%d\n", w_seen);
  fprintf(stderr, "M before=%d done=%d after=%d\n", before, done, after);
  return 0;
}

// CHECK-NOT: WARNING: ThreadSanitizer
// CHECK: W saw-pause=1
// CHECK: M before=1 done=0 after=0
// MUTANT: W saw-pause=1
// MUTANT: M before=1 done=1 after=1
