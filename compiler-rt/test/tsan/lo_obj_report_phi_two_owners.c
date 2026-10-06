// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec \
// RUN:   -mllvm -tsan-lo-obj-report=%t.report %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// LO-OBJ-G must keep this race (audit A39): phi_load reads through a phi of
// A's page and B's page holding A's lock, and the page it reads is B's. The
// test must read the owner of the phi's value (B: not held), not of an
// incoming value (A: held). The writer holds only an unrelated mutex, so its
// accessor runs the guarded copy and is checked. lo_obj_phi_unlocked.c is the
// control.
// The merged page must stay a phi of two typed pages at -O1: the first is an
// argument (a phi of an argument and a load cannot be moved onto the slots'
// addresses), the second a load of an owner's member, and "which" comes from
// a volatile, so that the call is not specialized and the branch not folded.
#include "lo_obj.h"

static Owner *A, *B;
static volatile int Which = 1;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

__attribute__((noinline)) static void opaque(void) { __asm__ volatile("" ::: "memory"); }

__attribute__((noinline)) static long phi_load(Page *first, Owner *b, int which) {
  Page *p = first;
  if (which) {
    opaque();
    p = b->pages[1];
  }
  return p->data[3];
}

__attribute__((noinline)) static void store_unlocked(Page *p, long v) { p->data[3] = v; }

static void *Writer(void *x) {
  barrier_wait(&barrier);
  pthread_mutex_lock(&m);
  store_unlocked(B->pages[1], 42);
  pthread_mutex_unlock(&m);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  A = owner_new();
  B = owner_new();
  pthread_t t;
  pthread_create(&t, 0, Writer, 0);
  enter(A);
  long v = phi_load(A->pages[0], B, Which);
  leave(A);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK-DAG: store_unlocked
// CHECK-DAG: phi_load
// CHECK: DONE

// GUARDED-DAG: phi_load	read	Page
// GUARDED-DAG: store_unlocked	write	Page
