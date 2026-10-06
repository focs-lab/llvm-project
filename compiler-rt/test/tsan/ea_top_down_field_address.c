// Shape 34: helper(&s.b) after s was published whole; the field address is
// never captured itself, but its object is, so the callee's write must stay
// checked against a thread writing s.b.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>
struct S { int a, b; };
_Atomic(struct S *) gs;
__attribute__((noinline)) static void helper(int *p) { *p = 1; }
// CHECK: ea_top_down_field_address.c:[[@LINE-1]]{{[: ]}}
static void *t2(void *arg) {
  struct S *q;
  while (!(q = atomic_load_explicit(&gs, memory_order_relaxed))) ;
  q->b = 2;
  return 0;
}
int main(void) {
  struct S s = {0, 0}; // before the thread: ordered by pthread_create
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  atomic_store_explicit(&gs, &s, memory_order_relaxed);
  usleep(1000);
  helper(&s.b);
  usleep(20000);
  pthread_join(t, 0);
  return s.b == 3;
}
