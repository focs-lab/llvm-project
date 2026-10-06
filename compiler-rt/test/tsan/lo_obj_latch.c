// RUN: %clang_tsan -O1 %s -o %t
// RUN: %deflake %run %t store_first 2>&1 | FileCheck %s
// RUN: %deflake %run %t copy_first 2>&1 | FileCheck %s
// A latch directive (audit A39b, B1): serialize_like reads a page without its
// owner's lock, as sqlite3_serialize copies page images, so from its first call
// on no test may answer "held". The writer's store, made under the lock, is
// then checked, and the race is reported in both orders, as without the spec.
// RUN: cat %S/lo_obj.spec > %t.spec && echo 'latch serialize_like' >> %t.spec
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%t.spec \
// RUN:   -mllvm -tsan-lo-obj-report=%t.report %s -o %t-latch
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// RUN: %deflake %run %t-latch store_first 2>&1 | FileCheck %s
// RUN: %deflake %run %t-latch copy_first 2>&1 | FileCheck %s
// Before the first call the guards still elide: the same race with a reader
// the spec does not name is lost (premise R3, as lo_obj_wrong_owner.c).
// RUN: %run %t-latch unnamed 2>&1 | FileCheck %s --check-prefix=LOST
// Without the latch line both orders are lost: the control that shows what
// the latch is for.
// RUN: %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec %s -o %t-lo
// RUN: %run %t-lo store_first 2>&1 | FileCheck %s --check-prefix=LOST
// RUN: %run %t-lo copy_first 2>&1 | FileCheck %s --check-prefix=LOST
#include "lo_obj.h"
#include <string.h>

enum { StoreFirst, CopyFirst, Unnamed };
static int Order;
static Owner *O;
static long Out[8];

// The copy, outside the lock and in a function of its own (as
// sqlite3_serialize's memcpy).
__attribute__((noinline)) static void copy_page(Page *p) {
  memcpy(Out, p->data, sizeof(Out));
}

// The reader: it takes and releases the owner's lock first, as
// sqlite3_serialize does (sqlite3_file_control, then the page_count
// statement), then copies the page with no lock. The barriers are invisible
// to TSan: they fix the order without ordering the two accesses.
__attribute__((noinline)) static void reader(Owner *o) {
  enter(o);
  leave(o);
  if (Order != CopyFirst) {
    barrier_wait(&barrier); // the writer stores now
    barrier_wait(&barrier);
  }
  copy_page(o->pages[1]);
  if (Order == CopyFirst)
    barrier_wait(&barrier); // the writer stores now
}

__attribute__((noinline)) static void serialize_like(Owner *o) { reader(o); }

static void *Writer(void *x) {
  barrier_wait(&barrier);
  page_write(O->pages[1], 42); // under O->mu: the guarded copy, a test
  if (Order != CopyFirst)
    barrier_wait(&barrier);
  return 0;
}

int main(int argc, char **argv) {
  Order = !strcmp(argv[1], "copy_first") ? CopyFirst
          : !strcmp(argv[1], "unnamed")  ? Unnamed
                                         : StoreFirst;
  barrier_init(&barrier, 2);
  O = owner_new();
  pthread_t t;
  pthread_create(&t, 0, Writer, 0);
  if (Order == Unnamed)
    reader(O);
  else
    serialize_like(O);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", Out[3]);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: DONE

// LOST-NOT: WARNING: ThreadSanitizer
// LOST: DONE

// GUARDED: page_store	write	Page
