// E1: a thread creation orders an access before the new thread, not before a
// thread that the new thread hands the object on to by a relaxed store. Main's
// write to s.f races with the third thread's write, and only main's record
// reports it. The sound flow-sensitive rule took the creation for a safe
// publication and elided the write: nothing was reported.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stdatomic.h>

struct S {
  int f;
  int pad;
};
static _Atomic(struct S *) slot;

static void *third(void *arg) {
  struct S *p;
  while (!(p = atomic_load_explicit(&slot, memory_order_relaxed)))
    ;
  p->f = 2;
  return 0;
}

// Hands s on with nothing that orders main's write before third's.
static void *relay(void *arg) {
  atomic_store_explicit(&slot, (struct S *)arg, memory_order_relaxed);
  return 0;
}

int main(int argc, char **argv) {
  pthread_t t2, t3;
  pthread_create(&t3, 0, third, 0);
  struct S s;
  s.f = 1;
// CHECK: ea_relay_after_create.c:[[@LINE-1]]{{[: ]}}
  if (argc > 5) // the creation in a later block than the write
    s.pad = 3;
  pthread_create(&t2, 0, relay, &s);
  pthread_join(t2, 0);
  pthread_join(t3, 0);
  return s.f == 7;
}
