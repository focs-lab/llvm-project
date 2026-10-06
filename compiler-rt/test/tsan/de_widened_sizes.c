// The widened records of merge and loop ranges at every entry size and for
// reads (audit A38, missing tests 4 and 5). t3 writes the first field; t1 then
// accesses both fields through one widened check, which reports t1 against
// t3 and keeps its record; t2 then writes the second field.
//   w2, w4:    two 1-byte and two 2-byte writes (__tsan_write2_merged,
//              __tsan_write4_merged): t2's write is reported, as by stock.
//   r8, rloop: two 4-byte reads (__tsan_read8_merged) and a read loop
//              (__tsan_read_range_all). Stock skips every read of a granule
//              after a report there, so it stores neither read and does not
//              report t2; the kept read record does. An extra report of a race
//              that happened is expected (audit A38, F11).
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.de -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-merge -mllvm -tsan-de-loop-ranges
// RUN: not %run %t.stock w2 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.de w2 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.stock w4 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.de w4 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.stock r8 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: not %run %t.de r8 2>&1 | FileCheck %s --check-prefix=TWO
// RUN: not %run %t.stock rloop 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: not %run %t.de rloop 2>&1 | FileCheck %s --check-prefix=TWO
// The widened checks are there.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-merge -mllvm -tsan-de-loop-ranges | FileCheck %s --check-prefix=IR

#include "test.h"
#include <string.h>

struct B { char a, b; } __attribute__((aligned(2)));
struct H { short a, b; } __attribute__((aligned(4)));
struct W { int a, b; } __attribute__((aligned(8)));
struct B sb; // not static: kept by GlobalOpt
struct H sh;
struct W sw;
int arr[64] __attribute__((aligned(8)));
static volatile int vn = 64, sink;
static const char *mode;
static invisible_barrier_t b31, b12;

// IR-LABEL: define {{.*}}@t1_widened(
// IR-DAG:     call void @__tsan_write2_merged(ptr @sb)
// IR-DAG:     call void @__tsan_write4_merged(ptr @sh)
// IR-DAG:     call void @__tsan_read8_merged(ptr @sw)
// IR-DAG:     call void @__tsan_read_range_all(ptr @arr,
// IR:         ret ptr null
__attribute__((noinline)) static void *t1_widened(void *p) {
  barrier_wait(&b31);
  if (!strcmp(mode, "w2")) {
    sb.a = 1;
    sb.b = 2;
  } else if (!strcmp(mode, "w4")) {
    sh.a = 1;
    sh.b = 2;
  } else if (!strcmp(mode, "r8")) {
    sink = sw.a + sw.b;
  } else {
    int s = 0, n = vn;
    for (int i = 0; i < n; i++)
      s += arr[i];
    sink = s;
  }
  barrier_wait(&b12);
  return NULL;
}

static void *t3_first(void *p) {
  if (!strcmp(mode, "w2"))
    sb.a = 3;
  else if (!strcmp(mode, "w4"))
    sh.a = 3;
  else if (!strcmp(mode, "r8"))
    sw.a = 3;
  else
    arr[0] = 3;
  barrier_wait(&b31);
  return NULL;
}

static void *t2_sibling(void *p) {
  barrier_wait(&b12);
  if (!strcmp(mode, "w2"))
    sb.b = 4;
  else if (!strcmp(mode, "w4"))
    sh.b = 4;
  else if (!strcmp(mode, "r8"))
    sw.b = 4;
  else
    arr[1] = 4;
  return NULL;
}

int main(int argc, char **argv) {
  mode = argv[1];
  barrier_init(&b31, 2);
  barrier_init(&b12, 2);
  pthread_t a, b, c;
  pthread_create(&a, NULL, t3_first, NULL);
  pthread_create(&b, NULL, t1_widened, NULL);
  pthread_create(&c, NULL, t2_sibling, NULL);
  pthread_join(a, NULL);
  pthread_join(b, NULL);
  pthread_join(c, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// TWO:      WARNING: ThreadSanitizer: data race
// TWO:      WARNING: ThreadSanitizer: data race
// TWO-NOT:  WARNING: ThreadSanitizer
// TWO:      DONE
// TWO:      ThreadSanitizer: reported 2 warnings

// ONE:      WARNING: ThreadSanitizer: data race
// ONE-NOT:  WARNING: ThreadSanitizer
// ONE:      DONE
// ONE:      ThreadSanitizer: reported 1 warnings
