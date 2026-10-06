// A loop range (-tsan-de-loop-ranges) checks its loop's accesses on the
// loop's exit edges. A ranged loop contains no call (intrinsics that touch no
// memory aside) and nothing that may synchronize, so a thread leaves it other
// than through an exit only from a signal handler that does not return to the
// interrupted code (it exits, jumps out, or edits the saved context), or by
// asynchronous cancellation or termination. Those checks are then never made:
// the residual the widened ASYNC-TERM premise states (1 Oct). This test pins
// it, and shows that a handler that returns loses nothing.
//
// The main thread fills two pages whose second is not writable; the other
// thread wrote element 0 before, ordered by a barrier TSan does not see.
//   jump:   the SIGSEGV handler leaves the loop with siglongjmp. Stock checks
//           element 0 before the fault and reports; the range is never
//           reached, and DE-3R reports nothing: the residual.
//   return: the handler makes the page writable and returns; the store runs
//           again, the loop reaches its exit, and the range reports.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.de -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-loop-ranges
// RUN: not %run %t.stock jump 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: not %run %t.stock return 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: not %run %t.de return 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: %run %t.de jump 2>&1 | FileCheck %s --check-prefix=LOST
// The timed flag sets (audit A38, missing test 9).
// RUN: %clang_tsan_stock -O1 %s -o %t.timed -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-inline-func-entry-exit -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge
// RUN: %clang_tsan_stock -O1 %s -o %t.n1 -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-use-loop-peeling=true -mllvm -tsan-inline-func-entry-exit -mllvm -tsan-de-loop-ranges -mllvm -tsan-de-merge -mllvm -tsan-inline-hit-test
// RUN: not %run %t.timed return 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: %run %t.timed jump 2>&1 | FileCheck %s --check-prefix=LOST
// RUN: not %run %t.n1 return 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: %run %t.n1 jump 2>&1 | FileCheck %s --check-prefix=LOST
//
// The loop is ranged: no per-access check in it, one range on its exit.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-loop-ranges | FileCheck %s --check-prefix=IR

#include "test.h"
#include <setjmp.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int *arr;
static long page;
static sigjmp_buf jb;
static volatile int mode_return;
static invisible_barrier_t b;

static void handler(int sig) {
  if (mode_return) {
    mprotect((char *)arr + page, page, PROT_READ | PROT_WRITE);
    return;
  }
  siglongjmp(jb, 1);
}

// IR-LABEL: define {{.*}}@fill(
// IR-NOT:     call void @__tsan_write4(
// IR:         call void @__tsan_write_range_all(
// IR-NOT:     call void @__tsan_write4(
// IR:         ret void
__attribute__((noinline)) static void fill(int *a, int n) {
  for (int i = 0; i < n; i++)
    a[i] = i;
}

static void *writer(void *p) {
  arr[0] = -1;
  barrier_wait(&b);
  return NULL;
}

int main(int argc, char **argv) {
  mode_return = argc > 1 && !strcmp(argv[1], "return");
  page = sysconf(_SC_PAGESIZE);
  arr = (int *)mmap(0, 2 * page, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  mprotect((char *)arr + page, page, PROT_NONE);
  struct sigaction act;
  memset(&act, 0, sizeof(act));
  act.sa_handler = handler;
  sigemptyset(&act.sa_mask);
  sigaction(SIGSEGV, &act, 0);
  barrier_init(&b, 2);
  pthread_t t;
  pthread_create(&t, 0, writer, 0);
  barrier_wait(&b);
  if (!sigsetjmp(jb, 1))
    fill(arr, (int)(2 * page / sizeof(int)));
  fprintf(stderr, "DONE\n");
  pthread_join(t, 0);
  return 0;
}

// RACE:     WARNING: ThreadSanitizer: data race
// RACE:     DONE

// LOST-NOT: WARNING: ThreadSanitizer
// LOST:     DONE
// LOST-NOT: WARNING: ThreadSanitizer
