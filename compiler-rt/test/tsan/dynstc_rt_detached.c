// A detached thread is never joined, so it keeps the thread count above one
// and no later join may leave main skipping its checks under dynstc_rt=1:
// main's write after joining another thread races with the detached thread's
// write and is reported, with the option as without it.
//
// RUN: %clang_tsan -O1 %s -o %t
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
#include "test.h"

int Global;
invisible_barrier_t done;

void *Detached(void *x) {
  barrier_wait(&barrier);
  Global = 42;
  barrier_wait(&done);
  return NULL;
}

void *Joined(void *x) { return NULL; }

int main() {
  barrier_init(&barrier, 2);
  barrier_init(&done, 2);
  pthread_t d, j;
  pthread_create(&d, NULL, Detached, NULL);
  pthread_detach(d);
  pthread_create(&j, NULL, Joined, NULL);
  pthread_join(j, NULL);
  Global = 43;
  barrier_wait(&barrier);
  barrier_wait(&done);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// The race is main's write (the check dynstc_rt must not skip) against the
// other thread's, whichever of the two the report prints first.
// CHECK-DAG: {{.*}}dynstc_rt_detached.c:31{{[ :]}}
// CHECK-DAG: {{.*}}dynstc_rt_detached.c:16{{[ :]}}
// CHECK: DONE
