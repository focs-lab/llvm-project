// Shape 37: the program's own lock(), built on a condition variable,
// releases its internal mutex; DE must not take it for a pure acquire by its
// name, or the second write loses its check against a thread that took the
// mutex in between.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-dominance-analysis && %deflake %run %t 2>&1 | FileCheck %s

#include <pthread.h>
#include <unistd.h>
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
static int busy;
__attribute__((noinline)) void lock(void) {
  pthread_mutex_lock(&m);
  while (busy) pthread_cond_wait(&c, &m);
  busy = 1;
  pthread_mutex_unlock(&m); // a release inside "lock"
}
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
}
int main(void) {
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  writer();
  usleep(20000);
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// The racing access is the second write in writer(), not the first.
// CHECK: dominance_user_defined_lock.c:30
