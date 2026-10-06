// The phase guard turns itself off when what the main thread saves by skipping
// is small against what the other threads pay to enter and leave their quiet
// periods (cause self-off-cost; phase_guard_selfoff_cost_ns).
// Default build, a blocking worker pool: two workers wait on a condition
// variable (a release of its mutex: quiet), M takes the mutex while both wait
// (an acquire of their releases: a skip interval after the first creation, so
// the time-based self-off does not apply), then broadcasts and unlocks, which
// ends the interval, and the workers acquire that release. Then the workers
// play ping-pong over two pipes, a release and a blocking read per message,
// while M sleeps: thousands of quiet periods per
// window and no CPU time of M's, so the mode latches off with cause
// self-off-cost and the hooks stay on. M then writes x without
// synchronization and a worker reads it: checks run as without the guard,
// and the race is reported. With the cost test disabled (COSTOFF) the mode
// stays on and the race is reported too.
// The WATCH build adds the case soundness depends on (A62c L3): a watcher W,
// quiet and acknowledged across M's skip interval (a release store to
// registered wready, then a spin on registered wflag), and M's write of y
// inside the interval, which is skipped. After the cost latch M sets wflag
// without a release and W reads y: W is not ordered after the end of the skip,
// so its quiet-end check reports the phase-guard violation (stock reports the
// race on y). With the no-unpark-check mutant the run is silent: the loss the
// check exists for. In the WCREATE build W creates a thread that reads y
// instead: the creation ends W's quiet period with the check (the hooks stay
// on after a cost latch), so the violation is reported at the creation.
// The BUSY build has M's shape in Redis: a worker spins on a registered atomic
// (quiet), M acquires the worker's last release (a skip interval), works for
// a while with nothing to release, then hands the worker a job with a release
// store; the worker does it and releases again. Every window has thousands of
// quiet periods, but M's CPU time while it may skip is far above the
// threshold per period, so the mode stays on.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-inline-hit-test \
// RUN:   -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_selfoff_cost.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=50 %deflake %run %t 2>&1 | FileCheck %s --check-prefix=OFF
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=50:phase_guard_selfoff_cost_ns=0 %deflake %run %t 2>&1 | FileCheck %s --check-prefix=COSTOFF
// RUN: %clang_tsan -O1 %s -o %t.watch -DWATCH -mllvm -tsan-inline-hit-test \
// RUN:   -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_selfoff_cost.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=50 %deflake %run %t.watch 2>&1 | FileCheck %s --check-prefix=WATCH
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=50:phase_guard_test_mutant=no-unpark-check %deflake %run %t.watch 2>&1 | FileCheck %s --check-prefix=LOSS
// RUN: %clang_tsan -O1 %s -o %t.wcreate -DWATCH -DWCREATE -mllvm -tsan-inline-hit-test \
// RUN:   -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_selfoff_cost.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=50 %deflake %run %t.wcreate 2>&1 | FileCheck %s --check-prefix=WCREATE
// RUN: %clang_tsan -O1 %s -o %t.wstock -DWATCH && %deflake %run %t.wstock 2>&1 | FileCheck %s --check-prefix=WSTOCK
// RUN: %clang_tsan -O1 %s -o %t.busy -DBUSY -mllvm -tsan-inline-hit-test \
// RUN:   -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_selfoff_cost.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_selfoff_ms=50 %run %t.busy 2>&1 | FileCheck %s --check-prefix=BUSY
#include "test.h"
#include <stdatomic.h>
#include <time.h>

_Atomic int stop;
pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
_Atomic int pending, wready, wflag;
int waiting, go;
long y;
int p1[2], p2[2];
long x;
long work[4096];

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

#ifndef BUSY
static void *ping(void *arg) {
  long id = (long)arg;
  char c = 0;
  pthread_mutex_lock(&m);
  waiting++;
  while (!go)
    pthread_cond_wait(&cv, &m); // releases m: quiet until M's broadcast
  pthread_mutex_unlock(&m);
  while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
    if (id == 0) {
      write(p1[1], &c, 1);
      read(p2[0], &c, 1);
    } else {
      read(p1[0], &c, 1);
      write(p2[1], &c, 1);
    }
  }
  // Unblock the other side's last read, whichever side saw stop first (the
  // pipes buffer it; an unread byte is harmless).
  write(id == 0 ? p1[1] : p2[1], &c, 1);
  if (id == 0)
    (void)*(volatile long *)&x;
  return 0;
}

#ifdef WATCH
static void *wchild(void *arg) {
  fprintf(stderr, "Y %ld\n", *(volatile long *)&y);
  return 0;
}

static void *watcher(void *arg) {
  atomic_store_explicit(&wready, 1, memory_order_release); // quiet
  while (!atomic_load_explicit(&wflag, memory_order_acquire)) {
  }
#  ifdef WCREATE
  pthread_t c;
  pthread_create(&c, 0, wchild, 0); // ends W's quiet period, with the check
  pthread_join(c, 0);
#  else
  fprintf(stderr, "Y %ld\n", *(volatile long *)&y); // ends it, with the check
#  endif
  return 0;
}
#endif

