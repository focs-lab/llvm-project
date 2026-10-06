// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-report=%t.report -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// LO-OBJ-G must keep this race (audit A24, finding 10d): the owner field
// changes after the page's first access, while the old owner's lock is held.
// The store to the owner field keeps its check and ends the reuse of the
// first test's answer; the next access is tested against the new owner, whose
// lock is not held, and keeps its check.
#include "lo_obj.h"

// move_page runs its guarded copy: it is called holding an unrelated mutex
// (audit A25, finding 2).
static pthread_mutex_t unrelated = PTHREAD_MUTEX_INITIALIZER;

static Page *P;

__attribute__((noinline)) static void move_page(Page *p, Owner *to) {
  Owner *old = p->owner;
  enter(old);
  p->data[0] = 1;
  p->owner = to;
  p->data[5] = 2;
  leave(old);
}

static void *Reader(void *x) {
  barrier_wait(&barrier);
  fprintf(stderr, "read %ld\n", P->data[5]);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  Owner *from = owner_new(), *to = owner_new();
  P = from->pages[0];
  pthread_t t;
  pthread_create(&t, 0, Reader, 0);
  pthread_mutex_lock(&unrelated);
  move_page(P, to);
  pthread_mutex_unlock(&unrelated);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}


// Its accesses are planned for a test (audit A25b, finding 4):
// GUARDED-DAG: move_page	write	Page
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: move_page
// CHECK: DONE
