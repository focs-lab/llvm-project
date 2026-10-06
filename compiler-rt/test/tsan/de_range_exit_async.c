// Another thread ends the process while a ranged loop runs (audit A26 test 1,
// audit A38 missing test 8). The range, on the loop's exit, is never reached,
// and the race on element 0 goes unreported: the residual ASYNC-TERM states
// (asynchronous termination of the process, 1 Oct). Stock checks element 0 at
// the first iteration and reports. Control: when main waits for the loop, the
// range runs and reports. TSan's _exit interceptor finalizes: the exit code
// is 66 once a race was reported.
//
// The order is fixed, not timed: main writes element 0 before it lets the
// writer start, and stops the process only once the writer has written
// element 1, which it reads without instrumentation. By then stock has
// checked element 0, and the ranged loop has checked nothing.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.de -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-loop-ranges
// RUN: %env_tsan_opts=atexit_sleep_ms=0 not %run %t.stock exit 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: %env_tsan_opts=atexit_sleep_ms=0 %run %t.de exit 2>&1 | FileCheck %s --check-prefix=LOST
// RUN: %env_tsan_opts=atexit_sleep_ms=0 not %run %t.de join 2>&1 | FileCheck %s --check-prefix=RACE
// The loop is ranged.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-loop-ranges | FileCheck %s --check-prefix=IR

#include "test.h"
#include <stdatomic.h>
#include <string.h>
#include <sys/mman.h>

// 8 MiB of longs; a few divisions per element keep the loop running for tens
// of milliseconds after element 1.
#define N (1L << 20)
static long *buf;
static atomic_int go; // relaxed only: no happens-before
static volatile long divisor = 3;

// IR-LABEL: define {{.*}}@fill(
// IR-NOT:     call void @__tsan_write8(
// IR:         call void @__tsan_write_range_all(
__attribute__((noinline)) static void fill(long *b, long n, long d) {
  long x = n;
  for (long i = 0; i < n; i++) {
    x = x / d + i;
    x = x / d + i;
    x = x / d + i;
    x = x / d + i;
    b[i] = x | 1; // never 0, so main sees the writer pass an element
  }
}

// The writer's progress, read without a check or a record.
__attribute__((no_sanitize("thread"), noinline)) static long peek(long i) {
  return *(volatile long *)&buf[i];
}

static void *writer(void *arg) {
  while (!atomic_load_explicit(&go, memory_order_relaxed)) {
  }
  fill(buf, N, divisor);
  return NULL;
}

int main(int argc, char **argv) {
  buf = (long *)mmap(0, N * sizeof(long), PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  pthread_t t;
  pthread_create(&t, NULL, writer, NULL);
  // After the creation, so nothing orders it with the writer's element 0.
  buf[0] = 1;
  atomic_store_explicit(&go, 1, memory_order_relaxed);
  while (!peek(1)) {
  }
  if (!strcmp(argv[1], "join"))
    pthread_join(t, NULL);
  fprintf(stderr, "DONE\n");
  fflush(stderr);
  _exit(0);
}

// RACE:      WARNING: ThreadSanitizer: data race
// RACE:      DONE

// LOST-NOT:  WARNING: ThreadSanitizer
// LOST:      DONE
