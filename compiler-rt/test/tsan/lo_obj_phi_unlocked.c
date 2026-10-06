// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// Premise demonstration, not a pass (as lo_obj_wrong_owner.c): the elision
// through a merged pointer fires. phi_store writes through a phi of two of the
// owner's pages holding that owner's lock, so its check is skipped and leaves
// no shadow; the reader breaks R3 (no lock) and finds nothing. A report under
// the spec would mean the merged pointer's write was not elided (audit A39).
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec \
// RUN:   -mllvm -tsan-lo-obj-report=%t.report %s -o %t-lo && %run %t-lo 2>&1 | FileCheck %s --check-prefix=R3
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// The merged page must stay a phi of two typed pages at -O1: the first is an
// argument (a phi of an argument and a load cannot be moved onto the slots'
// addresses), the second a load of an owner's member, and "which" comes from
// a volatile, so that the call is not specialized and the branch not folded.
#include "lo_obj.h"

static Owner *O;
static volatile int Which = 1;

__attribute__((noinline)) static void opaque(void) { __asm__ volatile("" ::: "memory"); }

__attribute__((noinline)) static void phi_store(Page *first, Owner *o, int which, long v) {
  Page *p = first;
  if (which) {
    opaque();
    p = o->pages[1];
  }
  p->data[3] = v;
}

__attribute__((noinline)) static long read_unlocked(Page *p) { return p->data[3]; }

static void *Reader(void *x) {
  barrier_wait(&barrier);
  long v = read_unlocked(O->pages[1]);
  fprintf(stderr, "read %ld\n", v);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  O = owner_new();
  pthread_t t;
  pthread_create(&t, 0, Reader, 0);
  enter(O);
  phi_store(O->pages[0], O, Which, 42);
  leave(O);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: DONE

// R3-NOT: WARNING: ThreadSanitizer
// R3: DONE

// GUARDED: phi_store	write	Page
