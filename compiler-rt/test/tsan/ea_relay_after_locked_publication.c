// E1 through a lock: main publishes &s into a global that is only ever
// accessed under a mutex, which orders main's write to s.f before the thread
// that takes the pointer out under the mutex. That thread hands s on by a
// relaxed store, which orders nothing: the third thread's write races with
// main's, and only main's record reports it. The sound flow-sensitive rule
// took the store under the lock for a safe publication and elided the write.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global -mllvm -tsan-use-lock-ownership && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stdatomic.h>

struct S {
  int f;
  int pad;
};
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static struct S *box; // only under m
static _Atomic(struct S *) slot;

static void *third(void *arg) {
  struct S *p;
  while (!(p = atomic_load_explicit(&slot, memory_order_relaxed)))
    ;
  p->f = 2;
  return 0;
}

static void *relay(void *arg) {
  struct S *p = 0;
  while (!p) {
    pthread_mutex_lock(&m);
    p = box;
    pthread_mutex_unlock(&m);
  }
  atomic_store_explicit(&slot, p, memory_order_relaxed);
  return 0;
}

int main(int argc, char **argv) {
  pthread_t t2, t3;
  pthread_create(&t3, 0, third, 0);
  pthread_create(&t2, 0, relay, 0);
  struct S s;
  s.f = 1;
// CHECK: ea_relay_after_locked_publication.c:[[@LINE-1]]{{[: ]}}
  if (argc > 5) // the publication in a later block than the write
    s.pad = 3;
  pthread_mutex_lock(&m);
  box = &s;
  pthread_mutex_unlock(&m);
  pthread_join(t2, 0);
  pthread_join(t3, 0);
  return s.f == 7;
}
