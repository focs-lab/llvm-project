// With -tsan-preserve-most-entries the plain and unaligned checks call the
// __tsan_*_pm entries. A first access by each of two unordered threads misses,
// so the race must still be reported: for every aligned size, 16 bytes, an
// unaligned access and a read racing with a write. The code must call the _pm
// entries, not the plain ones.
//
// The inline hit test is switched off, whatever the harness injects: it would
// take these accesses, and the disassembly check is about the _pm calls.
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-preserve-most-entries -mllvm -tsan-inline-hit-test=false
// RUN: llvm-objdump -d --no-show-raw-insn %t | FileCheck %s --check-prefix=ASM
// RUN: %deflake %run %t 1 2>&1 | FileCheck %s
// RUN: %deflake %run %t 2 2>&1 | FileCheck %s
// RUN: %deflake %run %t 4 2>&1 | FileCheck %s
// RUN: %deflake %run %t 8 2>&1 | FileCheck %s
// RUN: %deflake %run %t 16 2>&1 | FileCheck %s
// RUN: %deflake %run %t 3 2>&1 | FileCheck %s
// RUN: %deflake %run %t 0 2>&1 | FileCheck %s
// UNSUPPORTED: !x86_64-target-arch, darwin
#include "test.h"
#include <stdint.h>
#include <string.h>

uint8_t G1;
uint16_t G2;
uint32_t G4;
uint64_t G8;
__int128 G16 __attribute__((aligned(16)));
char U[16];
int Size;

__attribute__((noinline)) void Write(int v) {
  switch (Size) {
  case 1: G1 = v; break;
  case 2: G2 = v; break;
  case 4: G4 = v; break;
  case 8: G8 = v; break;
  case 16: G16 = v; break;
  case 3: memcpy(&U[3], &v, 4); break; // 4 bytes at an unaligned address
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
    fprintf(stderr, "read %d\n", Read()); // read, racing with the thread's write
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
// ASM-DAG: <__tsan_write1_pm>
// ASM-DAG: <__tsan_write2_pm>
// ASM-DAG: <__tsan_write4_pm>
// ASM-DAG: <__tsan_write8_pm>
// ASM-DAG: <__tsan_write16_pm>
// ASM-DAG: <__tsan_unaligned_write4_pm>
// ASM-LABEL: <Read>:
// ASM: <__tsan_read4_pm>
