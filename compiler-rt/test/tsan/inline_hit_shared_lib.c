// The inline test reads the thread state through the runtime's exported TLS
// placeholder. Shared libraries (FFmpeg's) must reach it too: a race inside a
// -fPIC library built with -tsan-inline-hit-test is reported.
//
// RUN: rm -rf %t-dir && mkdir %t-dir
// The inline test is asked for everywhere (max-loop 0), whatever limit the
// harness injects: the disassembly check is about these calls.
// RUN: %clang_tsan -O1 -fPIC -shared %s -DBUILD_SO -o %t-dir/libinlinehit.so -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0
// RUN: llvm-objdump -R %t-dir/libinlinehit.so | FileCheck %s --check-prefix=DYN
// RUN: llvm-objdump -d --no-show-raw-insn %t-dir/libinlinehit.so | FileCheck %s --check-prefix=ASM
// RUN: %clang_tsan -O1 %s -o %t -L%t-dir -linlinehit -Wl,-rpath,%t-dir
// RUN: %deflake %run %t 2>&1 | FileCheck %s
// UNSUPPORTED: !x86_64-target-arch, darwin
#include "test.h"

#ifdef BUILD_SO
long G;
void LibWrite(long v) { G = v; }
#else
void LibWrite(long v);

void *Thread(void *x) {
  barrier_wait(&barrier);
  LibWrite(2);
  return NULL;
}

int main() {
  barrier_init(&barrier, 2);
  pthread_t t;
  pthread_create(&t, NULL, Thread, NULL);
  LibWrite(1);
  barrier_wait(&barrier);
  pthread_join(t, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}
#endif

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: DONE

// The thread pointer is reached through a TLS offset the loader resolves against
// the executable's exported placeholder, and a miss goes through the PLT.
// DYN: R_X86_64_TPOFF64 __tsan_thread_placeholder
// ASM-LABEL: <LibWrite>:
// ASM: <__tsan_write8_miss2@plt>
