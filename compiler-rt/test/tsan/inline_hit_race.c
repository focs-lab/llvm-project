// With -tsan-inline-hit-test a plain access runs the fast-path test inline and
// calls a *_miss2 entry only on a miss. A first write by each of two unordered
// threads misses, so the race must still be reported, for every size and for
// a read racing with a write; the code must call the miss entries, not the
// plain ones.
//
// The inline test is asked for everywhere (max-loop 0), whatever limit the
// harness injects: the disassembly check is about these calls.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0
// RUN: llvm-objdump -d --no-show-raw-insn %t | FileCheck %s --check-prefix=ASM
// RUN: %deflake %run %t 1 2>&1 | FileCheck %s
// RUN: %deflake %run %t 2 2>&1 | FileCheck %s
// RUN: %deflake %run %t 4 2>&1 | FileCheck %s
// RUN: %deflake %run %t 8 2>&1 | FileCheck %s
// RUN: %deflake %run %t 0 2>&1 | FileCheck %s
// UNSUPPORTED: !x86_64-target-arch
#include "test.h"
#include <stdint.h>

uint8_t G1;
uint16_t G2;
uint32_t G4;
uint64_t G8;
int Size;

__attribute__((noinline)) void Write(int v) {
  switch (Size) {
  case 1: G1 = v; break;
  case 2: G2 = v; break;
  case 4: G4 = v; break;
  case 8: G8 = v; break;
  }
}
__attribute__((noinline)) int Read(void) { return G4; }

void *Thread(void *x) {
  barrier_wait(&barrier);
  Write(2);
  return NULL;
}

int main(int argc, char **argv) {
  Size = atoi(argv[1]);
  barrier_init(&barrier, 2);
  pthread_t t;
  pthread_create(&t, NULL, Thread, NULL);
  if (Size == 0) {
    Size = 4;
    fprintf(stderr, "read %d\n", Read());  // read, racing with the thread's write
  } else {
    Write(1);
  }
  barrier_wait(&barrier);
  pthread_join(t, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: DONE

// ASM-LABEL: <Write>:
// ASM-NOT: <__tsan_write{{[1248]}}>
// ASM: <__tsan_write{{[1248]}}_miss2>
// ASM-LABEL: <Read>:
// ASM-NOT: <__tsan_read4>
// ASM: <__tsan_read4_miss2>
