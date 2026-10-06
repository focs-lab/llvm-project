// The phase guard turns itself off when the main thread has begun no skip
// interval phase_guard_selfoff_ms after its first thread creation: a latch (cause self-off)
// that also clears the hooks. The busy thread releases a mutex over and over
// and touches g after each release, so it never stays quiet and M never skips.
// The quiet thread releases once (its trap is armed) and then waits on an
// invisible barrier; after the self-off it reads x, which M wrote without any
// synchronization. Its trap must still be taken (the access paths keep the
// trap after the hooks are off): the read ends its quiet period and is
// checked, so the race with M's write is reported. With self-off disabled the
// mode stays on and the same race is reported. In the PRE build M locks and unlocks a
// mutex before its first pthread_create, an acquire that begins a vacuous skip
// interval while it is the only thread (A62 P1); only intervals begun after the
// first creation count, so the mode still turns itself off. The plain build
// has no phase guard in its module: the mode latches off at initialization
// (plain-init), and the hooks go off with it, since M never skipped.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_skip_word.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=50 %deflake %run %t 2>&1 | FileCheck %s --check-prefix=OFF
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=0 %deflake %run %t 2>&1 | FileCheck %s --check-prefix=ON
// RUN: %clang_tsan -O1 %s -o %t.pre -DPRE -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_skip_word.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=50 %deflake %run %t.pre 2>&1 | FileCheck %s --check-prefix=PRE
// RUN: %clang_tsan -O1 %s -o %t.plain
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=0 %deflake %run %t.plain 2>&1 | FileCheck %s --check-prefix=PLAIN
#include "test.h"
#include <stdatomic.h>

_Atomic int flag;
_Atomic int stop;
pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
long g, x;

static void *busy(void *arg) {
  while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
    pthread_mutex_lock(&mu);
    pthread_mutex_unlock(&mu);
    g++; // after the release: never quiet for long
  }
  return 0;
}

static void *quiet(void *arg) {
  atomic_store_explicit(&flag, 1, memory_order_seq_cst); // a release: quiet
  barrier_wait(&barrier); // waits without acquiring anything of M's
  (void)*(volatile long *)&x;
  return 0;
}

int main() {
#ifdef PRE
  pthread_mutex_lock(&mu); // an acquire while M is the only thread
  pthread_mutex_unlock(&mu);
#endif
  barrier_init(&barrier, 2);
  pthread_t b, q;
  pthread_create(&b, 0, busy, 0);
  pthread_create(&q, 0, quiet, 0);
  while (atomic_load_explicit(&flag, memory_order_relaxed) == 0) {
  }
  usleep(200000); // past phase_guard_selfoff_ms=50, with the busy thread's releases
  *(volatile long *)&x = 1;
  barrier_wait(&barrier);
  pthread_join(q, 0);
  atomic_store_explicit(&stop, 1, memory_order_relaxed);
  pthread_join(b, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// OFF-NOT: phase-guard violation
// OFF: WARNING: ThreadSanitizer: data race
// OFF: Previous write of size 8 at {{.*}} by main thread
// OFF: DONE
// OFF: ThreadSanitizer: phase guard: skip-intervals=0 {{.*}}latch=off {{.*}}latch-cause=self-off {{.*}}hooks=off

// PLAIN: WARNING: ThreadSanitizer: data race
// PLAIN: DONE
// PLAIN: ThreadSanitizer: phase guard: skip-intervals=0 {{.*}}latch=off {{.*}}latch-cause=plain-init {{.*}}hooks=off

// PRE-NOT: phase-guard violation
// PRE: WARNING: ThreadSanitizer: data race
// PRE: DONE
// PRE: ThreadSanitizer: phase guard: skip-intervals=1 {{.*}}latch=off {{.*}}latch-cause=self-off {{.*}}hooks=off

// ON-NOT: phase-guard violation
// ON: WARNING: ThreadSanitizer: data race
// ON: DONE
// ON: ThreadSanitizer: phase guard: skip-intervals=0 {{.*}}latch=on {{.*}}latch-cause=none
