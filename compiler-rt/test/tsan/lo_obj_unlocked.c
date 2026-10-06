// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// Premise demonstration, not a pass: under LO-OBJ-G this race is LOST, by
// premise R3 (every access to an annotated object holds the annotated lock).
// The writer holds the page's own owner's lock, so its check is skipped and
// it leaves no shadow record; the reader breaks the discipline, and its check
// finds nothing. A report here would mean the writer's check was not skipped.
// RUN: %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec %s -o %t-lo && %run %t-lo 2>&1 \
// RUN:   | FileCheck %s --check-prefix=R3
// LO-OBJ, the mutation: one path reads a page without its owner's lock (a reader that skips sqlite3BtreeEnter). The
// writer holds the lock, so a rule that looks only at the writer's site would call it protected; R3 (every access to
// the object holds the owner's lock) fails, and the race must still be reported.
#include "lo_obj.h"

static Owner *O;

__attribute__((noinline)) static long page_read_unlocked(Page *p) { return p->data[3]; }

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
  long v = page_read_unlocked(O->pages[1]);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: page_write
// CHECK: page_read_unlocked
// CHECK: DONE

// R3-NOT: WARNING: ThreadSanitizer
// R3: DONE
