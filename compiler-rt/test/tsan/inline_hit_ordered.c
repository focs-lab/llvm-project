// The inline test must not invent races: accesses ordered by a mutex, a hit
// repeated by one thread, a read of read-only data, and accesses inside an
// ignore region are not reported. The first access of each thread misses and
// the repeats hit, so both paths run.
//
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-inline-hit-test
// RUN: %run %t 2>&1 | FileCheck %s
// UNSUPPORTED: !x86_64-target-arch
#include "test.h"

long G, Ign;
const long RO[4] = {1, 2, 3, 4};
pthread_mutex_t M = PTHREAD_MUTEX_INITIALIZER;

void *Thread(void *x) {
  long s = 0;
  for (int i = 0; i < 1000; i++) {
    pthread_mutex_lock(&M);
    G += i;
    pthread_mutex_unlock(&M);
    s += RO[i & 3];
  }
  AnnotateIgnoreWritesBegin(__FILE__, __LINE__);
  Ign = s;
  AnnotateIgnoreWritesEnd(__FILE__, __LINE__);
  return (void *)s;
}

int main() {
  pthread_t t[4];
  for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, Thread, NULL);
  for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
  fprintf(stderr, "DONE %ld\n", G);
  return 0;
}

// CHECK-NOT: WARNING: ThreadSanitizer
// CHECK: DONE
