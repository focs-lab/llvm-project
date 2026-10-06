// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec \
// RUN:   -mllvm -tsan-lo-obj-report=%t.report %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// LO-OBJ-G must keep this race (audit A39, finding 2; lo_obj_report_owner_change.c's shape through a merged
// pointer): move_page reaches the page through a phi of two typed loads, tests it once (its owner, b, is held),
// then stores a new owner through the phi. That store keeps its check and must end the reuse of the answer, so
// the write of data[5] after it is tested again (owner a: not held) and checked. The reader holds no lock.
// The merged page must stay a phi of two typed pages at -O1: the first is an
// argument (a phi of an argument and a load cannot be moved onto the slots'
// addresses), the second a load of an owner's member, and "which" comes from
// a volatile, so that the call is not specialized and the branch not folded.
#include "lo_obj.h"

static Owner *A, *B;
static volatile int Which = 1;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

__attribute__((noinline)) static void opaque(void) { __asm__ volatile("" ::: "memory"); }

__attribute__((noinline)) static void move_page(Page *first, Owner *b, int which, Owner *old, Owner *to) {
  Page *p = first;
  if (which) {
    opaque();
    p = b->pages[1];
  }
  enter(old);
  p->data[0] = 1;
  p->owner = to;
  p->data[5] = 2;
  leave(old);
}

__attribute__((noinline)) static long read_unlocked(Page *p) { return p->data[5]; }

static void *Reader(void *x) {
  barrier_wait(&barrier);
  long v = read_unlocked(B->pages[1]);
  fprintf(stderr, "read %ld\n", v);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  A = owner_new();
  B = owner_new();
  pthread_t t;
  pthread_create(&t, 0, Reader, 0);
  pthread_mutex_lock(&m);  // the guarded copy of move_page runs
  move_page(A->pages[0], B, Which, B, A);
  pthread_mutex_unlock(&m);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK-DAG: move_page
// CHECK-DAG: read_unlocked
// CHECK: DONE

// GUARDED: move_page	write	Page
