// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-report=%t.report -mllvm -tsan-lo-obj-spec=%S/lo_obj_ptr.spec %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// LO-OBJ-G must keep this race (audit A24b, N6: 10d in the lock-pointer
// shape): the page's owner field changes while the old owner's lock is held
// and cached; the next access is tested against the new owner, whose lock is
// not held, and keeps its check.
#include "lo_obj_ptr.h"

// move_page runs its guarded copy: it is called holding an unrelated mutex
// (audit A25, finding 2).
static pthread_mutex_t unrelated = PTHREAD_MUTEX_INITIALIZER;

static PPage *P;

__attribute__((noinline)) static void move_page(PPage *p, POwner *to) {
  POwner *old = p->owner;
  penter(old);
  p->data[0] = 1;
  p->owner = to;
  p->data[5] = 2;
  pleave(old);
}

static void *Reader(void *x) {
  barrier_wait(&barrier);
  fprintf(stderr, "read %ld\n", P->data[5]);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  POwner *from = powner_new(), *to = powner_new();
  P = ppage_new(from);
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
// GUARDED-DAG: move_page	write	PPage
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: move_page
// CHECK: DONE
