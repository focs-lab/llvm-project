// -tsan-inline-func-entry-exit must leave the thread's trace and shadow stack as
// the __tsan_func_entry/__tsan_func_exit calls do. One program, built both ways:
// the trace digests (event kinds and order, parts, position, shadow-stack depth),
// the symbolized shadow stacks and the race report must be the same text, once
// addresses and pids are normalised. The previous access's stack in the report
// is restored from the trace, after more than 32K calls have switched trace
// parts; exceptions and longjmp unwind through instrumented frames first.
//
// RUN: %clangxx_tsan -O1 %s -o %t.call
// RUN: %clangxx_tsan -O1 %s -o %t.inline -mllvm -tsan-inline-func-entry-exit
// RUN: %clangxx_tsan -O1 %s -o %t.unified -mllvm -tsan-inline-func-entry-exit -mllvm -tsan-inline-func-exit-unified
// RUN: not %run %t.call 2>&1 | sed -E -e 's/0x[0-9a-f]+/ADDR/g' -e 's/pid=[0-9]+/pid/' -e 's/ \([^ ()]*\+ADDR\)//' -e 's/tid=[0-9]+, (running|finished)/tid/' > %t.call.txt
// RUN: not %run %t.inline 2>&1 | sed -E -e 's/0x[0-9a-f]+/ADDR/g' -e 's/pid=[0-9]+/pid/' -e 's/ \([^ ()]*\+ADDR\)//' -e 's/tid=[0-9]+, (running|finished)/tid/' > %t.inline.txt
// RUN: diff %t.call.txt %t.inline.txt
// RUN: not %run %t.unified 2>&1 | sed -E -e 's/0x[0-9a-f]+/ADDR/g' -e 's/pid=[0-9]+/pid/' -e 's/ \([^ ()]*\+ADDR\)//' -e 's/tid=[0-9]+, (running|finished)/tid/' > %t.unified.txt
// RUN: diff %t.call.txt %t.unified.txt
// RUN: FileCheck %s < %t.inline.txt
//
// The inline build has no entry or exit call on the fast path of a small function.
// RUN: %clangxx_tsan -O1 -S -emit-llvm %s -o - -mllvm -tsan-inline-func-entry-exit | FileCheck %s --check-prefix=IR

#include "test.h"
#include <setjmp.h>
#include <stdexcept>

extern "C" unsigned long long __tsan_testonly_trace_digest();
extern "C" void __tsan_testonly_print_shadow_stack();

long x;
static jmp_buf jb;

// After a recursive call: keeps it from becoming a loop (tail recursion
// elimination runs before instrumentation), so each level has its own frame.
#define KEEP_FRAME() asm volatile("" ::: "memory")

// IR-LABEL: define {{.*}}@_Z4leafi(
// IR:         load atomic volatile i64
// IR:         store volatile i64 2, ptr
// The asm counts as a call, so leaf gets an entry and an exit but makes no
// access (whose event size would depend on the code layout).
__attribute__((noinline)) int leaf(int i) {
  asm volatile("");
  return i * 3 + 1;
}

__attribute__((noinline)) int deep(int n) {
  if (n == 0) {
    __tsan_testonly_print_shadow_stack();
    return 0;
  }
  int r = deep(n - 1);
  KEEP_FRAME();
  return r + 1;
}

__attribute__((noinline)) void thrower(int n) {
  if (n == 0)
    throw std::runtime_error("x");
  thrower(n - 1);
  KEEP_FRAME();
}

__attribute__((noinline)) void jumper(int n) {
  if (n == 0)
    longjmp(jb, 1);
  jumper(n - 1);
  KEEP_FRAME();
}

__attribute__((noinline)) void writer_bottom() { x = 1; }
__attribute__((noinline)) void writer_mid(int n) {
  if (n == 0)
    writer_bottom();
  else
    writer_mid(n - 1);
  KEEP_FRAME();
}

void *Thread(void *arg) {
  long s = 0;
  for (int i = 0; i < 40000; i++)  // > 32K entry and exit events: parts switch
    s += leaf(i);
  fprintf(stderr, "T digest after loop %llx s=%ld\n", __tsan_testonly_trace_digest(), s);
  try {
    thrower(5);
  } catch (const std::exception &) {
  }
  if (!setjmp(jb))
    jumper(5);
  fprintf(stderr, "T digest after unwinding %llx\n", __tsan_testonly_trace_digest());
  writer_mid(4);  // the previous access, its stack restored from the trace
  barrier_wait(&barrier);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  fprintf(stderr, "main digest at start %llx\n", __tsan_testonly_trace_digest());
  deep(6);
  fprintf(stderr, "main digest after deep %llx\n", __tsan_testonly_trace_digest());
  pthread_t t;
  pthread_create(&t, 0, Thread, 0);
  barrier_wait(&barrier);
  x = 2;  // races with writer_bottom
  pthread_join(t, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: main digest at start
// CHECK-NEXT: #0 deep(int) {{.*}}inline_func_entry_exit.cpp:[[@LINE-60]]
// CHECK-NEXT: #1 deep
// CHECK-NEXT: #2 deep
// CHECK-NEXT: #3 deep
// CHECK-NEXT: #4 deep
// CHECK-NEXT: #5 deep
// CHECK-NEXT: #6 main
// CHECK: main digest after deep
// CHECK: T digest after loop
// CHECK: T digest after unwinding
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: Previous write
// CHECK-NEXT: #0 writer_bottom() {{.*}}inline_func_entry_exit.cpp:
// CHECK-NEXT: #1 writer_mid(int)
// CHECK-NEXT: #2 writer_mid
// CHECK-NEXT: #3 writer_mid
// CHECK-NEXT: #4 writer_mid
// CHECK-NEXT: #5 writer_mid
// CHECK-NEXT: #6 Thread
// CHECK: DONE
