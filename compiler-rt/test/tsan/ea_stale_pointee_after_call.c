// Shape 39: p points to a local, a defined callee repoints it to the global g,
// and the write through p goes to g. The analysis judged it by the stale local
// pointee and elided it, losing the race with a thread writing g.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <unistd.h>
int g;
__attribute__((noinline)) static void set(int **pp) { *pp = &g; }
static void *t2(void *a) { usleep(5000); g = 2; return 0; } // races with the write below
__attribute__((noinline)) static int f(void) {
  int loc = 0;
  int *p = &loc;
  set(&p);
  *p = 1;
// CHECK: ea_stale_pointee_after_call.c:[[@LINE-1]]{{[: ]}}
  return loc;
}
int main(void) {
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  usleep(1000);
  f();
  usleep(20000);
  pthread_join(t, 0);
  return 0;
}
