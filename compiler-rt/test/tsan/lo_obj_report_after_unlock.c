// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// LO-OBJ-G must keep this race (audit A24, finding 10c): lock, access, unlock,
// access in one function. The access after the unlock must be tested again,
// find the lock not held, and keep its check. An unrelated mutex is held
// throughout, so the test cannot stop at "the thread holds nothing": the
// cached owner must have been dropped at the unlock (audit A24b, N6).
#include "lo_obj.h"

static Page *P;
static pthread_mutex_t unrelated = PTHREAD_MUTEX_INITIALIZER;

__attribute__((noinline)) static void write_then_unlocked_write(Page *p) {
  enter(p->owner);
  p->data[1] = 1;
  leave(p->owner);
  p->data[2] = 2;
}

static void *Reader(void *x) {
  barrier_wait(&barrier);
  fprintf(stderr, "read %ld\n", P->data[2]);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  P = owner_new()->pages[0];
  pthread_t t;
  pthread_create(&t, 0, Reader, 0);
  pthread_mutex_lock(&unrelated);
  write_then_unlocked_write(P);
  pthread_mutex_unlock(&unrelated);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: write_then_unlocked_write
// CHECK: DONE
