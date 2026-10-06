// A range checks a loop's accesses at the loop's exit; a race reported there
// needs the other thread's stack, which the runtime restores from that
// thread's trace. A thread keeps only a few trace parts, so when the other
// thread makes enough accesses while the loop runs, its stack can no longer be
// restored and the report is dropped (audit A38, F3, missing test 3). Stock
// checks element 0 at the first iteration, while the stack is still there.
//
// t2 writes buf[0]; t1 then fills buf in a ranged loop that runs until t2
// says stop; once t1 has written element 1 (read without instrumentation, so
// stock has checked element 0 by then), t2 makes 400 000 instrumented calls
// (about 1.6 million trace events, against the 3 parts of 2^15 events a thread
// keeps by default). Pinned as lost: the trace-history loss awaits a ruling
// (P5). Control: when t2 stops at once, the range reports.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.de -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-loop-ranges
// RUN: not %run %t.stock long 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: %run %t.de long 2>&1 | FileCheck %s --check-prefix=LOST
// RUN: not %run %t.de short 2>&1 | FileCheck %s --check-prefix=RACE
// The loop is ranged, and stop is read in it.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-loop-ranges | FileCheck %s --check-prefix=IR

#include "test.h"
#include <stdatomic.h>
#include <string.h>
#include <sys/mman.h>

#define N (64L << 20) // an upper bound; t1 normally stops well before
static unsigned char *buf;
static int stop;
static atomic_int t2_wrote; // relaxed only: no happens-before
static volatile long divisor = 3;
static volatile long sink;
static int calls;

// Writing stop uninstrumented keeps t1's reads of it from reporting.
__attribute__((no_sanitize("thread"), noinline)) static void set_stop(void) {
  *(volatile int *)&stop = 1;
}

// IR-LABEL: define {{.*}}@fill(
// IR-NOT:     call void @__tsan_write1(
// IR:         call void @__tsan_read4(ptr @stop)
// IR:         call void @__tsan_write_range_all(
__attribute__((noinline)) static long fill(unsigned char *b, long n, long d) {
  long x = n, i;
  for (i = 0; i < n; i++) {
    // A few divisions keep each iteration slow, and the memory touched small.
    x = x / d + i;
    x = x / d + i;
    x = x / d + i;
    x = x / d + i;
    b[i] = (unsigned char)(x | 1); // never 0, so t2 sees t1 pass an element
    if (*(volatile int *)&stop)
      break;
  }
  return i;
}

// t1's progress, read without a check or a record.
__attribute__((no_sanitize("thread"), noinline)) static int peek(long i) {
  return *(volatile unsigned char *)&buf[i];
}

static void *t1(void *arg) {
  while (!atomic_load_explicit(&t2_wrote, memory_order_relaxed)) {
  }
  sink = fill(buf, N, divisor);
  return NULL;
}

__attribute__((noinline)) static void bump(int *p) { (*p)++; }

static void *t2(void *arg) {
  buf[0] = 1;
  atomic_store_explicit(&t2_wrote, 1, memory_order_relaxed);
  while (!peek(1)) {
  }
  if (arg)
    for (int i = 0; i < 400000; i++)
      bump(&calls);
  set_stop();
  return NULL;
}

int main(int argc, char **argv) {
  buf = (unsigned char *)mmap(0, N, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1,
                              0);
  int long_mode = !strcmp(argv[1], "long");
  pthread_t a, b;
  pthread_create(&a, NULL, t1, NULL);
  pthread_create(&b, NULL, t2, long_mode ? (void *)1 : NULL);
  pthread_join(a, NULL);
  pthread_join(b, NULL);
  fprintf(stderr, "DONE %d\n", calls);
  return 0;
}

// RACE:      WARNING: ThreadSanitizer: data race
// RACE-NOT:  WARNING: ThreadSanitizer
// RACE:      DONE
// RACE:      ThreadSanitizer: reported 1 warnings

// LOST-NOT:  WARNING: ThreadSanitizer
// LOST:      DONE 400000
