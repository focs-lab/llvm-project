// Shape 36: a pthread_join inside an ignore-sync region acquires nothing, yet
// it still decremented the active-thread count. Under
// -tsan-use-active-thread-count main's later write then ran with the guard
// false and went unchecked, although it races with the joined thread. The
// count may drop only when the join's acquire ran. (A thread that finishes
// with sync ignored is not reported by stock TSan either, so it has no test.)
// The join in the region sits in a helper unit: a unit that opens an
// ignore-sync region itself gets no thread-count guard (A10), so main's
// write would be checked whatever the count said.

// RUN: %clang_tsan -O1 %s -DHELPER -c -o %t.helper.o
// RUN: %clang_tsan -O1 %s %t.helper.o -o %t -mllvm -tsan-use-active-thread-count && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: count after an acquiring join: 1
// CHECK: count after a join in an ignore-sync region: 2
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stdio.h>

void join_ignoring_sync(pthread_t t);

#ifdef HELPER
void AnnotateIgnoreSyncBegin(const char *f, int l);
void AnnotateIgnoreSyncEnd(const char *f, int l);

void join_ignoring_sync(pthread_t t) {
  AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
  pthread_join(t, 0);
  AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
}
#else
// The runtime's count of live, not yet joined threads (main included).
extern volatile unsigned __tsan_active_thread_count;

int x;

static void *nothing(void *a) { return 0; }
static void *thr(void *a) {
  x = 1;
  return 0;
}

int main() {
  pthread_t t0, t;
  // Control: a join that acquires brings the count back to 1.
  pthread_create(&t0, 0, nothing, 0);
  pthread_join(t0, 0);
  fprintf(stderr, "count after an acquiring join: %u\n",
          __tsan_active_thread_count);
  pthread_create(&t, 0, thr, 0);
  join_ignoring_sync(t);
  fprintf(stderr, "count after a join in an ignore-sync region: %u\n",
          __tsan_active_thread_count);
  x = 2;
// CHECK: dynstc_join_without_acquire.c:[[@LINE-1]]{{[: ]}}
  fprintf(stderr, "DONE\n");
  return 0;
}
#endif

// CHECK: DONE
