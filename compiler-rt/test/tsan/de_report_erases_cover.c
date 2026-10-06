// A race report clears its granule, whoever raises it. When another thread's
// report falls between a cover and the write whose check removal-mode
// dominance deleted, the cover's record is gone, and the deleted check is not
// there to store the write again as stock's does; a later race on those bytes
// is not reported (audit A38b, N1: a residual that awaits a ruling, pinned
// here as lost).
//
// t1 writes x (the cover), then waits; t2 writes x, which reports t2 against
// t1 and clears the granule; t1 writes x again (its check deleted) and lets
// t4 write x. Stock stores t1's second write and reports t4 against it: 2
// reports. Removal mode reports t2 only. Control: without t2 both builds
// report t4 against t1's cover. The order is fixed by values each thread
// observes, never by time; the flags t1 and t2 exchange are written or read
// without instrumentation on one side, so only x is ever reported.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.de -mllvm -tsan-use-dominance-analysis-dom
// RUN: %clang_tsan_stock -O1 %s -o %t.timed -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-inline-func-entry-exit -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge
// RUN: not %run %t.stock 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.de 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: not %run %t.timed 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: not %run %t.stock no-t2 2>&1 | FileCheck %s --check-prefix=CTL
// RUN: not %run %t.de no-t2 2>&1 | FileCheck %s --check-prefix=CTL
// The second write's check is deleted; the cover keeps its record on a report.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom | FileCheck %s --check-prefix=IR

#include "test.h"
#include <string.h>

int x; // not static: kept by GlobalOpt
static int stage, go;
static volatile int va = 1, vb = 2;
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
// IR-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
// IR:         ret ptr null
__attribute__((noinline)) static void *t1_cover(void *arg) {
  *(volatile int *)&x = va;
  stage = 1;
  while (!*(volatile int *)&go) {
  }
  *(volatile int *)&x = vb;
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
