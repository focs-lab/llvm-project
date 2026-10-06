// SWMR's thread-root rule (-tsan-swmr-thread-roots) in a whole-program
// compile. A logger thread runs while main writes g. Created after the write,
// the reader is ordered after it, and g is read-only for it: no race, and the
// rule drops g's checks (the IR control shows it). Created before the write
// (-DEARLY), the reader races with it: the rule must keep the checks, and the
// race is reported as by stock (audit A37).
//
// RUN: echo '# tsan-external-symbols v1' > %t.ext
// DEFINE: %{rule} = -mllvm -tsan-use-swmr -mllvm -tsan-swmr-thread-roots -mllvm -tsan-whole-program -mllvm -tsan-external-symbols=%t.ext
// RUN: %clang_tsan_stock -O1 %s -DEARLY -o %t.early.stock
// RUN: %clang_tsan_stock -O1 %s -DEARLY -o %t.early %{rule}
// RUN: not %run %t.early.stock 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: not %run %t.early 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: %clang_tsan_stock -O1 %s -o %t.late %{rule}
// RUN: %run %t.late 2>&1 | FileCheck %s --check-prefix=QUIET
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - %{rule} | FileCheck %s --check-prefix=IR
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-swmr -mllvm -tsan-whole-program -mllvm -tsan-external-symbols=%t.ext | FileCheck %s --check-prefix=IR-OFF

#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static int g;

static void *logger(void *a) {
  usleep(300000);
  return 0;
}

// IR-LABEL:     define internal {{.*}}@init(
// IR-NOT:         call void @__tsan_write4(ptr @g)
// IR:             ret void
__attribute__((noinline)) static void init(int v) { g = v; }

// IR-LABEL:     define internal {{.*}}@reader(
// IR-NOT:         call void @__tsan_read4(ptr @g)
// IR:             ret ptr
// IR-OFF-LABEL: define internal {{.*}}@reader(
// IR-OFF:         call void @__tsan_read4(ptr @g)
static void *reader(void *a) {
  usleep(100000);
  return (void *)(long)g;
}

int main(int argc, char **argv) {
  pthread_t l, r;
  pthread_create(&l, 0, logger, 0);
#ifdef EARLY
  pthread_create(&r, 0, reader, 0);
  usleep(200000);
  init(argc);
#else
  init(argc);
  pthread_create(&r, 0, reader, 0);
#endif
  pthread_join(r, 0);
  pthread_join(l, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// RACE:      WARNING: ThreadSanitizer: data race
// RACE:      DONE

// QUIET-NOT: WARNING: ThreadSanitizer
// QUIET:     DONE
