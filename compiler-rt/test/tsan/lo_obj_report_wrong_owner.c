// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-report=%t.report -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// LO-OBJ-G must keep this race (audit A24, finding 10a): the writer holds no
// lock, and the reader holds ANOTHER owner's lock. The run-time test must answer
// "not held" for both, so both accesses keep their checks. Each side calls
// its accessor holding an unrelated mutex of its own, so that the accessor
// runs its guarded copy and the test runs (audit A25, finding 2).
#include "lo_obj.h"

static Owner *A, *B;
static pthread_mutex_t m1 = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t m2 = PTHREAD_MUTEX_INITIALIZER;

__attribute__((noinline)) static void page_write_unlocked(Page *p, long v) {
  p->data[3] = v;
}

__attribute__((noinline)) static long page_read_under(Owner *o, Page *p) {
  enter(o);
  long v = p->data[3];
  leave(o);
  return v;
}

static void *Writer(void *x) {
  barrier_wait(&barrier);
  pthread_mutex_lock(&m1);
  page_write_unlocked(A->pages[1], 42);
  pthread_mutex_unlock(&m1);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  A = owner_new();
  B = owner_new();
  pthread_t t;
  pthread_create(&t, 0, Writer, 0);
  pthread_mutex_lock(&m2);
  long v = page_read_under(B, A->pages[1]);
  pthread_mutex_unlock(&m2);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v);
  return 0;
}


// Its accesses are planned for a test (audit A25b, finding 4):
// GUARDED-DAG: page_write_unlocked	write	Page
// GUARDED-DAG: page_read_under	read	Page
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK-DAG: page_write_unlocked
// CHECK-DAG: page_read_under
// CHECK: DONE
