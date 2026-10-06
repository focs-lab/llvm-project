// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// LO-OBJ-G must keep this race (audit A24b, N6): the owner's lock is held and
// cached, then an ignore-sync region begins; inside it the lock orders
// nothing, so the access in it must keep its check.
#include "lo_obj.h"

void AnnotateIgnoreSyncBegin(const char *f, int l);
void AnnotateIgnoreSyncEnd(const char *f, int l);

static Page *P;

__attribute__((noinline)) static long read_page(Page *p) { return p->data[1]; }
__attribute__((noinline)) static void write_page(Page *p) { p->data[6] = 6; }

static void *Reader(void *x) {
  barrier_wait(&barrier);
  fprintf(stderr, "read %ld\n", P->data[6]);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  Owner *o = owner_new();
  P = o->pages[0];
  pthread_t t;
  pthread_create(&t, 0, Reader, 0);
  enter(o);
  long v = read_page(P);  // tested: held, and the owner is cached
  AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
  write_page(P);
  AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
  leave(o);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: write_page
// CHECK: DONE
