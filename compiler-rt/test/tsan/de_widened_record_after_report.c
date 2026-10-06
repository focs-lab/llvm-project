// A widened check -- a merged pair (-tsan-de-merge) or a loop range
// (-tsan-de-loop-ranges) -- stands for several accesses. When it reports a
// race, the runtime clears the granule and stores nothing of the racing
// access. Stock checks the accesses one by one, so those after the racing one
// are stored and a later race on one of them is reported. The widened check
// must store its record all the same (audit A26, H2).
//
// t3 writes field a (element 0); t1 then writes a and b (elements 0 and 1)
// through one widened check, which reports t1 against t3; t2 then writes b
// (element 1), which must report t2 against t1. The threads are ordered by a
// barrier TSan does not see, so every race is real and the order is fixed.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.de -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-merge -mllvm -tsan-de-loop-ranges
// RUN: not %run %t.stock pair 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.de pair 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.stock loop 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.de loop 2>&1 | FileCheck %s --check-prefix=TWO
// The timed flag sets (MySQL arm; C-app arm with the inline hit test) and
// dominance plus post-dominance (audit A38, missing test 9).
// RUN: %clang_tsan_stock -O1 %s -o %t.timed -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-inline-func-entry-exit -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge
// RUN: %clang_tsan_stock -O1 %s -o %t.n1 -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-inline-func-entry-exit -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge -mllvm -tsan-inline-hit-test
// RUN: %clang_tsan_stock -O1 %s -o %t.pd -mllvm -tsan-use-dominance-analysis -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge
// RUN: not %run %t.timed pair 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.timed loop 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.n1 pair 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.n1 loop 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.pd pair 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.pd loop 2>&1 | FileCheck %s --check-prefix=TWO
//
// Control: with no earlier report, the widened record reports t2 against t1.
// RUN: not %run %t.de pair no-t3 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: not %run %t.de loop no-t3 2>&1 | FileCheck %s --check-prefix=ONE
//
// The elisions happen: t1's pair is one merged call and its loop one range.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-merge -mllvm -tsan-de-loop-ranges | FileCheck %s --check-prefix=IR

#include "test.h"
#include <string.h>

struct S {
  int a, b;
} __attribute__((aligned(8)));
// Not static: a global the program only writes would be deleted, stores and
// all, by GlobalOpt, leaving no access to check.
struct S s;
int arr[64] __attribute__((aligned(8)));
static volatile int va = 1, vb = 2, vn = 64;
static int use_loop, with_t3 = 1;
static invisible_barrier_t b31, b12;

// IR-LABEL: define {{.*}}@t1_widened(
// IR-NOT:     call void @__tsan_write4(
// IR-DAG:     call void @__tsan_write8_merged(ptr @s)
// IR-DAG:     call void @__tsan_write_range_all(ptr @arr,
// IR-NOT:     call void @__tsan_write4(
// IR:         ret ptr null
__attribute__((noinline)) static void *t1_widened(void *p) {
  if (with_t3)
    barrier_wait(&b31);
  if (use_loop) {
    int n = vn;
    for (int i = 0; i < n; i++)
      arr[i] = i;
  } else {
    int x = va, y = vb;
    s.a = x;
    s.b = y;
  }
  barrier_wait(&b12);
  return NULL;
}

__attribute__((noinline)) static void *t3_first(void *p) {
  if (use_loop)
    arr[0] = 3;
  else
    s.a = 3;
  barrier_wait(&b31);
  return NULL;
}

__attribute__((noinline)) static void *t2_sibling(void *p) {
  barrier_wait(&b12);
  if (use_loop)
    arr[1] = 4;
  else
    s.b = 4;
  return NULL;
}

int main(int argc, char **argv) {
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "loop"))
      use_loop = 1;
    if (!strcmp(argv[i], "no-t3"))
      with_t3 = 0;
  }
  barrier_init(&b31, 2);
  barrier_init(&b12, 2);
  pthread_t a, b, c;
  if (with_t3)
    pthread_create(&a, NULL, t3_first, NULL);
  pthread_create(&b, NULL, t1_widened, NULL);
  pthread_create(&c, NULL, t2_sibling, NULL);
  if (with_t3)
    pthread_join(a, NULL);
  pthread_join(b, NULL);
  pthread_join(c, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// A loop range reports at its exit block's location, whose first instruction
// may come from inlined code (barrier_wait here): t1_widened is frame 0 or 1.
// TWO:          WARNING: ThreadSanitizer: data race
// TWO:            {{#[01]}} t1_widened
// TWO:          Previous write
// TWO-NEXT:       #0 t3_first
// TWO:          WARNING: ThreadSanitizer: data race
// TWO-NEXT:     Write of size 4 at {{.*}} by thread
// TWO-NEXT:       #0 t2_sibling
// TWO:          Previous write
// TWO:            {{#[01]}} t1_widened
// TWO-NOT:      WARNING: ThreadSanitizer
// TWO:          DONE
// TWO:          ThreadSanitizer: reported 2 warnings

// ONE:          WARNING: ThreadSanitizer: data race
// ONE-NEXT:     Write of size 4 at {{.*}} by thread
// ONE-NEXT:       #0 t2_sibling
// ONE:          Previous write
// ONE:            {{#[01]}} t1_widened
// ONE-NOT:      WARNING: ThreadSanitizer
// ONE:          DONE
// ONE:          ThreadSanitizer: reported 1 warnings
