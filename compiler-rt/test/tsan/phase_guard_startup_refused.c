// The phase guard: __tsan_phase_startup_end that arms no start-up trap must
// end the attested-start waiver (A62 L1). The worker's start routine is
// attested (AUTO: its start-up region passes as it stands) and its region ends
// at an atomic release store to a field of its heap argument, which nothing
// registers; the compiler puts __tsan_phase_startup_end in front of it. With
// the trap armed, the store's own access ends the waiver. The mutant
// refuse-move-epoch makes the epoch move refuse, so no trap is armed (the
// corner of a slot re-attached at kEpochLast); the waiver must end all the
// same. Either way the worker's first quiet period is not acknowledged (M
// never acquires it), M does not skip, and its plain read of the field is
// checked: the race with the store is reported. A waiver left open would let
// M skip the read and lose it: the no-end-waiver mutant, which refuses the
// move and leaves the waiver standing, shows that this test sees it (SKIP
// at=1, no report). Every run checks that the worker was attested
// (attests=1/256): an unattested worker gives the passing output with or
// without the fix (A62b L1). Stock reports the race.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 \
// RUN:   -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_startup_refused.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=refuse-move-epoch %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=no-end-waiver %run %t 2>&1 | FileCheck %s --check-prefix=NOEND
// RUN: %clang_tsan -O1 %s -o %t.stock && %deflake %run %t.stock 2>&1 | FileCheck %s --check-prefix=STOCK
#include "test.h"
#include <stdatomic.h>
#include <stdlib.h>

int __tsan_phase_skipping(void) __attribute__((weak));
struct w {
  _Atomic int ready;
};
_Atomic int t_stop;

void *t_main(void *arg) {
  struct w *w = arg;
  atomic_store_explicit(&w->ready, 1, memory_order_release); // the region's end
  while (!atomic_load_explicit(&t_stop, memory_order_relaxed)) {
  }
  return 0;
}

int main() {
  struct w *w = malloc(sizeof *w);
  atomic_init(&w->ready, 0);
  pthread_t t;
  pthread_create(&t, 0, t_main, w);
  usleep(20000); // t_main has stored and spins on its stop flag
  (void)atomic_load_explicit(&t_stop, memory_order_seq_cst); // M evaluates
  int at = __tsan_phase_skipping ? __tsan_phase_skipping() : -1;
  int r = *(volatile int *)&w->ready;
  usleep(20000);
  fprintf(stderr, "SKIP at=%d r=%d\n", at, r);
  atomic_store_explicit(&t_stop, 1, memory_order_relaxed);
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: SKIP at=0 r=1
// CHECK: ThreadSanitizer: phase guard: {{.*}}latch=on violations=0 {{.*}}attests=1/256

// NOEND-NOT: WARNING: ThreadSanitizer
// NOEND: SKIP at=1 r=1
// NOEND: ThreadSanitizer: phase guard: {{.*}}latch=on violations=0 {{.*}}attests=1/256

// STOCK: WARNING: ThreadSanitizer: data race
