// -tsan-de-all-paths, removal mode: a write that every path reaches after a
// write to the same bytes loses its check, though neither arm's write
// dominates it. When the arm's check reports a race, the arm keeps its record
// (audit A38, F1), which stands for the deleted check: a later race on those
// bytes is still reported (audit A41, missing test 10).
//
// t3 writes x; t1 writes x on one arm of a diamond (its check reports t1
// against t3), then reads and writes x after the join (stock drops the read's
// check, as a write to x follows it in the block; the flag deletes the write's);
// t2 then writes x, which must report t2 against t1. Stock and every build
// with the flag: 2 reports. Control: without t3, 1 report, t2 against t1.
// The threads are ordered by a barrier TSan does not see.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.ap -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-all-paths
// RUN: %clang_tsan_stock -O1 %s -o %t.timed -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-inline-func-entry-exit -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge -mllvm -tsan-inline-hit-test -mllvm -tsan-de-all-paths
// RUN: %clang_tsan_stock -O1 %s -o %t.ver -mllvm -tsan-use-dominance-analysis -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-de-verified -mllvm -tsan-de-all-paths
// RUN: not %run %t.stock 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.ap 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.timed 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.ver 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.stock no-t3 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: not %run %t.ap no-t3 2>&1 | FileCheck %s --check-prefix=ONE
// The elision happens with the flag (both arms keep their records, the join
// has no check of x), and not with dominance alone.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-all-paths | FileCheck %s --check-prefix=IR
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom | FileCheck %s --check-prefix=IRDOM

#include "test.h"
#include <string.h>

int x, y; // not static: a write-only global would be deleted by GlobalOpt
static volatile int va = 1, vb = 2, vsel = 0;
static int with_t3 = 1;
static invisible_barrier_t b31, b12;

static void *t3_first(void *p) {
  x = 3;
  barrier_wait(&b31);
  return NULL;
}

// IR-LABEL: define {{.*}}@t1_cover(
// IR:         call void @__tsan_write4_keep(ptr @x)
// IR:         call void @__tsan_write4_keep(ptr @x)
// IR-NOT:     call void @__tsan_{{(read|write)}}4{{(_keep)?}}(ptr @x)
// IR:         ret ptr null
// IRDOM-LABEL: define {{.*}}@t1_cover(
// IRDOM:         store i32 1, ptr @y
// IRDOM:         call void @__tsan_write4(ptr @x)
// IRDOM-NEXT:    store volatile i32 {{.*}}, ptr @x
// IRDOM:         ret ptr null
__attribute__((noinline)) static void *t1_cover(void *p) {
  if (with_t3)
    barrier_wait(&b31);
  if (vsel) {
    *(volatile int *)&x = va;
  } else {
    *(volatile int *)&x = vb;
    y = 1; // keeps the arms apart: two stores to x would be sunk into one
  }
  int k = *(volatile int *)&x;
  *(volatile int *)&x = k + 1;
  barrier_wait(&b12);
  return NULL;
}

static void *t2_later(void *p) {
  barrier_wait(&b12);
  x = 4;
  return NULL;
}

int main(int argc, char **argv) {
  with_t3 = !(argc > 1 && !strcmp(argv[1], "no-t3"));
  barrier_init(&b31, 2);
  barrier_init(&b12, 2);
  pthread_t a, b, c;
  if (with_t3)
    pthread_create(&a, NULL, t3_first, NULL);
  pthread_create(&b, NULL, t1_cover, NULL);
  pthread_create(&c, NULL, t2_later, NULL);
  if (with_t3)
    pthread_join(a, NULL);
  pthread_join(b, NULL);
  pthread_join(c, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// TWO:      WARNING: ThreadSanitizer: data race
// TWO:        #0 t1_cover
// TWO:      Previous write
// TWO-NEXT:   #0 t3_first
// TWO:      WARNING: ThreadSanitizer: data race
// TWO-NEXT: Write of size 4 at {{.*}} by thread
// TWO-NEXT:   #0 t2_later
// TWO:      Previous write
// TWO-NEXT:   #0 t1_cover
// TWO-NOT:  WARNING: ThreadSanitizer
// TWO:      DONE
// TWO:      ThreadSanitizer: reported 2 warnings

// ONE:      WARNING: ThreadSanitizer: data race
// ONE-NEXT: Write of size 4 at {{.*}} by thread
// ONE-NEXT:   #0 t2_later
// ONE:      Previous write
// ONE-NEXT:   #0 t1_cover
// ONE-NOT:  WARNING: ThreadSanitizer
// ONE:      DONE
// ONE:      ThreadSanitizer: reported 1 warnings
