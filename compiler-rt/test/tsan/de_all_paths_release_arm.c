// -tsan-de-all-paths: a release on one arm after that arm's check ends what
// the check stands for. The write after the join keeps its check, and a race
// on it with a thread ordered after the release only is reported (audit A41,
// missing test 11). If the release did not end the arm's fact, the join's
// check would be deleted, and t2 would meet only the arm's record, which the
// release orders before it: no report.
//
// t1 writes x on its taken arm, store-releases f, writes x after the join and
// signals done without TSan seeing it; t2 load-acquires f, waits for done, and
// writes x. Variant "after" (the release after the arm's write): the join's
// write stays checked. Variant "before" (the release before it): the join's
// write is covered and loses its check (the control that the elision fires),
// and t2 is reported against the arm's write. Each variant, in stock and in
// every build with the flag: 1 report.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.ap -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-all-paths
// RUN: %clang_tsan_stock -O1 %s -o %t.timed -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-inline-func-entry-exit -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge -mllvm -tsan-inline-hit-test -mllvm -tsan-de-all-paths
// RUN: %clang_tsan_stock -O1 %s -o %t.ver -mllvm -tsan-use-dominance-analysis -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-de-verified -mllvm -tsan-de-all-paths
// RUN: not %run %t.stock after 2>&1 | FileCheck %s --check-prefix=AFTER
// RUN: not %run %t.ap after 2>&1 | FileCheck %s --check-prefix=AFTER
// RUN: not %run %t.timed after 2>&1 | FileCheck %s --check-prefix=AFTER
// RUN: not %run %t.ver after 2>&1 | FileCheck %s --check-prefix=AFTER
// RUN: not %run %t.stock before 2>&1 | FileCheck %s --check-prefix=BEFORE
// RUN: not %run %t.ap before 2>&1 | FileCheck %s --check-prefix=BEFORE
// RUN: not %run %t.timed before 2>&1 | FileCheck %s --check-prefix=BEFORE
// RUN: not %run %t.ver before 2>&1 | FileCheck %s --check-prefix=BEFORE
// (Static functions come out in the order main uses them: t1_before first.)
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-all-paths | FileCheck %s --check-prefix=IR

#include "test.h"
#include <string.h>

int x, y; // not static: a write-only global would be deleted by GlobalOpt
static int f, done;
static volatile int va = 1, vb = 2, vc = 3, vsel = 0;

// The other side of done, without a check or a record.
__attribute__((no_sanitize("thread"), noinline)) static int peek(int *p) {
  return *(volatile int *)p;
}
__attribute__((no_sanitize("thread"), noinline)) static void poke(int *p) {
  *(volatile int *)p = 1;
}

// IR-LABEL: define {{.*}}@t1_before(
// IR:         call void @__tsan_atomic32_store(
// IR:         call void @__tsan_write4_keep(ptr @x)
// IR-NOT:     call void @__tsan_write4{{(_keep)?}}(ptr @x)
// IR:         ret ptr null
__attribute__((noinline)) static void *t1_before(void *p) {
  if (vsel) {
    *(volatile int *)&x = va;
  } else {
    __atomic_store_n(&f, 1, __ATOMIC_RELEASE);
    *(volatile int *)&x = vb;
    y = 1;
  }
  *(volatile int *)&x = vc;
  poke(&done);
  return NULL;
}

// IR-LABEL: define {{.*}}@t1_after(
// IR:         call void @__tsan_atomic32_store(
// IR:         call void @__tsan_write4(ptr @x)
// IR-NEXT:    store volatile i32 {{.*}}, ptr @x
// IR:         ret ptr null
__attribute__((noinline)) static void *t1_after(void *p) {
  if (vsel) {
    *(volatile int *)&x = va;
  } else {
    *(volatile int *)&x = vb;
    __atomic_store_n(&f, 1, __ATOMIC_RELEASE);
    y = 1;
  }
  *(volatile int *)&x = vc;
  poke(&done);
  return NULL;
}

static void *t2_after_release(void *p) {
  while (!__atomic_load_n(&f, __ATOMIC_ACQUIRE)) {
  }
  while (!peek(&done)) {
  }
  x = 4;
  return NULL;
}

int main(int argc, char **argv) {
  const int before = argc > 1 && !strcmp(argv[1], "before");
  pthread_t a, b;
  pthread_create(&a, NULL, before ? t1_before : t1_after, NULL);
  pthread_create(&b, NULL, t2_after_release, NULL);
  pthread_join(a, NULL);
  pthread_join(b, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// AFTER:      WARNING: ThreadSanitizer: data race
// AFTER-NEXT:   Write of size 4 at {{.*}} by thread
// AFTER-NEXT:     #0 t2_after_release
// AFTER:        Previous write of size 4
// AFTER-NEXT:     #0 t1_after
// AFTER-NOT:  WARNING: ThreadSanitizer
// AFTER:      DONE
// AFTER:      ThreadSanitizer: reported 1 warnings

// BEFORE:      WARNING: ThreadSanitizer: data race
// BEFORE-NEXT:   Write of size 4 at {{.*}} by thread
// BEFORE-NEXT:     #0 t2_after_release
// BEFORE:        Previous write of size 4
// BEFORE-NEXT:     #0 t1_before
// BEFORE-NOT:  WARNING: ThreadSanitizer
// BEFORE:      DONE
// BEFORE:      ThreadSanitizer: reported 1 warnings
