// -tsan-batch-checks checks a run of accesses with one call in front of the
// run's first access. A run must not span a call: the thread's clock moves at
// a release, and a check made before it stamps the access with the epoch the
// release hands to other threads.
//
// Here the writer thread posts a semaphore and then writes x; the main thread
// waits on the semaphore and writes x too. The two writes race: the writer's
// comes after its post. With the call ending the run, the writer's x = 1 and
// y = 2 are checked by a batch after sem_post, and the race is reported
// whichever of the two checks runs second. The control lets runs span calls:
// the batch then moves in front of y = 1, above the sem_post, stamps x = 1
// with the epoch main acquires, and the race is lost.
//
// RUN: %clang_tsan -O2 %s -o %t -mllvm -tsan-batch-checks && %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan_stock -O2 %s -o %t.ctl -mllvm -tsan-batch-checks -mllvm -tsan-batch-checks-unsound-control=span-calls && %run %t.ctl 2>&1 | FileCheck %s --check-prefix=LOST
//
// IR controls: the batch after the post in the sound build, and in front of
// it in the control.
// RUN: %clang_tsan_stock -O2 -S -emit-llvm %s -o - -mllvm -tsan-batch-checks | FileCheck %s --check-prefix=IR
// RUN: %clang_tsan_stock -O2 -S -emit-llvm %s -o - -mllvm -tsan-batch-checks -mllvm -tsan-batch-checks-unsound-control=span-calls 2>/dev/null | FileCheck %s --check-prefix=IR-CTL

#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>

long x, y;
static sem_t s;
static volatile long sink;

// IR-LABEL:     define {{.*}}@writer(
// IR:             call void @__tsan_write8(ptr @y)
// IR:             call i32 @sem_post(
// IR:             call preserve_mostcc i32 @__tsan_check_batch2(i64 51, ptr @x, ptr @y)
// IR-CTL-LABEL: define {{.*}}@writer(
// IR-CTL:         call preserve_mostcc i32 @__tsan_check_batch3(i64 819, ptr @y, ptr @x, ptr @y)
// IR-CTL:         call i32 @sem_post(
__attribute__((noinline)) void writer(void) {
  *(volatile long *)&y = 1;
  sem_post(&s);
  // The report names this line: the slow path calls the ordinary entry at
  // the member's own location.
  // CHECK: WARNING: ThreadSanitizer: data race
  // CHECK: #{{[0-9]+}} writer {{.*}}batch_checks_release.c:[[@LINE+1]]
  *(volatile long *)&x = 1;
  *(volatile long *)&y = 2;
}

static void *thread(void *arg) {
  writer();
  return 0;
}

int main() {
  sem_init(&s, 0, 0);
  pthread_t t;
  pthread_create(&t, 0, thread, 0);
  sem_wait(&s);
  *(volatile long *)&x = 2;
  pthread_join(t, 0);
  sink = x + y;
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: DONE
// LOST-NOT: WARNING: ThreadSanitizer
// LOST: DONE
