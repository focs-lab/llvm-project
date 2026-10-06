// Removal-mode dominance (and post-dominance) deletes the check of a write
// another write to the same bytes covers. When the cover's check reports a
// race, the runtime clears the granule and stores nothing; stock's separate
// check of the covered write, run after it, would store it. The cover must
// store its record all the same, or a later race on those bytes is lost on
// every run (audit A38, F1).
//
// t3 writes x; t1 writes x twice, its first check reporting t1 against t3;
// t2 then writes x, which must report t2 against t1. Dominance keeps the first
// store's check (the cover) and deletes the second's; post-dominance keeps the
// second and deletes the first. The threads are ordered by a barrier TSan
// does not see.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.dom -mllvm -tsan-use-dominance-analysis-dom
// RUN: %clang_tsan_stock -O1 %s -o %t.pdom -mllvm -tsan-use-dominance-analysis-postdom
// RUN: not %run %t.stock 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.dom 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.pdom 2>&1 | FileCheck %s --check-prefix=TWO
// The timed flag sets and dominance plus post-dominance (audit A38, missing
// test 9).
// RUN: %clang_tsan_stock -O1 %s -o %t.timed -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-inline-func-entry-exit -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge
// RUN: %clang_tsan_stock -O1 %s -o %t.n1 -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-inline-func-entry-exit -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge -mllvm -tsan-inline-hit-test
// RUN: %clang_tsan_stock -O1 %s -o %t.pd -mllvm -tsan-use-dominance-analysis -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge
// RUN: not %run %t.timed 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.n1 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.pd 2>&1 | FileCheck %s --check-prefix=TWO
// Control: with no earlier report, the cover's record reports t2 against t1.
// RUN: not %run %t.dom no-t3 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: not %run %t.pdom no-t3 2>&1 | FileCheck %s --check-prefix=ONE
// The elision happens: t1 has one check of x, a keep-on-race one.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom | FileCheck %s --check-prefix=IR
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-postdom | FileCheck %s --check-prefix=IR

#include "test.h"
#include <string.h>

int x; // not static: a write-only global would be deleted by GlobalOpt
static volatile int va = 1, vb = 2;
static int with_t3 = 1;
static invisible_barrier_t b31, b12;

static void *t3_first(void *p) {
  x = 3;
  barrier_wait(&b31);
  return NULL;
}

// IR-LABEL: define {{.*}}@t1_cover(
// IR-NOT:     call void @__tsan_write4(ptr @x)
// IR:         call void @__tsan_write4_keep(ptr @x)
// IR-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
// IR:         ret ptr null
__attribute__((noinline)) static void *t1_cover(void *p) {
  if (with_t3)
    barrier_wait(&b31);
  x = va;
  int k = *(volatile int *)&x;
  x = k + vb;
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
