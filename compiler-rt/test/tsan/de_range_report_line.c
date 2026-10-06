// A loop range reports at the stream's lowest-offset access, as stock's own
// check of that access would: its line and its inline chain, not whatever code
// begins the loop's exit block (audit A38, F4; A26 finding 3). The loop is in
// an always-inlined function, and its caller goes on after the loop.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.de -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-loop-ranges
// RUN: not %run %t.stock 2>&1 | FileCheck %s
// RUN: not %run %t.de 2>&1 | FileCheck %s
// The loop is ranged.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-loop-ranges | FileCheck %s --check-prefix=IR

#include "test.h"

int arr[64] __attribute__((aligned(8))); // not static: kept by GlobalOpt
static volatile int vn = 64, after;
static invisible_barrier_t b;

static inline __attribute__((always_inline)) void fill(int *a, int n) {
  for (int i = 0; i < n; i++)
    a[i] = i; // the reported line
}
// CHECK:      WARNING: ThreadSanitizer: data race
// CHECK-NEXT:   Write of size {{[48]}} at {{.*}} by thread
// CHECK-NEXT:     #0 fill {{.*}}de_range_report_line.c:[[@LINE-4]]
// CHECK-NEXT:     #1 filler

// IR-LABEL: define {{.*}}@filler(
// IR:         call void @__tsan_write_range_all(
__attribute__((noinline)) static void *filler(void *p) {
  barrier_wait(&b);
  fill(arr, vn);
  after = 1;
  return NULL;
}

int main() {
  barrier_init(&b, 2);
  pthread_t t;
  pthread_create(&t, NULL, filler, NULL);
  arr[3] = -1; // races with the loop
  barrier_wait(&b);
  pthread_join(t, NULL);
  return 0;
}
