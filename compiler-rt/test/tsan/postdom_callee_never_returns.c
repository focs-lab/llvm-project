// Shape 38: post-dominance removed the check of a load before a call to a
// sync-free callee that never returns, relying on a store after the call that
// never runs. The callee spins on a cycle with two entries (SPIN), which
// LoopInfo does not see, or polls by mutual tail recursion (RECURSION); either
// way it counted as returning. The race with the other thread's write must be
// reported, and reports are printed when detected, so the spin never ending
// does not hide them.
//
// RUN: %clang_tsan -O2 -DSPIN %s -o %t.spin -mllvm -tsan-use-dominance-analysis-postdom && %deflake %run %t.spin 2>&1 | FileCheck %s
// RUN: %clang_tsan -O2 -DRECURSION %s -o %t.rec -mllvm -tsan-use-dominance-analysis-postdom && %deflake %run %t.rec 2>&1 | FileCheck %s
//
// Control: with a callee that returns, post-dominance does remove the load's
// check, so the lines above test the elision and not a shape it never takes;
// with either callee that never returns, the check stays.
// RUN: %clang_tsan_stock -O2 -DRETURNS -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-postdom | FileCheck %s --check-prefix=CONTROL
// RUN: %clang_tsan_stock -O2 -DSPIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-postdom | FileCheck %s --check-prefix=KEPT
// RUN: %clang_tsan_stock -O2 -DRECURSION -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-postdom | FileCheck %s --check-prefix=KEPT
//
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: Write of size 8
// CHECK: Previous read of size 4

#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

static long x;
static volatile int flag[2]; // never set

#if defined(SPIN)
__attribute__((noinline)) int wait_for_flag(volatile int *f, int c0) {
  if (c0)
    goto e1;
  goto e2;
e1:
  if (f[0] == 0)
    goto e2;
  return 0;
e2:
  if (f[1] == 0)
    goto e1;
  return 0;
}
#elif defined(RECURSION)
// Uninstrumented: a stream of function entries and exits would overwrite the
// trace the report needs, and stock TSan would lose the report too.
__attribute__((noinline, disable_sanitizer_instrumentation)) int
poll_b(volatile int *f, int c0);
__attribute__((noinline, disable_sanitizer_instrumentation)) int
poll_a(volatile int *f, int c0) {
  if (f[0] != 0)
    return 0;
  __attribute__((musttail)) return poll_b(f, c0);
}
__attribute__((noinline, disable_sanitizer_instrumentation)) int
poll_b(volatile int *f, int c0) {
  if (f[1] != 0)
    return 0;
  __attribute__((musttail)) return poll_a(f, c0);
}
__attribute__((noinline)) int wait_for_flag(volatile int *f, int c0) {
  return poll_a(f, c0);
}
#else
__attribute__((noinline)) int wait_for_flag(volatile int *f, int c0) {
  return c0 ? f[0] : f[1];
}
#endif

// The load of x is the only 4-byte access to x in the file, and the store
// of 2 the only one of that value, so the checks cannot match elsewhere.
// CONTROL-LABEL: define {{.*}}@load_call_store
// CONTROL-NOT:     call void @__tsan_read4
// CONTROL:         call void @__tsan_write8_keep(ptr @x)
// CONTROL-NEXT:    store i64 2, ptr @x
// KEPT-LABEL:    define {{.*}}@load_call_store
// KEPT:            call void @__tsan_read4(ptr @x)
// KEPT-NEXT:       load i32, ptr @x
__attribute__((noinline)) void load_call_store(int c0) {
  int r = *(int *)&x; // races with the other thread's write
// CHECK: postdom_callee_never_returns.c:[[@LINE-1]]{{[: ]}}
  wait_for_flag(flag, c0 + r);
  x = 2; // never reached
}

static void *writer(void *arg) {
  usleep(100000);
  *(volatile long *)&x = 7;
  usleep(300000);
  exit(0);
}

int main(int argc, char **argv) {
  pthread_t t;
  pthread_create(&t, 0, writer, 0);
  load_call_store(argc > 0);
  return 0;
}
