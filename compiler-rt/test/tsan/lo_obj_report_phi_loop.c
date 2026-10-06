// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec \
// RUN:   -mllvm -tsan-lo-obj-report=%t.report %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// LO-OBJ-G must keep this race (audit A39): a loop-carried phi of pages, read
// holding A's lock. The first iteration's page is A's, the second B's; the
// test runs in every iteration and must read that iteration's owner. The
// writer holds only an unrelated mutex.
// The merged page must stay a phi of two typed pages at -O1: the first is an
// argument (a phi of an argument and a load cannot be moved onto the slots'
// addresses), the second a load of an owner's member, and the trip count comes
// from a volatile, so that the call is not specialized.
#include "lo_obj.h"

static Owner *A, *B;
static volatile int N = 2;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

__attribute__((noinline)) static long loop_sum(Page *first, Owner *a, Owner *b, int n) {
  Page *p = first;
  long s = 0;
  for (int i = 0; i < n; i++) {
    s += p->data[3];
    p = (i == 0 ? b : a)->pages[1];
  }
  return s;
}

__attribute__((noinline)) static void store_unlocked(Page *p, long v) { p->data[3] = v; }

static void *Writer(void *x) {
  barrier_wait(&barrier);
  pthread_mutex_lock(&m);
  store_unlocked(B->pages[1], 42);
  pthread_mutex_unlock(&m);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  A = owner_new();
  B = owner_new();
  pthread_t t;
  pthread_create(&t, 0, Writer, 0);
  enter(A);
  long v = loop_sum(A->pages[0], A, B, N);
  leave(A);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK-DAG: store_unlocked
// CHECK-DAG: loop_sum
// CHECK: DONE

// GUARDED-DAG: loop_sum	read	Page
// GUARDED-DAG: store_unlocked	write	Page
