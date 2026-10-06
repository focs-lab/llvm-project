// The phase guard: the main thread's skip carries the fast state's single bit,
// which lies where the shadow word keeps its read bit. MemoryAccess runs its
// hit test first, on a word built without that bit (and without the ignore
// bit, the word's is_atomic): with it, the main thread's write through the
// runtime would read as a read, hit its own read of the same word at the same
// epoch, and go unrecorded. The waiter's later read then meets only M's read
// and its race with M's write is lost. Built without the inline hit test, so
// every access goes through MemoryAccess. M skips (the waiter's release began
// its quiet period and M acquired it); the waiter stops waiting without
// acquiring anything of M's and reads x: a phase-guard violation, and the race
// with M's write. Stock reports the race.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_skip_word.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t.stock && %deflake %run %t.stock 2>&1 | FileCheck %s --check-prefix=STOCK
#include "test.h"
#include <stdatomic.h>

int __tsan_phase_skipping(void) __attribute__((weak));
void __tsan_read8(void *addr);
void __tsan_write8(void *addr);
_Atomic int flag;
long x;

static void *waiter(void *arg) {
  atomic_store_explicit(&flag, 1, memory_order_seq_cst);
  barrier_wait(&barrier); // waits without acquiring anything of M's
  (void)*(volatile long *)&x;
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
  // The runtime's own entries, which a skipping M still checks: a read, then
  // a write of the same word at the same epoch (no synchronization between).
  __tsan_read8(&x);
  __tsan_write8(&x);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "SKIP at=%d\n", at);
  return 0;
}

// CHECK-DAG: WARNING: ThreadSanitizer: phase-guard violation
// CHECK-DAG: WARNING: ThreadSanitizer: data race
// CHECK-DAG: Previous write of size 8 at {{.*}} by main thread
// CHECK: SKIP at=1

// STOCK: WARNING: ThreadSanitizer: data race
// STOCK: Previous write of size 8 at {{.*}} by main thread
