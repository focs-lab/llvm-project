// Loop ranges (-tsan-de-loop-ranges) at run time, against stock, on shapes the
// IR tests only read (audit A38, missing tests 6 and 7):
//   neighbour: the loop writes a[1..4]; another thread wrote a[0], which shares
//              a[1]'s granule, and a[5], which shares a[4]'s. The range covers
//              exactly the bytes written: no race.
//   inside:    another thread wrote a[1] (the first granule's written half):
//              the range reports it.
//   break:     the loop leaves early, at a data-dependent element, through a
//              second exit; another thread wrote the element it last wrote:
//              that exit's range reports it.
//   down:      the loop runs downwards (negative step); another thread wrote
//              the last element written, a[1]: reported.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.de -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-loop-ranges
// RUN: %run %t.stock neighbour 2>&1 | FileCheck %s --check-prefix=QUIET
// RUN: %run %t.de neighbour 2>&1 | FileCheck %s --check-prefix=QUIET
// RUN: not %run %t.stock inside 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: not %run %t.de inside 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: not %run %t.stock break 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: not %run %t.de break 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: not %run %t.stock down 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: not %run %t.de down 2>&1 | FileCheck %s --check-prefix=RACE
// Each loop is ranged. Clang emits the static functions in the order of
// their use, so each has its own prefix.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o %t.ll -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-loop-ranges
// RUN: FileCheck %s --check-prefix=IRUP < %t.ll
// RUN: FileCheck %s --check-prefix=IRBRK < %t.ll
// RUN: FileCheck %s --check-prefix=IRDOWN < %t.ll

#include "test.h"
#include <string.h>

int a[16] __attribute__((aligned(8))); // not static: kept by GlobalOpt
static volatile int lo = 1, hi = 5, stop = 3;
static invisible_barrier_t b;
static const char *mode;

// IRUP-LABEL: define {{.*}}@up(
// IRUP-NOT:     call void @__tsan_write4(
// IRUP:         call void @__tsan_write_range_all(
// IRUP-NOT:     call void @__tsan_write4(
// IRUP:         {{^}}}
__attribute__((noinline)) static void up(int l, int h) {
  for (int i = l; i < h; i++)
    a[i] = i;
}

// IRBRK-LABEL: define {{.*}}@up_break(
// IRBRK-NOT:     call void @__tsan_write4(
// IRBRK:         call void @__tsan_write_range_all(
// IRBRK-NOT:     call void @__tsan_write4(
// IRBRK:         {{^}}}
__attribute__((noinline)) static void up_break(int l, int h, int s) {
  for (int i = l; i < h; i++) {
    a[i] = i;
    if (i == s)
      break;
  }
}

// IRDOWN-LABEL: define {{.*}}@down(
// IRDOWN-NOT:     call void @__tsan_write4(
// IRDOWN:         call void @__tsan_write_range_all(
// IRDOWN-NOT:     call void @__tsan_write4(
// IRDOWN:         {{^}}}
__attribute__((noinline)) static void down(int h, int l) {
  for (int i = h; i >= l; i--)
    a[i] = i;
}

static void *other(void *p) {
  if (!strcmp(mode, "neighbour")) {
    a[0] = -1;
    a[5] = -1;
  } else if (!strcmp(mode, "inside") || !strcmp(mode, "down")) {
    a[1] = -1;
  } else {
    a[3] = -1; // the element the break exit writes last
  }
  barrier_wait(&b);
  return NULL;
}

int main(int argc, char **argv) {
  mode = argv[1];
  barrier_init(&b, 2);
  pthread_t t;
  pthread_create(&t, NULL, other, NULL);
  barrier_wait(&b);
  if (!strcmp(mode, "break"))
    up_break(lo, 12, stop);
  else if (!strcmp(mode, "down"))
    down(hi - 1, lo);
  else
    up(lo, hi);
  pthread_join(t, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// RACE:      WARNING: ThreadSanitizer: data race
// RACE:      DONE

// QUIET-NOT: WARNING: ThreadSanitizer
// QUIET:     DONE
