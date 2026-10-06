// After the join that leaves main the only thread, dynstc_rt=1 skips main's
// checks again. The next pthread_create must end that: the second child's
// race with main is reported, with the option as without it.
//
// RUN: %clang_tsan -O1 %s -o %t
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
#include "test.h"

int Global, Other;

void *First(void *x) {
  Other = 1;
  return NULL;
}

void *Second(void *x) {
  barrier_wait(&barrier);
  Global = 42;
  return NULL;
}

int main() {
  barrier_init(&barrier, 2);
  pthread_t t;
  pthread_create(&t, NULL, First, NULL);
  pthread_join(t, NULL);
  Other = 2;  // ordered after First by the join
  Global = 1; // main is the only thread again: not checked under dynstc_rt=1
  pthread_create(&t, NULL, Second, NULL);
  Global = 43;
  barrier_wait(&barrier);
  pthread_join(t, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// The race is main's write (the check dynstc_rt must not skip) against the
// other thread's, whichever of the two the report prints first.
// CHECK-DAG: {{.*}}dynstc_rt_rejoin.c:31{{[ :]}}
// CHECK-DAG: {{.*}}dynstc_rt_rejoin.c:19{{[ :]}}
// CHECK-NOT: WARNING: ThreadSanitizer: data race
// CHECK: DONE
