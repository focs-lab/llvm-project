// L1: the TSan runtime does not intercept C11's mtx_lock (glibc implements it
// on its internal pthread functions), so stock orders nothing across it and
// reports the two threads' increments of g. Lock ownership counted mtx_lock
// as a lock, took g for protected and dropped its instrumentation, and the
// report with it. The lock tables must match the runtime's interceptors.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-lock-ownership && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <threads.h>

static mtx_t m;
static int g;

static void *worker(void *arg) {
  mtx_lock(&m);
  g++;
// CHECK: lo_c11_mtx.c:[[@LINE-1]]{{[: ]}}
  mtx_unlock(&m);
  return 0;
}

int main(void) {
  mtx_init(&m, mtx_plain);
  pthread_t t1, t2;
  pthread_create(&t1, 0, worker, 0);
  pthread_create(&t2, 0, worker, 0);
  pthread_join(t1, 0);
  pthread_join(t2, 0);
  return 0;
}

// CHECK: Location is global 'g'
