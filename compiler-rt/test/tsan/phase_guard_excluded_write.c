// The phase guard: an excluded object registered for the runtime's range skip
// (kind 5, exclude-writes, under -tsan-phase-register-excluded) never keeps a
// quiet thread quiet. A quiet thread's memset of w, a range write through the
// runtime, must end its quiet period, although w is registered: M skips its
// read of w (exclude-writes keeps only M's writes checked), so a write that
// stayed quiet would race unseen with that skipped read. The runtime reports a
// phase-guard violation, or the race itself where M's read was checked; never
// silent. Stock reports the race. The control: M skips at its read.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 \
// RUN:   -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_excluded_write.spec -mllvm -tsan-phase-register-excluded
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t.stock && %deflake %run %t.stock 2>&1 | FileCheck %s --check-prefix=STOCK
#include "test.h"
#include <stdatomic.h>
#include <string.h>

int __tsan_phase_skipping(void) __attribute__((weak));
_Atomic int flag;
long w;
volatile long sink;

static void *writer(void *arg) {
  atomic_store_explicit(&flag, 1, memory_order_seq_cst); // begins its quiet period
  barrier_wait(&barrier); // after M's read; it orders nothing
  size_t n = sizeof w;
  __asm__ volatile("" : "+r"(n)); // keeps the memset a runtime range write
  memset(&w, 1, n);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  pthread_t t;
  pthread_create(&t, 0, writer, 0);
  while (atomic_load_explicit(&flag, memory_order_seq_cst) == 0) {
  }
  usleep(20000);
  (void)atomic_load_explicit(&flag, memory_order_seq_cst);
  int at = __tsan_phase_skipping ? __tsan_phase_skipping() : -1;
  sink = w;
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "SKIP at=%d\n", at);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: {{data race|phase-guard violation}}
// CHECK: SKIP at=1

// STOCK: WARNING: ThreadSanitizer: data race
// STOCK: SKIP at=0
