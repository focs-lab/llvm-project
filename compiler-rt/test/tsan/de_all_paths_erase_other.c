// -tsan-de-all-paths, removal mode: audit A41, M1, variant (a), pinned as
// lost until the ruling on A38b's N1. A race report clears its granule,
// whoever raises it. When another thread's report falls between the arms of a
// diamond and the write after the join, whose check the flag deleted, the
// arm's record is gone, and the deleted check is not there to store the write
// again as stock's does: a later race on those bytes is not reported.
//
// t1 writes x on one arm, then waits; t2 writes x, which reports t2 against t1
// and clears the granule; t1 writes x after the join (its check deleted) and
// lets t4 write x. Stock: 2 reports. Dominance alone: 2 (no arm dominates the
// join). Verified mode with the flag: 2 (the join's hit test misses and calls
// the runtime). Removal mode with the flag: 1. Control: without t2, removal
// mode reports t4 against t1's arm. The order is fixed by values each thread
// observes; the flags t1 and t2 exchange are written or read without
// instrumentation on one side, so only x is ever reported.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.dom -mllvm -tsan-use-dominance-analysis-dom
// RUN: %clang_tsan_stock -O1 %s -o %t.ap -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-all-paths
// RUN: %clang_tsan_stock -O1 %s -o %t.ver -mllvm -tsan-use-dominance-analysis -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-de-verified -mllvm -tsan-de-all-paths
// RUN: not %run %t.stock 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.dom 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.ver 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.ap 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: not %run %t.ap no-t2 2>&1 | FileCheck %s --check-prefix=CTL
// The join's check is deleted with the flag; the arms keep their records.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-all-paths | FileCheck %s --check-prefix=IR

#include "test.h"
#include <string.h>

int x, y; // not static: kept by GlobalOpt
static int stage, go;
static volatile int va = 1, vb = 2, vc = 3, vsel = 0;
static invisible_barrier_t b14;

// The other side of each flag, without a check or a record.
__attribute__((no_sanitize("thread"), noinline)) static int peek(int *p) {
  return *(volatile int *)p;
}
__attribute__((no_sanitize("thread"), noinline)) static void poke(int *p) {
  *(volatile int *)p = 1;
}

// IR-LABEL: define {{.*}}@t1_cover(
// IR:         call void @__tsan_write4_keep(ptr @x)
// IR:         call void @__tsan_write4_keep(ptr @x)
// IR-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
// IR:         ret ptr null
__attribute__((noinline)) static void *t1_cover(void *arg) {
  if (vsel) {
    *(volatile int *)&x = va;
  } else {
    *(volatile int *)&x = vb;
    y = 1; // keeps the arms apart: two stores to x would be sunk into one
  }
  stage = 1;
  while (!*(volatile int *)&go) {
  }
  *(volatile int *)&x = vc;
  barrier_wait(&b14);
  return NULL;
}

static void *t2_racer(void *arg) {
  while (!peek(&stage)) {
  }
  x = 5;
  poke(&go);
  return NULL;
}

static void *t4_later(void *arg) {
  barrier_wait(&b14);
  x = 4;
  return NULL;
}

int main(int argc, char **argv) {
  int with_t2 = !(argc > 1 && !strcmp(argv[1], "no-t2"));
  barrier_init(&b14, 2);
  if (!with_t2)
    poke(&go);
  pthread_t a, b, c;
  pthread_create(&a, NULL, t1_cover, NULL);
  if (with_t2)
    pthread_create(&b, NULL, t2_racer, NULL);
  pthread_create(&c, NULL, t4_later, NULL);
  pthread_join(a, NULL);
  if (with_t2)
    pthread_join(b, NULL);
  pthread_join(c, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// TWO:      WARNING: ThreadSanitizer: data race
// TWO-NEXT:   Write of size 4 at {{.*}} by thread
// TWO-NEXT:     #0 t2_racer
// TWO:        Previous write of size 4
// TWO-NEXT:     #0 t1_cover
// TWO:      WARNING: ThreadSanitizer: data race
// TWO-NEXT:   Write of size 4 at {{.*}} by thread
// TWO-NEXT:     #0 t4_later
// TWO:        Previous write of size 4
// TWO-NEXT:     #0 t1_cover
// TWO-NOT:  WARNING: ThreadSanitizer
// TWO:      DONE
// TWO:      ThreadSanitizer: reported 2 warnings

// ONE:      WARNING: ThreadSanitizer: data race
// ONE-NEXT:   Write of size 4 at {{.*}} by thread
// ONE-NEXT:     #0 t2_racer
// ONE:        Previous write of size 4
// ONE-NEXT:     #0 t1_cover
// ONE-NOT:  WARNING: ThreadSanitizer
// ONE:      DONE
// ONE:      ThreadSanitizer: reported 1 warnings

// CTL:      WARNING: ThreadSanitizer: data race
// CTL-NEXT:   Write of size 4 at {{.*}} by thread
// CTL-NEXT:     #0 t4_later
// CTL:        Previous write of size 4
// CTL-NEXT:     #0 t1_cover
// CTL-NOT:  WARNING: ThreadSanitizer
// CTL:      DONE
// CTL:      ThreadSanitizer: reported 1 warnings