int main() {
  pipe(p1);
  pipe(p2);
#ifdef WATCH
  pthread_t w;
  pthread_create(&w, 0, watcher, 0);
  while (!atomic_load_explicit(&wready, memory_order_acquire)) {
  } // M acknowledges W's quiet period
#endif
  pthread_t t[2];
  for (long i = 0; i < 2; i++)
    pthread_create(&t[i], 0, ping, (void *)i);
  for (;;) {
    pthread_mutex_lock(&m); // with both waiting: M's skip interval begins
    if (waiting == 2)
      break; // M's skip interval: both workers and W are quiet
    pthread_mutex_unlock(&m);
    usleep(1000);
  }
  *(volatile long *)&y = 1; // skipped
  go = 1;
  pthread_cond_broadcast(&cv); // ends the interval; the workers acquire m
  pthread_mutex_unlock(&m);
  usleep(300000); // windows of phase_guard_selfoff_ms=50 with the ping-pong
  *(volatile long *)&x = 1;
#ifdef WATCH
  atomic_store_explicit(&wflag, 1, memory_order_relaxed); // no release
  pthread_join(w, 0);
#endif
  atomic_store_explicit(&stop, 1, memory_order_relaxed);
  for (int i = 0; i < 2; i++)
    pthread_join(t[i], 0);
  fprintf(stderr, "DONE\n");
  return 0;
}
#else
long jobs;

static void *worker(void *arg) {
  for (;;) {
    int v;
    while (!(v = atomic_load_explicit(&pending, memory_order_acquire))) {
    }
    if (v == 2)
      return 0;
    jobs++; // the job
    atomic_store_explicit(&pending, 0, memory_order_release); // quiet
  }
}

int main() {
  pthread_t t;
  pthread_create(&t, 0, worker, 0);
  long sum = 0;
  const double end = now_ms() + 300;
  while (now_ms() < end) {
    while (atomic_load_explicit(&pending, memory_order_acquire)) {
    } // the worker's release: M evaluates, the worker is quiet
    for (int r = 0; r < 8; r++)
      for (int i = 0; i < 4096; i++)
        sum += work[i] += i; // M's own work, while it may skip
    atomic_store_explicit(&pending, 1, memory_order_release); // a job
  }
  while (atomic_load_explicit(&pending, memory_order_acquire)) {
  }
  atomic_store_explicit(&pending, 2, memory_order_release);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", sum > 0 && jobs > 0);
  return 0;
}
#endif

// OFF-NOT: phase-guard violation
// OFF: WARNING: ThreadSanitizer: data race
// OFF: Previous write of size 8 at {{.*}} by main thread
// OFF: DONE
// OFF: ThreadSanitizer: phase guard: skip-intervals=1 {{.*}}latch=off {{.*}}latch-cause=self-off-cost {{.*}}cost-ns={{[0-9]+}}/300 {{.*}}hooks=on

// COSTOFF-NOT: phase-guard violation
// COSTOFF: WARNING: ThreadSanitizer: data race
// COSTOFF: DONE
// COSTOFF: ThreadSanitizer: phase guard: skip-intervals={{[1-9][0-9]*}} {{.*}}latch=on {{.*}}latch-cause=none {{.*}}cost-ns=none/0 {{.*}}hooks=on

// WATCH: WARNING: ThreadSanitizer: phase-guard violation
// WATCH: Thread T{{[0-9]+}} ends its quiet period (a recorded access) without having acquired the main thread's release that ended the skip
// WATCH: Y 1
// WATCH: DONE
// WATCH: ThreadSanitizer: phase guard: skip-intervals={{[1-9]}} {{.*}}latch=off violations=1 {{.*}}latch-cause=self-off-cost {{.*}}hooks=on

// LOSS-NOT: phase-guard violation
// LOSS: Y 1
// LOSS-NOT: phase-guard violation
// LOSS: DONE
// LOSS: ThreadSanitizer: phase guard: skip-intervals={{[1-9]}} {{.*}}latch=off violations=0 {{.*}}latch-cause=self-off-cost {{.*}}hooks=on

// WCREATE: WARNING: ThreadSanitizer: phase-guard violation
// WCREATE: Thread T{{[0-9]+}} ends its quiet period
// WCREATE: Y 1
// WCREATE: DONE
// WCREATE: ThreadSanitizer: phase guard: skip-intervals={{[1-9]}} {{.*}}latch=off violations=1 {{.*}}latch-cause=self-off-cost {{.*}}hooks=on

// WSTOCK: WARNING: ThreadSanitizer: data race
// WSTOCK: Previous write of size 8 at {{.*}} by main thread
// WSTOCK: Y 1

// BUSY-NOT: WARNING: ThreadSanitizer
// BUSY: DONE 1
// BUSY: ThreadSanitizer: phase guard: {{.*}}latch=on {{.*}}latch-cause=none {{.*}}cost-ns={{[0-9][0-9][0-9][0-9]+}}/300 {{.*}}hooks=on
