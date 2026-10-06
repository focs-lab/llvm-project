// With dynstc_rt=1 a thread that an acquiring join left alone skips its plain
// checks: MemoryAccess returns at the flag right after the fast-path test. The
// miss paths that continue after a test the caller already ran must do the
// same: *_miss2 under -tsan-inline-hit-test, and the preserve_most entries'
// miss handoff under -tsan-preserve-most-entries. A skipped miss records
// nothing, so the shadow cell of a global written only here stays empty; with
// the option off it holds the write. The plain entries are the control.
// Compiled without the analyses: the write's check must be there to skip.
//
// RUN: %clang_tsan_stock -O1 %s -o %t-plain
// RUN: %env_tsan_opts=dynstc_rt=1 %run %t-plain 2>&1 | FileCheck %s --check-prefix=SKIP
// RUN: %env_tsan_opts=dynstc_rt=0 %run %t-plain 2>&1 | FileCheck %s --check-prefix=KEEP
// RUN: %clang_tsan_stock -O1 %s -o %t-n1 -mllvm -tsan-inline-hit-test
// RUN: llvm-objdump -d --no-show-raw-insn %t-n1 | FileCheck %s --check-prefix=N1
// RUN: %env_tsan_opts=dynstc_rt=1 %run %t-n1 2>&1 | FileCheck %s --check-prefix=SKIP
// RUN: %env_tsan_opts=dynstc_rt=0 %run %t-n1 2>&1 | FileCheck %s --check-prefix=KEEP
// RUN: %clang_tsan_stock -O1 %s -o %t-pm -mllvm -tsan-preserve-most-entries
// RUN: llvm-objdump -d --no-show-raw-insn %t-pm | FileCheck %s --check-prefix=PM
// RUN: %env_tsan_opts=dynstc_rt=1 %run %t-pm 2>&1 | FileCheck %s --check-prefix=SKIP
// RUN: %env_tsan_opts=dynstc_rt=0 %run %t-pm 2>&1 | FileCheck %s --check-prefix=KEEP
// UNSUPPORTED: !x86_64-target-arch, darwin
#include "test.h"
#include <stdint.h>

long Fresh; // written only by Write, after the join

static void *Nop(void *x) { return NULL; }

__attribute__((noinline)) void Write(void) { Fresh = 1; }

// The shadow cell of an address (x86-64 Linux mapping), read without
// instrumentation: it is the runtime's memory, not the program's.
__attribute__((noinline, no_sanitize("thread"))) static int
Recorded(void *p) {
  uintptr_t a = (uintptr_t)p;
  volatile uint32_t *cell =
      (volatile uint32_t *)(0x100000000000ull + ((a & 0xffff8ffffffffff8ull) << 1));
  int any = 0;
  for (int i = 0; i < 4; i++)
    any |= cell[i] != 0;
  return any;
}

int main() {
  pthread_t t;
  pthread_create(&t, NULL, Nop, NULL);
  pthread_join(t, NULL); // main is alone again, and the join acquired
  Write();
  fprintf(stderr, "recorded %d\n", Recorded(&Fresh));
  return 0;
}

// SKIP: recorded 0
// KEEP: recorded 1
// N1-LABEL: <Write>:
// N1: <__tsan_write8_miss2>
// PM-LABEL: <Write>:
// PM: <__tsan_write8_pm>
