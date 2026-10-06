// -tsan-de-cycle-cut also bounds the walk from the cover to the access: only
// the blocks that reach the access without passing the cover's block are
// scanned. Here the cover is the store at the top of a loop and the access is
// the store after the loop. The first iteration unlocks m, after which the
// other thread takes m and writes x.
//
// In the twin the loop leaves straight from the cover's block, so the unlock
// lies only on paths back to the cover: the access's check goes, and the
// cover's second run reports the race instead. In the negative the loop
// leaves after the unlock, so the access follows the unlock without the cover
// running again: its check stays and reports the race, which is lost if it
// goes.
//
// -O0 keeps the control flow as written; at -O2 loop rotation copies the
// cover out of the loop, and the pair no longer has this shape.
//
// RUN: %clang_tsan -O0 %s -o %t -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-cycle-cut && %deflake %run %t 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-MAIN
// RUN: %clang_tsan -O0 -DTWIN %s -o %t.twin -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-cycle-cut && %deflake %run %t.twin 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-TWIN
//
// Control: in the twin the flag does remove the access's check, and without
// it the check stays; in the negative the check stays with the flag.
// RUN: %clang_tsan_stock -O0 -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-cycle-cut | FileCheck %s --check-prefix=CUT
// RUN: %clang_tsan_stock -O0 -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom | FileCheck %s --check-prefix=NOCUT
// RUN: %clang_tsan_stock -O0 -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-cycle-cut | FileCheck %s --check-prefix=NEG

#include <pthread.h>

static long x;
static long y; // marks the access in the IR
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
// CUT:           store volatile i64 7, ptr @y
// CUT-NEXT:      store volatile i64 2, ptr @x
// NOCUT-LABEL: define {{.*}}@body(
// NOCUT:         call void @__tsan_write8(ptr @x)
// NOCUT-NEXT:    store volatile i64 1, ptr @x
// NOCUT:         store volatile i64 7, ptr @y
// NOCUT-NEXT:    call void @__tsan_write8(ptr @x)
// NOCUT-NEXT:    store volatile i64 2, ptr @x
// NEG-LABEL:   define {{.*}}@body(
// NEG:           call void @__tsan_write8(ptr @x)
// NEG-NEXT:      store volatile i64 1, ptr @x
// NEG:           store volatile i64 7, ptr @y
// NEG-NEXT:      call void @__tsan_write8(ptr @x)
// NEG-NEXT:      store volatile i64 2, ptr @x
__attribute__((noinline)) void body(long n, long first) {
  long i = 0;
top:
  *(volatile long *)&x = 1; // the cover, in every iteration
#ifdef TWIN
  if (i + 1 >= n)
    goto out; // leaves before the unlock
#endif
  if (i == first) {
    pthread_mutex_unlock(&m); // the other thread may now write x
    spin(30000000L);          // and does, while this one waits
  }
#ifndef TWIN
  if (i + 1 >= n)
    goto out; // leaves after the unlock
#endif
  i++;
  goto top;
out:
  *(volatile long *)&y = 7;
  *(volatile long *)&x = 2; // the access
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
#ifdef TWIN
  body(argc + 1, argc - 1); // two iterations; the second runs the cover
#else
  body(argc, argc - 1); // one iteration; the access follows the unlock
#endif
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// Pinned: the report names the access the analysis must keep -- the covered
// access in the negative variant, the cover in the twin, whose check stays
// when the covered access's goes.
// PIN-MAIN: #{{[0-9]+}} body {{.*}}de_cycle_cut_exit.c:76{{[: ]}}
// PIN-TWIN: #{{[0-9]+}} body {{.*}}de_cycle_cut_exit.c:59{{[: ]}}
