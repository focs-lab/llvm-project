// With dynstc_rt=1 the runtime skips main's plain checks while main is the
// only thread. Creating a thread must end that before the child runs: main's
// write after pthread_create races with the child's write and is reported,
// with the option as without it.
//
// RUN: %clang_tsan -O1 %s -o %t
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
#include "test.h"

int Global;

void *Thread(void *x) {
  barrier_wait(&barrier);
  Global = 42;
  return NULL;
}

int main() {
  barrier_init(&barrier, 2);
  Global = 1; // main is the only thread: not checked under dynstc_rt=1
  pthread_t t;
  pthread_create(&t, NULL, Thread, NULL);
  Global = 43;
  barrier_wait(&barrier);
  pthread_join(t, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// The race is main's write (the check dynstc_rt must not skip) against the
// other thread's, whichever of the two the report prints first.
// CHECK-DAG: {{.*}}dynstc_rt_create.c:24{{[ :]}}
// CHECK-DAG: {{.*}}dynstc_rt_create.c:15{{[ :]}}
// CHECK: DONE
