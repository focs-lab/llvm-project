// The chain case: Inner is joined by Outer under ignore_sync, then main joins
// Outer with an acquire and is the only thread left. Main's clock covers
// Outer but not Inner, so main's write races with Inner's in the runtime's
// view and is reported: with dynstc_rt=1 the dropped clock keeps main
// checking for the rest of the run, as without the option.
//
// RUN: %clang_tsan -O1 %s -o %t
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
#include "test.h"

int Global;

void *Inner(void *x) {
  Global = 42;
  return NULL;
}

void *Outer(void *x) {
  pthread_t t;
  pthread_create(&t, NULL, Inner, NULL);
  AnnotateIgnoreSyncBegin(0, 0);
  pthread_join(t, NULL);
  AnnotateIgnoreSyncEnd(0, 0);
  return NULL;
}

int main() {
  pthread_t t;
  pthread_create(&t, NULL, Outer, NULL);
  pthread_join(t, NULL);
  Global = 43;
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// The race is main's write (the check dynstc_rt must not skip) against the
// other thread's, whichever of the two the report prints first.
// CHECK-DAG: {{.*}}dynstc_rt_ignore_sync_chain.c:32{{[ :]}}
// CHECK-DAG: {{.*}}dynstc_rt_ignore_sync_chain.c:15{{[ :]}}
// CHECK: DONE
