// RUN: %clang_tsan -O1 %s -o %t && %run %t 2>&1 | FileCheck %s
// With LO-OBJ-G (-tsan-lo-obj-spec) the locked accesses are guarded, and the
// program still reports nothing.
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec -mllvm -tsan-lo-obj-report=%t.report %s -o %t-lo \
// RUN:   && %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// LO-OBJ, the positive case: every access to a page holds its own owner's mutex (R1-R3 of lo-obj-design.md), so no
// race exists and a rule may remove these checks. Stock TSan must report nothing.
#include "lo_obj.h"

static Owner *O;

static void *Writer(void *x) {
  barrier_wait(&barrier);
  page_write(O->pages[1], 42);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  O = owner_new();
  pthread_t t;
  pthread_create(&t, 0, Writer, 0);
  long v = page_read(O->pages[1]);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v + page_read(O->pages[1]));
  return 0;
}

// CHECK-NOT: WARNING: ThreadSanitizer
// CHECK: DONE

// GUARDED-DAG: page_store	write	Page
// GUARDED-DAG: page_load	read	Page
