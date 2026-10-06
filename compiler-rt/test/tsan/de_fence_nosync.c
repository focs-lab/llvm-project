// -tsan-de-fence-nosync lets dominance cross a fence, for which the runtime
// does nothing but a hardware fence. An atomic store with release ordering
// still blocks it: here the other thread acquires that store and writes x,
// and the store to x after the release races with that write.
//
// RUN: %clang_tsan -O2 %s -o %t -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-fence-nosync && %deflake %run %t 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-MAIN
// RUN: %clang_tsan -O2 -DTWIN %s -o %t.twin -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-fence-nosync && %deflake %run %t.twin 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-TWIN
//
// Control: with a fence in place of the release (TWIN), the flag does remove
// the second store's check, and without it the check stays.
// RUN: %clang_tsan_stock -O2 -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-fence-nosync | FileCheck %s --check-prefix=ELIDED
// RUN: %clang_tsan_stock -O2 -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom | FileCheck %s --check-prefix=KEPT

#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>

static long x;
static atomic_int flag;
static volatile long counter; // this thread only

__attribute__((noinline)) void spin(long n) {
  for (counter = 0; counter < n; counter++) {
  }
}

// ELIDED-LABEL: define {{.*}}@body(
// ELIDED:         call void @__tsan_write8_keep(ptr @x)
// ELIDED-NEXT:    store volatile i64 1, ptr @x
// ELIDED-NOT:     call void @__tsan_write8{{(_keep)?}}(ptr @x)
// ELIDED:         store volatile i64 2, ptr @x
// KEPT-LABEL:   define {{.*}}@body(
// KEPT:           call void @__tsan_write8(ptr @x)
// KEPT-NEXT:      store volatile i64 1, ptr @x
// KEPT:           call void @__tsan_write8(ptr @x)
// KEPT-NEXT:      store volatile i64 2, ptr @x
__attribute__((noinline)) void body(void) {
  *(volatile long *)&x = 1; // the cover
#ifndef TWIN
  atomic_store_explicit(&flag, 1, memory_order_release);
#else
  atomic_thread_fence(memory_order_seq_cst);
#endif
  spin(30000000L);
  *(volatile long *)&x = 2; // races with the other thread's write
}

static void *other(void *arg) {
#ifndef TWIN
  while (!atomic_load_explicit(&flag, memory_order_acquire)) {
  }
#else
  usleep(100000); // unsynchronized: races with the cover
#endif
  *(volatile long *)&x = 3;
  return 0;
}

int main() {
  pthread_t t;
  pthread_create(&t, 0, other, 0);
  body();
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// Pinned: the report names the access the analysis must keep -- the covered
// access in the negative variant, the cover in the twin, whose check stays
// when the covered access's goes.
// PIN-MAIN: #{{[0-9]+}} body {{.*}}de_fence_nosync.c:45{{[: ]}}
// PIN-TWIN: #{{[0-9]+}} body {{.*}}de_fence_nosync.c:38{{[: ]}}
