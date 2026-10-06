// -tsan-de-all-paths, removal mode: audit A41, M1, variant (b), pinned as
// lost until the ruling on A38b's N1. The report that clears the granule is
// raised by the covering thread itself, by its check of a neighbouring field
// in the same 8 bytes: the arm's record of s.a goes with it, the check of the
// write to s.a after the join was deleted, and a later race on s.a is not
// reported.
//
// t3 writes s.b; t1 writes s.a on one arm of a diamond, then s.b (its check
// reports t1 against t3 and clears the granule), then s.a again (its check
// deleted); t2 then writes s.a. Stock: 2 reports. Dominance alone: 2 (no arm
// dominates the join). Verified mode with the flag: 2. Removal mode with the
// flag: 1. Control: without t3, removal mode reports t2 against t1 (the arm's
// record stands for the deleted check). The threads are ordered by a barrier
// TSan does not see.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.dom -mllvm -tsan-use-dominance-analysis-dom
// RUN: %clang_tsan_stock -O1 %s -o %t.ap -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-all-paths
// RUN: %clang_tsan_stock -O1 %s -o %t.ver -mllvm -tsan-use-dominance-analysis -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-de-verified -mllvm -tsan-de-all-paths
// RUN: not %run %t.stock 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.dom 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.ver 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.ap 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: not %run %t.ap no-t3 2>&1 | FileCheck %s --check-prefix=CTL
// The last write to s.a has no check with the flag; the arms keep their
// records; s.b's check is a plain one.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-all-paths | FileCheck %s --check-prefix=IR

#include "test.h"
#include <string.h>

struct S {
  int a, b;
};
struct S s __attribute__((aligned(8))); // one granule; not static: kept by GlobalOpt
int y;
static volatile int va = 1, vb = 2, vc = 3, vsel = 0;
static int with_t3 = 1;
static invisible_barrier_t b31, b12;

static void *t3_first(void *p) {
  s.b = 7;
  barrier_wait(&b31);
  return NULL;
}

// IR-LABEL: define {{.*}}@t1_cover(
// IR:         call void @__tsan_write4_keep(ptr @s)
// IR:         call void @__tsan_write4_keep(ptr @s)
// IR:         call void @__tsan_write4(ptr getelementptr inbounds (%struct.S, ptr @s, i64 0, i32 1))
// IR-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @s)
// IR:         ret ptr null
__attribute__((noinline)) static void *t1_cover(void *p) {
  if (with_t3)
    barrier_wait(&b31);
  if (vsel) {
    *(volatile int *)&s.a = va;
  } else {
    *(volatile int *)&s.a = vb;
    y = 1; // keeps the arms apart: two stores to s.a would be sunk into one
  }
  s.b = 3;
  *(volatile int *)&s.a = vc;
  barrier_wait(&b12);
  return NULL;
}

static void *t2_later(void *p) {
  barrier_wait(&b12);
  s.a = 4;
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
// TWO-NEXT:   Write of size 4 at {{.*}} by thread
// TWO-NEXT:     #0 t1_cover
// TWO:        Previous write of size 4
// TWO-NEXT:     #0 t3_first
// TWO:      WARNING: ThreadSanitizer: data race
// TWO-NEXT:   Write of size 4 at {{.*}} by thread
// TWO-NEXT:     #0 t2_later
// TWO:        Previous write of size 4
// TWO-NEXT:     #0 t1_cover
// TWO-NOT:  WARNING: ThreadSanitizer
// TWO:      DONE
// TWO:      ThreadSanitizer: reported 2 warnings

// ONE:      WARNING: ThreadSanitizer: data race
// ONE-NEXT:   Write of size 4 at {{.*}} by thread
// ONE-NEXT:     #0 t1_cover
// ONE:        Previous write of size 4
// ONE-NEXT:     #0 t3_first
// ONE-NOT:  WARNING: ThreadSanitizer
// ONE:      DONE
// ONE:      ThreadSanitizer: reported 1 warnings

// CTL:      WARNING: ThreadSanitizer: data race
// CTL-NEXT:   Write of size 4 at {{.*}} by thread
// CTL-NEXT:     #0 t2_later
// CTL:        Previous write of size 4
// CTL-NEXT:     #0 t1_cover
// CTL-NOT:  WARNING: ThreadSanitizer
// CTL:      DONE
// CTL:      ThreadSanitizer: reported 1 warnings
