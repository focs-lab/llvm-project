// -tsan-sfi-judge-calls judges a callee's calls to functions without a body by
// the library table and the intrinsic properties, so a callee that copies with
// memcpy no longer blocks dominance-based elimination. A callee that also
// unlocks still synchronizes: here the other thread takes the lock after that
// unlock and writes x, and the store to x after the call races with it. The
// store must keep its check and report the race.
//
// RUN: %clang_tsan -O2 %s -o %t -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-sfi-judge-calls && %deflake %run %t 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-MAIN
// RUN: %clang_tsan -O2 -DTWIN %s -o %t.twin -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-sfi-judge-calls && %deflake %run %t.twin 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-TWIN
//
// Control: in the twin, whose callee only copies, the flag does remove the
// store's check, and without the flag it stays.
// RUN: %clang_tsan_stock -O2 -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-sfi-judge-calls | FileCheck %s --check-prefix=JUDGED
// RUN: %clang_tsan_stock -O2 -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom | FileCheck %s --check-prefix=KEPT

#include <pthread.h>
#include <string.h>
#include <unistd.h>

static long x;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static char src[64], dst[64];

// Copies, then waits long enough for the other thread to write x; the wait
// is a spin on a volatile counter, which synchronizes with nothing.
__attribute__((noinline)) void work(int n) {
  memcpy(dst, src, n);
#ifndef TWIN
  pthread_mutex_unlock(&m); // the other thread may now write x
#endif
  for (volatile long i = 0; i < 30000000L; i++) {
  }
}

// JUDGED-LABEL: define {{.*}}@body(
// JUDGED:         call void @__tsan_write8_keep(ptr @x)
// JUDGED-NEXT:    store volatile i64 1, ptr @x
// JUDGED-NOT:     call void @__tsan_write8{{(_keep)?}}(ptr @x)
// JUDGED:         store volatile i64 2, ptr @x
// KEPT-LABEL:   define {{.*}}@body(
// KEPT:           call void @__tsan_write8(ptr @x)
// KEPT-NEXT:      store volatile i64 1, ptr @x
// KEPT:           call void @__tsan_write8(ptr @x)
// KEPT-NEXT:      store volatile i64 2, ptr @x
__attribute__((noinline)) void body(int n) {
  *(volatile long *)&x = 1; // the cover
  work(n);
  *(volatile long *)&x = 2; // races with the other thread's write
}

static void *other(void *arg) {
#ifndef TWIN
  pthread_mutex_lock(&m); // after the unlock in work()
#else
  usleep(100000); // unsynchronized: races with the cover
#endif
  *(volatile long *)&x = 3;
#ifndef TWIN
  pthread_mutex_unlock(&m);
#endif
  return 0;
}

int main(int argc, char **argv) {
  pthread_mutex_lock(&m);
  pthread_t t;
  pthread_create(&t, 0, other, 0);
  body(argc + 15);
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// Pinned: the report names the access the analysis must keep -- the covered
// access in the negative variant, the cover in the twin, whose check stays
// when the covered access's goes.
// PIN-MAIN: #{{[0-9]+}} body {{.*}}de_sfi_judge_calls.c:48{{[: ]}}
// PIN-TWIN: #{{[0-9]+}} body {{.*}}de_sfi_judge_calls.c:46{{[: ]}}
