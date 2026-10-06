// -tsan-sfi-directional lets dominance cross a call that may only acquire and
// post-dominance one that may only release. The opposite direction must still
// block, and the race it hides must be reported:
//
// DOM: store x; a wrapper that unlocks m; store x. The other thread takes m
//      after the unlock and writes x; the second store races with that write.
// PD:  store x; a wrapper that locks m; store x. The other thread writes x
//      while holding m; the first store races with that write, which is
//      ordered before the second store by the lock.
//
// RUN: %clang_tsan -O2 -DDOM %s -o %t.dom -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-sfi-judge-calls -mllvm -tsan-sfi-directional && %deflake %run %t.dom 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-DOM
// RUN: %clang_tsan -O2 -DPD %s -o %t.pd -mllvm -tsan-use-dominance-analysis-postdom -mllvm -tsan-sfi-judge-calls -mllvm -tsan-sfi-directional && %deflake %run %t.pd 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-PD
//
// Control: with the wrappers swapped (TWIN), each elision does fire, and
// without -tsan-sfi-directional it does not. The TWIN programs are only
// compiled: run, they would deadlock (nothing unlocks m).
// RUN: %clang_tsan_stock -O2 -DDOM -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-sfi-judge-calls -mllvm -tsan-sfi-directional | FileCheck %s --check-prefix=DOM-TWIN
// RUN: %clang_tsan_stock -O2 -DPD -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-postdom -mllvm -tsan-sfi-judge-calls -mllvm -tsan-sfi-directional | FileCheck %s --check-prefix=PD-TWIN
// RUN: %clang_tsan_stock -O2 -DDOM -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-sfi-judge-calls | FileCheck %s --check-prefix=KEPT
// RUN: %clang_tsan_stock -O2 -DPD -DTWIN -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-postdom -mllvm -tsan-sfi-judge-calls | FileCheck %s --check-prefix=KEPT

#include <pthread.h>
#include <unistd.h>

static long x;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t other_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_barrier_t barrier;
static volatile long counter; // this thread only

__attribute__((noinline)) void spin(long n) {
  for (counter = 0; counter < n; counter++) {
  }
}
__attribute__((noinline)) void lock_it(pthread_mutex_t *p) {
  pthread_mutex_lock(p);
}
__attribute__((noinline)) void unlock_it(pthread_mutex_t *p) {
  pthread_mutex_unlock(p);
}

// DOM-TWIN-LABEL: define {{.*}}@body(
// DOM-TWIN:         call void @__tsan_write8_keep(ptr @x)
// DOM-TWIN-NEXT:    store volatile i64 1, ptr @x
// DOM-TWIN-NOT:     call void @__tsan_write8{{(_keep)?}}(ptr @x)
// DOM-TWIN:         store volatile i64 2, ptr @x
// PD-TWIN-LABEL:  define {{.*}}@body(
// PD-TWIN-NOT:      call void @__tsan_write8{{(_keep)?}}(ptr @x)
// PD-TWIN:          store volatile i64 1, ptr @x
// PD-TWIN:          call void @__tsan_write8_keep(ptr @x)
// PD-TWIN-NEXT:     store volatile i64 2, ptr @x
// KEPT-LABEL:     define {{.*}}@body(
// KEPT:             call void @__tsan_write8(ptr @x)
// KEPT-NEXT:        store volatile i64 1, ptr @x
// KEPT:             call void @__tsan_write8(ptr @x)
// KEPT-NEXT:        store volatile i64 2, ptr @x
__attribute__((noinline)) void body(void) {
#if defined(DOM)
  *(volatile long *)&x = 1; // the cover
#ifndef TWIN
  unlock_it(&m); // the other thread may now take m and write x
#else
  lock_it(&other_m); // only acquires
#endif
  spin(30000000L);
  *(volatile long *)&x = 2; // races with the other thread's write
#else
  *(volatile long *)&x = 1; // races with the other thread's write
#ifndef TWIN
  lock_it(&m); // orders that write before the next store
#else
  unlock_it(&other_m); // only releases
#endif
  *(volatile long *)&x = 2; // the cover
#endif
}

static void *other(void *arg) {
#if defined(DOM)
  pthread_mutex_lock(&m); // after the unlock in body()
  *(volatile long *)&x = 3;
  pthread_mutex_unlock(&m);
#else
  pthread_mutex_lock(&m);
  pthread_barrier_wait(&barrier);
  usleep(100000);
  *(volatile long *)&x = 3; // after the first store in body()
  pthread_mutex_unlock(&m);
#endif
  return 0;
}

int main() {
  pthread_barrier_init(&barrier, 0, 2);
#if defined(DOM)
  pthread_mutex_lock(&m);
#elif defined(TWIN)
  pthread_mutex_lock(&other_m);
#endif
  pthread_t t;
  pthread_create(&t, 0, other, 0);
#if defined(PD)
  pthread_barrier_wait(&barrier); // the other thread holds m
#endif
  body();
#if defined(PD)
#ifndef TWIN
  pthread_mutex_unlock(&m);
#endif
#endif
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// Pinned: the report names the access the analysis must keep -- the covered
// access in the negative variant, the cover in the twin, whose check stays
// when the covered access's goes.
// PIN-DOM: #{{[0-9]+}} body {{.*}}de_sfi_directional.c:66{{[: ]}}
// PIN-PD: #{{[0-9]+}} body {{.*}}de_sfi_directional.c:68{{[: ]}}
