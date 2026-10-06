// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec -mllvm -tsan-lo-obj-report=%t.report %s -o %t \
// RUN:   && %run %t 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// RUN: %deflake %run %t wrong 2>&1 | FileCheck %s --check-prefix=WRONG
// LO-OBJ-G, an access through a merged pointer: in phi_load the page is one
// of two loads of an owner's member, merged in a phi (as GVN's PRE leaves
// pCur->pPage in SQLite's sqlite3BtreeIndexMoveto). The phi is a Page at run
// time and the test reads its owner from it, so the access is guarded; it was
// not while the classifier walked through the phi to the two loads.
// "wrong" (audit A39, so that the test can fail on a wrong "held"): the read
// of O's page holds ANOTHER owner's lock, and the phi's other incoming page
// belongs to that held owner; the writer holds only an unrelated mutex. The
// test must answer "not held" for the phi's page, and the race is reported.
#include "lo_obj.h"
#include <string.h>

static Owner *O, *Other;
static int Wrong;
// The merged page must stay a phi of two typed pages at -O1 (audit A39): the
// first is an argument, the second a load of an owner's member, and "which"
// comes from a volatile, so that the call is not specialized.
static volatile int Which = 1;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

__attribute__((noinline)) static void opaque(void) { __asm__ volatile("" ::: "memory"); }

__attribute__((noinline)) static long phi_load(Page *first, Owner *o, int which) {
  Page *p = first;
  if (which) {
    opaque();
    p = o->pages[1];
  }
  return p->data[3];
}

__attribute__((noinline)) static void store_unlocked(Page *p, long v) { p->data[3] = v; }

static void *Writer(void *x) {
  barrier_wait(&barrier);
  if (Wrong) {
    pthread_mutex_lock(&m);
    store_unlocked(O->pages[1], 42);
    pthread_mutex_unlock(&m);
  } else {
    page_write(O->pages[1], 42);
  }
  return 0;
}

int main(int argc, char **argv) {
  Wrong = argc > 1 && !strcmp(argv[1], "wrong");
  barrier_init(&barrier, 2);
  O = owner_new();
  Other = owner_new();
  pthread_t t;
  pthread_create(&t, 0, Writer, 0);
  Owner *held = Wrong ? Other : O;
  enter(held);
  // In "wrong" the first incoming page is the held owner's: a test that read
  // an incoming value's owner instead of the phi's would answer "held".
  long v = phi_load(Wrong ? Other->pages[0] : O->pages[0], O, Which);
  leave(held);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v + page_read(O->pages[1]));
  return 0;
}

// CHECK-NOT: WARNING: ThreadSanitizer
// CHECK: DONE

// GUARDED: phi_load	read	Page

// WRONG: WARNING: ThreadSanitizer: data race
// WRONG-DAG: store_unlocked
// WRONG-DAG: phi_load
// WRONG: DONE
