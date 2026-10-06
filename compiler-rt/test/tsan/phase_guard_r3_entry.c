// R3: a module built with the phase options but without -tsan-inline-hit-test
// calls the phase entries (all eight here) for M's plain
// accesses, and they skip on the fast state's single bit as the inline =fs test
// does. The waiter stores its flag (a release that begins its quiet period), M
// acquires it and skips; M writes g, i, s, c (8, 4, 2, 1 bytes) and reads h,
// hi, hs, hc while the waiter, which never acquires anything of M's, writes all
// of them after an invisible barrier (every phase entry is called).
//   real runtime: a phase-guard violation (the quiet-end check), exit nonzero;
//   mutant no-unpark-check (no quiet-end check): no report at all, so the
//     entries skipped (an entry that ignored the bit would check, and the races
//     would be reported);
//   no phase options (stock entries): the races are reported.
// The control (skip-single=front: the plain entries) reports the races under the
// mutant while M skips, so the mutant run tells a skipping entry from one that
// checks. The excluded twin (-DEXCL, ex under exclude-all): M's write of ex keeps the
// plain entry, which checks it while M skips: the race is reported even under
// the mutant (A65, check 6).
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-phase-quiet-words -mllvm -tsan-phase-guard-spec=%S/phase_guard_r3_none.spec
// RUN: llvm-objdump -d --no-show-raw-insn %t | FileCheck %s --check-prefix=ENTRY
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=phase_guard=1 not %run %t > /dev/null 2>&1
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=no-unpark-check %run %t 2>&1 \
// RUN:   | FileCheck %s --check-prefix=MUTANT
// RUN: %clang_tsan -O1 %s -o %t.stock && %deflake %run %t.stock 2>&1 | FileCheck %s --check-prefix=STOCK
// The control for the mutant run: the same phase options with skip-single=front
// (no phase entries, the plain ones); M skips (at=1) but nothing obeys the bit,
// so even the mutant reports the races. An entry that ignored the bit would
// behave so.
// RUN: %clang_tsan -O1 %s -o %t.front -mllvm -tsan-phase-quiet-words -mllvm -tsan-inline-hit-test-skip-single=front \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_r3_none.spec
// RUN: llvm-objdump -d --no-show-raw-insn %t.front | FileCheck %s --check-prefix=FRONTENTRY
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=no-unpark-check %deflake %run %t.front 2>&1 \
// RUN:   | FileCheck %s --check-prefix=FRONTMUT
// RUN: %clang_tsan -O1 %s -DEXCL -o %t.ex -mllvm -tsan-phase-quiet-words -mllvm -tsan-phase-guard-spec=%S/phase_guard_r3_excl.spec
// RUN: llvm-objdump -d --no-show-raw-insn %t.ex | FileCheck %s --check-prefix=EXENTRY
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=no-unpark-check %deflake %run %t.ex 2>&1 \
// RUN:   | FileCheck %s --check-prefix=EXMUTANT
#include "test.h"
#include <stdatomic.h>

int __tsan_phase_skipping(void) __attribute__((weak));
_Atomic int flag, other;
long g, h, ex;
char c, hc;
short s, hs;
int i, hi;
volatile long sink;

static void *waiter(void *arg) {
  atomic_store_explicit(&flag, 1, memory_order_seq_cst);
  barrier_wait(&barrier); // waits without acquiring anything of M's
#ifdef EXCL
  ex = 2;
#else
  g = 2;
  c = 2;
  s = 2;
  i = 2;
  h = 2;
  hc = 2;
  hs = 2;
  hi = 2;
#endif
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
  int at = __tsan_phase_skipping ? __tsan_phase_skipping() : -1;
#ifdef EXCL
  ex = 1;
#else
  g = 1;
  c = 1;
  s = 1;
  i = 1;
  sink = h + hc + hs + hi;
#endif
  atomic_store_explicit(&other, 1, memory_order_seq_cst); // ends M's skip
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "SKIP at=%d\n", at);
  return 0;
}

// ENTRY-DAG: call{{.*}}<__tsan_phase_write8>
// ENTRY-DAG: call{{.*}}<__tsan_phase_write4>
// ENTRY-DAG: call{{.*}}<__tsan_phase_write2>
// ENTRY-DAG: call{{.*}}<__tsan_phase_write1>
// ENTRY-DAG: call{{.*}}<__tsan_phase_read8>
// ENTRY-DAG: call{{.*}}<__tsan_phase_read4>
// ENTRY-DAG: call{{.*}}<__tsan_phase_read2>
// ENTRY-DAG: call{{.*}}<__tsan_phase_read1>

// CHECK: WARNING: ThreadSanitizer: phase-guard violation
// CHECK: SKIP at=1
// CHECK: ThreadSanitizer: phase guard: skip-intervals={{[1-9][0-9]*}} {{.*}}violations=1

// MUTANT-NOT: WARNING: ThreadSanitizer
// MUTANT: SKIP at=1
// MUTANT: ThreadSanitizer: phase guard: skip-intervals={{[1-9][0-9]*}} {{.*}}violations=0

// STOCK: WARNING: ThreadSanitizer: data race

// FRONTENTRY-NOT: call{{.*}}<__tsan_phase_{{read|write}}
// FRONTMUT: WARNING: ThreadSanitizer: data race
// FRONTMUT: SKIP at=1

// EXENTRY: <main>:
// EXENTRY: call{{.*}}<__tsan_write8>

// EXMUTANT: WARNING: ThreadSanitizer: data race
// EXMUTANT: Location is global 'ex'
// EXMUTANT: SKIP at=1
