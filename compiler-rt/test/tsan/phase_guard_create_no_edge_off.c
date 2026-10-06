// The phase guard's check of a thread created without a creation edge must
// run with the hooks off too (A62b M1). M acquires while it is the only
// thread, which begins a skip interval, and writes g before the release that
// ends it: the write is skipped and leaves no record. The busy thread, created
// next, never stays quiet, so M begins no interval after the first creation.
// The hooks then go off: in the default build by self-off (no interval since
// the first creation),
// in the LATCH build by __tsan_phase_latch_off, which clears them at the busy
// thread's next release. A thread created inside AnnotateIgnoreSync has no
// creation edge, so nothing orders it after M's skipped write; its read of g
// is unordered with that write, which stock reports. The guard cannot check
// that read, so the creation itself is the violation, with the hooks off as
// with them on.
// Control (NOBRACKET): the same creation with its edge is ordered after the
// write, so nothing is reported, with the hooks off.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-inline-hit-test \
// RUN:   -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_skip_word.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=50 %deflake %run %t 2>&1 | FileCheck %s --check-prefix=OFF
// RUN: %clang_tsan -O1 %s -o %t.latch -DLATCH -mllvm -tsan-inline-hit-test \
// RUN:   -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_skip_word.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=0 %deflake %run %t.latch 2>&1 | FileCheck %s --check-prefix=LATCH
// RUN: %clang_tsan -O1 %s -o %t.nob -DNOBRACKET -mllvm -tsan-inline-hit-test \
// RUN:   -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_skip_word.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=50 %run %t.nob 2>&1 | FileCheck %s --check-prefix=NOB
// RUN: %clang_tsan -O1 %s -o %t.stock && %deflake %run %t.stock 2>&1 | FileCheck %s --check-prefix=STOCK
#include "test.h"
#include <stdatomic.h>

void AnnotateIgnoreSyncBegin(const char *f, int l);
void AnnotateIgnoreSyncEnd(const char *f, int l);
void __tsan_phase_latch_off(void) __attribute__((weak));
int __tsan_phase_hooks_on(void) __attribute__((weak));

_Atomic int stop;
pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER, m0 = PTHREAD_MUTEX_INITIALIZER;
long g, h;

static void *busy(void *arg) {
  while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
    pthread_mutex_lock(&mu);
    pthread_mutex_unlock(&mu);
    h++; // after the release: never quiet for long
  }
  return 0;
}

static void *child(void *arg) {
  long v = *(volatile long *)&g;
  fprintf(stderr, "CHILD %ld\n", v);
  return 0;
}

int main() {
  pthread_mutex_lock(&m0); // an acquire while M is the only thread: an interval
  *(volatile long *)&g = 1; // skipped (inside the interval: M's release ends it)
  pthread_mutex_unlock(&m0);
  pthread_t b, c;
  pthread_create(&b, 0, busy, 0);
#ifdef LATCH
  if (__tsan_phase_latch_off)
    __tsan_phase_latch_off();
#endif
  usleep(200000); // past phase_guard_selfoff_ms=50, with the busy thread's releases
  // The hooks must be off already at the creation (A62c L3): with them on,
  // PhaseThreadCreated would report it on the runtime before the fix too.
  fprintf(stderr, "HOOKS %d\n", __tsan_phase_hooks_on ? __tsan_phase_hooks_on() : -1);
#ifndef NOBRACKET
  AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
#endif
  pthread_create(&c, 0, child, 0);
#ifndef NOBRACKET
  AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
#endif
  pthread_join(c, 0);
  atomic_store_explicit(&stop, 1, memory_order_relaxed);
  pthread_join(b, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// OFF: HOOKS 0
// OFF: WARNING: ThreadSanitizer: phase-guard violation
// OFF: creates a thread in an ignore_sync region
// OFF: DONE
// OFF: ThreadSanitizer: phase guard: skip-intervals=1 {{.*}}latch=off {{.*}}latch-cause=self-off {{.*}}no-creation-edge=1 {{.*}}hooks=off

// LATCH: HOOKS 0
// LATCH: WARNING: ThreadSanitizer: phase-guard violation
// LATCH: creates a thread in an ignore_sync region
// LATCH: DONE
// LATCH: ThreadSanitizer: phase guard: skip-intervals=1 {{.*}}latch=off {{.*}}latch-cause=compiler-latch-off {{.*}}no-creation-edge=1 {{.*}}hooks=off

// NOB-NOT: WARNING: ThreadSanitizer
// NOB: HOOKS 0
// NOB: CHILD 1
// NOB: DONE
// NOB: ThreadSanitizer: phase guard: skip-intervals=1 {{.*}}latch=off {{.*}}latch-cause=self-off {{.*}}no-creation-edge=0 {{.*}}hooks=off

// STOCK: WARNING: ThreadSanitizer: data race
// STOCK: Previous write of size 8 at {{.*}} by main thread
// STOCK: DONE
