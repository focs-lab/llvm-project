// R2: the main thread becomes done only with its bit clear (A66 condition 5).
// M skips while W is quiet; W latches the mode while M still skips, either by
// __tsan_phase_latch_off (a compiler latch) or by a violation (a plain write of
// x, which W's trap checks while M skips: -DVIOL), and then releases the
// registered word (a may-stay access: W stays quiet), which settles the hooks.
// M, which made no sync call in between (an invisible barrier), then acquires
// the word: its hook's body clears the bit, and __tsan_phase_skipping() reads 0.
// The mutant done-ignores-mbit makes M done at that hook's entry, its bit set:
// the body does not run and M keeps skipping (1); after a violation latch the
// quiet-end check is suppressed, so races with what M then skips would be lost.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-phase-quiet-words -mllvm -tsan-phase-guard-spec=%S/phase_guard_r3_atomic.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=done-ignores-mbit %run %t 2>&1 \
// RUN:   | FileCheck %s --check-prefix=MUTANT
// RUN: %clang_tsan -O1 %s -DVIOL -o %t.v -mllvm -tsan-phase-quiet-words -mllvm -tsan-phase-guard-spec=%S/phase_guard_r3_atomic.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %deflake %run %t.v 2>&1 | FileCheck %s --check-prefix=VIOL
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=done-ignores-mbit %deflake %run %t.v 2>&1 \
// RUN:   | FileCheck %s --check-prefix=VMUTANT
#include "test.h"
#include <stdatomic.h>

int __tsan_phase_skipping(void) __attribute__((weak));
void __tsan_phase_latch_off(void) __attribute__((weak));
_Atomic int flag;
_Atomic long word;
long x;

static void *waiter(void *arg) {
  atomic_store_explicit(&flag, 1, memory_order_seq_cst); // begins its quiet period
  barrier_wait(&barrier);                                 // invisible: M skips
#ifdef VIOL
  x = 1; // a recorded access while M skips: a violation, which latches
#else
  __tsan_phase_latch_off();
#endif
  atomic_store_explicit(&word, 1, memory_order_release); // registered: settles the hooks
  barrier_wait(&barrier);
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
  barrier_wait(&barrier); // W latched and released; M made no sync call since
  int before = __tsan_phase_skipping();
  (void)atomic_load_explicit(&word, memory_order_acquire);
  int after = __tsan_phase_skipping();
  pthread_join(t, 0);
  fprintf(stderr, "SKIP at=%d before=%d after=%d\n", at, before, after);
  return 0;
}

// CHECK: SKIP at=1 before=1 after=0
// MUTANT: SKIP at=1 before=1 after=1
// VIOL: WARNING: ThreadSanitizer: phase-guard violation
// VIOL: SKIP at=1 before=1 after=0
// VMUTANT: WARNING: ThreadSanitizer: phase-guard violation
// VMUTANT: SKIP at=1 before=1 after=1
