// Shape 37, across units: lock() is defined in another unit as a lock built on
// a condition variable, which releases its internal mutex; this unit sees only
// a declaration. A plain name like lock says nothing about what it does, so DE
// must not take the call for a pure acquire.

// RUN: %clang_tsan -O1 -DHELPER -c %s -o %t.helper.o
// RUN: %clang_tsan -O1 %s %t.helper.o -o %t -mllvm -tsan-use-dominance-analysis && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#ifdef HELPER
#include <pthread.h>
pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
static int busy;
void lock(void) {
  pthread_mutex_lock(&m);
  while (busy) pthread_cond_wait(&c, &m);
  busy = 1;
  pthread_mutex_unlock(&m);
}
#else
#include <pthread.h>
#include <unistd.h>
void lock(void);
extern pthread_mutex_t m;
int x;
static void *t2(void *a) {
  usleep(5000);
  pthread_mutex_lock(&m);
  x = 3;
  pthread_mutex_unlock(&m);
  return 0;
}
__attribute__((noinline)) void writer(void) {
  x = 1;
  lock();
  x = 2;
// CHECK: dominance_generic_lock_other_unit.c:[[@LINE-1]]{{[: ]}}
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
