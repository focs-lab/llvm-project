// Shape 47: pool_get here is weak and returns fresh memory; the strong
// pool_get in the helper unit returns a shared buffer, and that one runs. The
// write through its result must stay checked against a thread writing it.

// RUN: %clang_tsan -O1 -DHELPER -c %s -o %t.helper.o
// RUN: %clang_tsan -O1 %s %t.helper.o -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#ifdef HELPER
int shared[4];
int *pool_get(void) { return shared; }
#else
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
extern int shared[4];
__attribute__((weak, noinline)) int *pool_get(void) { return malloc(16); }
static void *t2(void *a) {
  usleep(5000);
  shared[0] = 3;
  return 0;
}
__attribute__((noinline)) void writer(void) {
  int *p = pool_get();
  p[0] = 1;
// CHECK: ea_weak_callee_result.c:[[@LINE-1]]{{[: ]}}
}
int main(void) {
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  writer();
  usleep(20000);
  pthread_join(t, 0);
  return 0;
}
#endif
