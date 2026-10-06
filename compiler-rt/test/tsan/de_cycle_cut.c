// -tsan-de-cycle-cut scans only the cycles that avoid the cover's block. Here
// the second store of each iteration is covered by an earlier store to x, and
// the first iteration unlocks m in a block of its own, after which the other
// thread takes m and writes x; the second iteration's store races with that
// write.
//
// With the cover once before the loop, the store's cycle avoids the cover and
// passes the unlock in another block of the loop, so the store keeps its check
// and reports the race. In the twin the cover runs in every iteration: the
// store's check goes, and the cover's own check reports the race instead.
//
// RUN: %clang_tsan -O2 %s -o %t -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-cycle-cut && %deflake %run %t 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-MAIN
// RUN: %clang_tsan -O2 -DTWIN %s -o %t.twin -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-cycle-cut && %deflake %run %t.twin 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-TWIN
//
// Control: in the twin the flag does remove the store's check, and without it
// the check stays; in the negative the check stays with the flag.
// RUN: %clang_tsan_stock -O2 -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-cycle-cut | FileCheck %s --check-prefix=CUT
// RUN: %clang_tsan_stock -O2 -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom | FileCheck %s --check-prefix=NOCUT
// RUN: %clang_tsan_stock -O2 -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-cycle-cut | FileCheck %s --check-prefix=NEG

#include <pthread.h>

static long x;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static volatile long counter; // this thread only

// Synchronizes with nothing.
__attribute__((noinline)) void spin(long n) {
  for (counter = 0; counter < n; counter++) {
  }
}

// CUT-LABEL:   define {{.*}}@body(
// CUT:           call void @__tsan_write8_keep(ptr @x)
// CUT-NEXT:      store volatile i64 1, ptr @x
// CUT-NEXT:      store volatile i64 2, ptr @x
// NOCUT-LABEL: define {{.*}}@body(
// NOCUT:         call void @__tsan_write8(ptr @x)
// NOCUT-NEXT:    store volatile i64 1, ptr @x
// NOCUT-NEXT:    call void @__tsan_write8(ptr @x)
// NOCUT-NEXT:    store volatile i64 2, ptr @x
// NEG-LABEL:   define {{.*}}@body(
// NEG:           call void @__tsan_write8(ptr @x)
// NEG-NEXT:      store volatile i64 1, ptr @x
// NEG:           call void @__tsan_write8(ptr @x)
// NEG-NEXT:      store volatile i64 2, ptr @x
__attribute__((noinline)) void body(int n, int first) {
#ifndef TWIN
  *(volatile long *)&x = 1; // the cover, once
#endif
  for (int i = 0; i < n; i++) {
#ifdef TWIN
    *(volatile long *)&x = 1; // the cover, in every iteration
#endif
    *(volatile long *)&x = 2; // covered; its second run races
    if (i == first) {         // not peeled: first is not a constant
      pthread_mutex_unlock(&m); // the other thread may now write x
      spin(30000000L);          // and does, while this one waits
    }
  }
}

static void *other(void *arg) {
  pthread_mutex_lock(&m); // after the unlock in the first iteration
  *(volatile long *)&x = 3;
  pthread_mutex_unlock(&m);
  return 0;
}

int main(int argc, char **argv) {
  pthread_mutex_lock(&m);
  pthread_t t;
  pthread_create(&t, 0, other, 0);
  body(argc + 1, argc - 1);
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// Pinned: the report names the access the analysis must keep -- the covered
// access in the negative variant, the cover in the twin, whose check stays
// when the covered access's goes.
// PIN-MAIN: #{{[0-9]+}} body {{.*}}de_cycle_cut.c:55{{[: ]}}
// PIN-TWIN: #{{[0-9]+}} body {{.*}}de_cycle_cut.c:53{{[: ]}}
