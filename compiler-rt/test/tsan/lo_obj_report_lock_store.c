// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj_ptr.spec %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// LO-OBJ-G must keep this race (audit A24b, N1 and N6): the owner is cached
// as held, then another function rewrites the owner's LOCK field to a mutex
// the thread does not hold. A cache hit does not re-read the lock, so the
// write must clear the cache; the next access then keeps its check.
#include "lo_obj_ptr.h"

static PPage *P;

__attribute__((noinline)) static long read_page(PPage *p) { return p->data[1]; }
__attribute__((noinline)) static void set_lock(POwner *o, pthread_mutex_t *m) {
  o->mu = m;
}
__attribute__((noinline)) static void write_page(PPage *p) { p->data[2] = 2; }

static void *Reader(void *x) {
  barrier_wait(&barrier);
  fprintf(stderr, "read %ld\n", P->data[2]);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  POwner *o = powner_new();
  pthread_mutex_t *held = o->mu;
  pthread_mutex_t *other = (pthread_mutex_t *)calloc(1, sizeof(pthread_mutex_t));
  pthread_mutex_init(other, 0);
  P = ppage_new(o);
  pthread_t t;
  pthread_create(&t, 0, Reader, 0);
  pthread_mutex_lock(held);
  long v = read_page(P);  // tested: held, and the owner is cached
  set_lock(o, other);     // o's lock is now a mutex this thread does not hold
  write_page(P);          // must not be answered "held" from the cache
  set_lock(o, held);
  pthread_mutex_unlock(held);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: write_page
// CHECK: DONE
