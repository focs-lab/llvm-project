// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj_ptr.spec %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// LO-OBJ-G must keep this race: the function is entered holding no mutex,
// so its plain copy runs, which takes the owner's lock, writes, unlocks and
// writes again; the plain copy checks every access.
#include "lo_obj_ptr.h"

static PPage *P;

__attribute__((noinline)) static void lock_write_unlock_write(PPage *p) {
  penter(p->owner);
  p->data[1] = 1;
  pleave(p->owner);
  p->data[2] = 2;
}

static void *Reader(void *x) {
  barrier_wait(&barrier);
  fprintf(stderr, "read %ld\n", P->data[2]);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  P = ppage_new(powner_new());
  pthread_t t;
  pthread_create(&t, 0, Reader, 0);
  lock_write_unlock_write(P);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: lock_write_unlock_write
// CHECK: DONE
