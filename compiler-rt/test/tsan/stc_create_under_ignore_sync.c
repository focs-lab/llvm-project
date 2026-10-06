// A10: a thread created inside an ignore-sync region is not ordered after its
// creator (ThreadCreate releases nothing under ignore_sync), so the child's
// read of g races with main's write before the creation, and stock reports
// it. The single-threaded analysis took the write for main's single-threaded
// prefix and SWMR took g for read-only once threads exist; each dropped one
// side of the race. In a unit that opens such a region, both conclude
// nothing, and the active-thread-count guard, which skipped the write while
// main was the only thread, is not emitted. DynSTC's runtime form
// (dynstc_rt=1) cannot see the region and takes "no creation under
// ignore-sync" as a stated premise, so the runs pin dynstc_rt=0.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-single-threaded && %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-swmr && %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-active-thread-count && %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>

void AnnotateIgnoreSyncBegin(const char *file, int line);
void AnnotateIgnoreSyncEnd(const char *file, int line);

static int g;

static void *child(void *arg) { return (void *)(long)g; }

int main(void) {
  g = 1;
// CHECK: stc_create_under_ignore_sync.c:[[@LINE-1]]{{[: ]}}
  pthread_t t;
  AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
  pthread_create(&t, 0, child, 0);
  AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
  pthread_join(t, 0);
  return 0;
}
