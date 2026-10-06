// R2: after a latch that keeps the hooks on (M skipped since the first
// creation), a thread that owes the phase runtime nothing becomes done and its
// hot sync hooks are not called. M skips while the worker is quiet; M latches
// the mode (__tsan_phase_latch_off, which also clears its bit) and releases go;
// the worker leaves its quiet period by acquiring go (the quiet-end check
// passes) and both threads wait until they are done, then run every gated
// class: mutex, rwlock, acquire load, release store, RMW, release and acq_rel
// CAS, cond signal and broadcast, sem post and wait (meant for Release and
// Acquire), an uncovered blocking call and a timed cond wait. Not reached by
// name here: MutexReadUnlock, ReleaseStore and ReleaseStoreAcquire (A66b L2);
// an ungated one among them would cost time, not soundness. The calls into the
// hooks they make there: 0. The mutant no-done never sets the flag, and the
// count grows.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-phase-quiet-words -mllvm -tsan-phase-guard-spec=%S/phase_guard_r3_none.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1:phase_guard_test_mutant=no-done %run %t 2>&1 \
// RUN:   | FileCheck %s --check-prefix=MUTANT
#include "test.h"
#include <stdatomic.h>
#include <semaphore.h>
#include <time.h>

int __tsan_phase_skipping(void) __attribute__((weak));
void __tsan_phase_latch_off(void) __attribute__((weak));
int __tsan_phase_thread_done(void) __attribute__((weak));
unsigned long long __tsan_phase_hook_calls(void) __attribute__((weak));
_Atomic int flag, go, a;
pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
long x;
sem_t sem;

static void exercise(void) {
  for (int i = 0; i < 100; i++) {
    pthread_mutex_lock(&mu);
    x++;
    pthread_mutex_unlock(&mu);
    pthread_rwlock_rdlock(&rw);
    pthread_rwlock_unlock(&rw);
    (void)atomic_load_explicit(&a, memory_order_acquire);
    atomic_store_explicit(&a, i, memory_order_release);
    atomic_fetch_add_explicit(&a, 1, memory_order_acq_rel);
    int e = atomic_load_explicit(&a, memory_order_relaxed);
    atomic_compare_exchange_strong_explicit(&a, &e, e + 1, memory_order_release,
                                            memory_order_relaxed);
    pthread_cond_signal(&cv);
    pthread_cond_broadcast(&cv);
    e = atomic_load_explicit(&a, memory_order_relaxed);
    atomic_compare_exchange_strong_explicit(&a, &e, e + 1, memory_order_acq_rel,
                                            memory_order_acquire);
    sem_post(&sem);
    sem_wait(&sem);
  }
  usleep(1);
  struct timespec ts = {0, 0};
  pthread_mutex_lock(&mu);
  pthread_cond_timedwait(&cv, &mu, &ts);
  pthread_mutex_unlock(&mu);
}

static void report(const char *who) {
  for (int i = 0; i < 2000 && !__tsan_phase_thread_done(); i++) {
    pthread_mutex_lock(&mu);
    pthread_mutex_unlock(&mu);
    usleep(100);
  }
  int done = __tsan_phase_thread_done();
  unsigned long long c0 = __tsan_phase_hook_calls();
  exercise();
  unsigned long long c1 = __tsan_phase_hook_calls();
  fprintf(stderr, "%s done=%d calls=%llu\n", who, done, c1 - c0);
}

static void *worker(void *arg) {
  atomic_store_explicit(&flag, 1, memory_order_seq_cst); // begins its quiet period
  barrier_wait(&barrier);                                 // invisible
  (void)atomic_load_explicit(&go, memory_order_acquire);  // after M's release
  report("W");
  barrier_wait(&barrier);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  sem_init(&sem, 0, 0);
  pthread_t t;
  pthread_create(&t, 0, worker, 0);
  while (atomic_load_explicit(&flag, memory_order_seq_cst) == 0) {
  }
  usleep(20000);
  (void)atomic_load_explicit(&flag, memory_order_seq_cst);
  int at = __tsan_phase_skipping();
  __tsan_phase_latch_off();
  atomic_store_explicit(&go, 1, memory_order_release);
  barrier_wait(&barrier);
  report("M");
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "SKIP at=%d\n", at);
  return 0;
}

// CHECK-DAG: W done=1 calls=0
// CHECK-DAG: M done=1 calls=0
// CHECK: SKIP at=1
// CHECK: ThreadSanitizer: phase guard: skip-intervals={{[1-9][0-9]*}} {{.*}}latch=off violations=0

// MUTANT-DAG: W done=0 calls={{[1-9][0-9]*}}
// MUTANT-DAG: M done=0 calls={{[1-9][0-9]*}}
// MUTANT: SKIP at=1
