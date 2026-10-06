// pub() stores a pointer it loaded from its argument into a global: the
// caller's l, whose address the argument's slot held, is published, and the
// write l = 1 must stay checked against a thread writing l through gp.
//
// gp itself is published with release/acquire, so the race on l is the only
// one: a plain gp raced too, and its report satisfied the CHECK whatever
// happened to l. t2 waits for gp rather than sleeping (it used to dereference
// a null gp under load), and an invisible barrier keeps l alive until t2 has
// written it without ordering anything.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include "test.h"
#include <stdatomic.h>

_Atomic(int *) gp;
invisible_barrier_t barrier;
__attribute__((noinline)) static void pub(int **in) {
  atomic_store_explicit(&gp, *in, memory_order_release);
}
static void *t2(void *a) {
  int *q;
  while (!(q = atomic_load_explicit(&gp, memory_order_acquire)))
    ;
  *q = 2;
  barrier_wait(&barrier);
  return 0;
}
__attribute__((noinline)) void writer(void) {
  int l = 0;
  int *p = &l;
  pub(&p);
  l = 1;
// CHECK: ea_loaded_value_published.c:[[@LINE-1]]{{[: ]}}
  barrier_wait(&barrier);
}
int main(void) {
  barrier_init(&barrier, 2);
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  writer();
  pthread_join(t, 0);
  return 0;
}
