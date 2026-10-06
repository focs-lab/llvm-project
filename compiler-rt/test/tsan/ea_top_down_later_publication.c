// Shape 33: the caller publishes x in a later block than the call helper(&x);
// the callee's write through its argument must stay checked, since a thread
// that picks x up from the published pointer writes it with nothing ordering
// the two.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>
_Atomic(int *) g;
__attribute__((noinline)) static void helper(int *p) { *p = 1; }
// CHECK: ea_top_down_later_publication.c:[[@LINE-1]]{{[: ]}}
static void *t2(void *a) {
  int *q;
  while (!(q = atomic_load_explicit(&g, memory_order_relaxed))) ;
  *q = 2;
  return 0;
}
int main(int argc, char **argv) {
  int x = 0; // before the thread: ordered by pthread_create
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  usleep(1000);
  helper(&x);
  if (argc > 0)
    atomic_store_explicit(&g, &x, memory_order_relaxed); // later block
  usleep(20000);
  pthread_join(t, 0);
  return x == 3;
}
