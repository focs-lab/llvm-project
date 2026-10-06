// R3 variant of phase_guard_atomic_hole_split.c (the overlay's test, built there with -tsan-inline-hit-test): both units
// built with the phase options alone, without the inline test. The word is a registered object (park-atomic), which
// the phase entries never take: the quiet thread's plain read goes through the plain __tsan_read8 and MemoryAccess,
// whose hit test runs on a word without the ignore bit (ClearSkipBits, A47a M1).
// That word cannot equal the thread's atomic record: the read reaches the trap, M is skipping, and a phase-guard
// violation is reported. Were the ignore bit kept on this path, the read would hit the atomic record and the run would be
// clean. The mutant no-unpark-check (no quiet-end check) reports nothing, so the violation is the check's.
// RUN: %clang_tsan -O1 -DUNIT2 -c %s -o %t.u2.o -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_r3_atomic.spec
// RUN: %clang_tsan -O1 %s %t.u2.o -o %t -mllvm -tsan-phase-quiet-words -mllvm -tsan-phase-guard-spec=%S/phase_guard_r3_atomic.spec
// RUN: llvm-objdump -d --no-show-raw-insn %t | FileCheck %s --check-prefix=ENTRY
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=no-unpark-check %run %t 2>&1 \
// RUN:   | FileCheck %s --check-prefix=MUTANT

#ifdef UNIT2
// The parked word, under another name, as a plain long.
extern long word_plain __asm__("word");
long read_word_plain(void) { return word_plain; }
#else
#include "test.h"
#include <stdatomic.h>

int __tsan_phase_skipping(void) __attribute__((weak));
long read_word_plain(void);
_Atomic int flag;
_Atomic long word;
volatile long sink;

static void *reader(void *arg) {
  atomic_store_explicit(&flag, 1, memory_order_seq_cst); // begins its quiet period
  barrier_wait(&barrier);
  (void)atomic_load_explicit(&word, memory_order_relaxed);
  sink = read_word_plain(); // the same granule, the same epoch
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  pthread_t t;
  pthread_create(&t, 0, reader, 0);
  while (atomic_load_explicit(&flag, memory_order_seq_cst) == 0) {
  }
  usleep(20000);
  (void)atomic_load_explicit(&flag, memory_order_seq_cst);
  int at = __tsan_phase_skipping ? __tsan_phase_skipping() : -1;
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "SKIP at=%d\n", at);
  return 0;
}
#endif

// ENTRY: <read_word_plain>:
// ENTRY-NOT: ret
// ENTRY-NOT: <__tsan_phase_
// ENTRY: call{{.*}}<__tsan_read8>

// CHECK: WARNING: ThreadSanitizer: phase-guard violation
// CHECK: SKIP at=1
// CHECK: ThreadSanitizer: phase guard: skip-intervals={{[1-9][0-9]*}} {{.*}}latch=off violations=1

// MUTANT-NOT: WARNING: ThreadSanitizer
// MUTANT: SKIP at=1
// MUTANT: ThreadSanitizer: phase guard: skip-intervals={{[1-9][0-9]*}} {{.*}}violations=0
