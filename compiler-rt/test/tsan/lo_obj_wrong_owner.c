// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// Premise demonstration, not a pass: under LO-OBJ-G this race is LOST, by
// premise R3 (every access to an annotated object holds the annotated lock).
// The writer holds the page's own owner's lock, so its check is skipped and
// it leaves no shadow record; the reader breaks the discipline, and its check
// finds nothing. A report here would mean the writer's check was not skipped.
// RUN: %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec %s -o %t-lo && %run %t-lo 2>&1 \
// RUN:   | FileCheck %s --check-prefix=R3
// LO-OBJ, the relational fact (P2 of lo-obj-design.md): a mutex is held at both accesses, but one of them holds
// ANOTHER owner's mutex (a cursor of Btree p used on a page with p->pBt != page->pBt). "Some owner's lock is held"
// is not enough: the lock must be the page's own owner's. The race must be reported.
#include "lo_obj.h"

static Owner *A, *B;

__attribute__((noinline)) static long page_read_under(Owner *o, Page *p) {
  enter(o);
  long v = p->data[3];
  leave(o);
  return v;
}

static void *Writer(void *x) {
  barrier_wait(&barrier);
  page_write(A->pages[1], 42);  // under A->mu, A owns the page
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  A = owner_new();
  B = owner_new();
  pthread_t t;
  pthread_create(&t, 0, Writer, 0);
  long v = page_read_under(B, A->pages[1]);  // under B->mu: the wrong owner
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: page_write
// CHECK: page_read_under
// CHECK: DONE

// R3-NOT: WARNING: ThreadSanitizer
// R3: DONE
