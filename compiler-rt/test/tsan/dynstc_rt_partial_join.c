// Joining one of two threads leaves two threads running, so main must keep
// checking under dynstc_rt=1: its write after the first join races with the
// second thread's write and is reported, with the option as without it.
//
// RUN: %clang_tsan -O1 %s -o %t
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
#include "test.h"

int Global;

void *Quick(void *x) { return NULL; }

void *Racer(void *x) {
  barrier_wait(&barrier);
  Global = 42;
  return NULL;
}

int main() {
  barrier_init(&barrier, 2);
  pthread_t q, r;
  pthread_create(&q, NULL, Quick, NULL);
  pthread_create(&r, NULL, Racer, NULL);
  pthread_join(q, NULL);
  Global = 43;
  barrier_wait(&barrier);
  pthread_join(r, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// The race is main's write (the check dynstc_rt must not skip) against the
// other thread's, whichever of the two the report prints first.
// CHECK-DAG: {{.*}}dynstc_rt_partial_join.c:26{{[ :]}}
// CHECK-DAG: {{.*}}dynstc_rt_partial_join.c:16{{[ :]}}
// CHECK: DONE
