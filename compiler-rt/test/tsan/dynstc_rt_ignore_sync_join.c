// A join under ignore_sync does not acquire the joined thread's clock, so its
// accesses stay unordered with main's even though main is the only thread
// left: main's write after the join races with the thread's write in the
// runtime's view and is reported, with dynstc_rt=1 as without it.
//
// RUN: %clang_tsan -O1 %s -o %t
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
#include "test.h"

int Global;

void *Thread(void *x) {
  Global = 42;
  return NULL;
}

int main() {
  pthread_t t;
  pthread_create(&t, NULL, Thread, NULL);
  AnnotateIgnoreSyncBegin(0, 0);
  pthread_join(t, NULL);
  AnnotateIgnoreSyncEnd(0, 0);
  Global = 43;
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// The race is main's write (the check dynstc_rt must not skip) against the
// other thread's, whichever of the two the report prints first.
// CHECK-DAG: {{.*}}dynstc_rt_ignore_sync_join.c:24{{[ :]}}
// CHECK-DAG: {{.*}}dynstc_rt_ignore_sync_join.c:14{{[ :]}}
// CHECK: DONE
