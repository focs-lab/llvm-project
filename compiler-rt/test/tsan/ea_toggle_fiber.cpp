// EA's interceptor toggle raises the running ThreadState's ignore_interceptors
// count, not the one of the OS thread's own state in its TLS placeholder. Under
// the fiber API another OS thread can run that placeholder state. Here main
// switches to a fiber, a second thread resumes main's original state, and while
// the fiber runs a toggled memset of a large local buffer on the first OS
// thread, the second thread's memcpy reads a buffer that a third thread wrote
// without synchronization. That read must be checked; a toggle on the
// placeholder state silenced it. The IR run shows that the memset is toggled at
// all; without the toggle the run would prove nothing. Both runs pass the
// escape analysis themselves, as lit's default flags can leave it out, and let
// it toggle without a whole-program summary (a single-file program defines no
// C-library name). -O0: at -O1 the memset's value is forwarded to the reads and
// the memset deleted.
// RUN: %clang_tsan -O0 -mllvm -tsan-use-escape-analysis-global -mllvm -tsan-ea-toggle-without-summary %s -S -emit-llvm -o - | FileCheck %s --check-prefix=IR
// RUN: %clang_tsan -O0 -mllvm -tsan-use-escape-analysis-global -mllvm -tsan-ea-toggle-without-summary %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// UNSUPPORTED: darwin, tvos, watchos
#include "sanitizer_common/sanitizer_ucontext.h"
#include "test.h"
#include <string.h>
#include <sys/mman.h>

enum { kBig = 256 << 20, kStack = kBig + (16 << 20) };

ucontext_t uc, orig_uc, thr_uc;
void *fiber, *orig_fiber;
invisible_barrier_t written;
char shared[64], dst[64];
int ready, go;
volatile int sink;

void *ResumeMain(void *arg) {
  __tsan_switch_to_fiber(orig_fiber, 0);
  swapcontext(&thr_uc, &orig_uc);
  return 0;
}

void *Writer(void *arg) {
  for (int i = 0; i < 64; i++)
    shared[i] = 2;
  barrier_wait(&written);
  return 0;
}

// IR-LABEL: define {{.*}}void @FiberMain(
// IR: %tsan.interceptors.off{{[0-9]*}} = add i32
// IR: call void @llvm.memset
// IR: %tsan.interceptors.on{{[0-9]*}} = sub i32
extern "C" void FiberMain() {
  char big[kBig];
  pthread_t b, c;
  pthread_create(&b, 0, ResumeMain, 0);
  pthread_create(&c, 0, Writer, 0);
  pthread_detach(b);
  pthread_detach(c);
  while (!__atomic_load_n(&ready, __ATOMIC_RELAXED)) {
  }
  __atomic_store_n(&go, 1, __ATOMIC_RELAXED);
  memset(big, 1, sizeof big);
  sink = big[0] + big[kBig / 2] + big[kBig - 1];
  for (;;)
    pause();
}

int main() {
  barrier_init(&written, 2);
  orig_fiber = __tsan_get_current_fiber();
  fiber = __tsan_create_fiber(0);
  void *stack = mmap(0, kStack, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  getcontext(&uc);
  uc.uc_stack.ss_sp = stack;
  uc.uc_stack.ss_size = kStack;
  uc.uc_link = 0;
  makecontext(&uc, FiberMain, 0);
  __tsan_switch_to_fiber(fiber, 0);
  swapcontext(&orig_uc, &uc);
  // From here on, main's original state runs on the second OS thread.
  barrier_wait(&written);
  __atomic_store_n(&ready, 1, __ATOMIC_RELAXED);
  while (!__atomic_load_n(&go, __ATOMIC_RELAXED)) {
  }
  memcpy(dst, shared, sizeof shared);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: DONE
