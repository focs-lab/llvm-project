// Shape 44: g and a weak default h call each other. The sync-free summary
// skipped calls within that cycle, so it never asked about the weak h, and
// dominance crossed the call g(1) as if nothing in it could synchronize. The
// h the linker picks is the helper unit's, which unlocks m; the other thread
// then takes m and writes x, racing with the store to x after g(1). The race
// must be reported. (NO_SCC: h does not call back into g; the call to the
// weak h is judged on its own, as shape 40 made it.)
//
// RUN: %clang_tsan -O2 -DHELPER -c %s -o %t.helper.o
// RUN: %clang_tsan -O2 %s %t.helper.o -o %t -mllvm -tsan-use-dominance-analysis-dom && %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O2 -DNO_SCC %s %t.helper.o -o %t.noscc -mllvm -tsan-use-dominance-analysis-dom && %deflake %run %t.noscc 2>&1 | FileCheck %s
//
// Control: with every member strong (STRONG, one unit) dominance does remove
// the store's check, and with the weak member it stays.
// RUN: %clang_tsan_stock -O2 -DSTRONG -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom | FileCheck %s --check-prefix=ELIDED
// RUN: %clang_tsan_stock -O2 -S -emit-llvm %s -o - -mllvm -tsan-use-dominance-analysis-dom | FileCheck %s --check-prefix=KEPT
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <unistd.h>

void g(int n);
extern pthread_mutex_t m;

#ifdef HELPER

static int released_once; // this thread only

void h(int n) {
  if (!released_once) {
    released_once = 1;
    pthread_mutex_unlock(&m); // a release inside g(1)
    usleep(100000);           // the other thread takes m and writes x
  }
  if (n > 0)
    g(n - 1);
}

#else

long x;
pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static volatile int sink;

#ifdef STRONG
__attribute__((noinline)) void h(int n) {
#else
__attribute__((weak, noinline)) void h(int n) {
#endif
#ifndef NO_SCC
  if (n > 0)
    g(n - 1);
#else
  sink = n;
#endif
}

__attribute__((noinline)) void g(int n) { h(n); }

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
  g(1);                     // the helper's h unlocks m
  *(volatile long *)&x = 2; // races with the other thread's write
// CHECK: de_weak_scc_member.c:[[@LINE-1]]{{[: ]}}
}

static void *other(void *arg) {
  pthread_mutex_lock(&m); // after the unlock inside g(1)
  *(volatile long *)&x = 3;
  pthread_mutex_unlock(&m);
  return 0;
}

int main() {
  pthread_mutex_lock(&m);
  pthread_t t;
  pthread_create(&t, 0, other, 0);
  body();
  pthread_join(t, 0);
  return 0;
}

#endif
