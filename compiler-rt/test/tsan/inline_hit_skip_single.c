// -tsan-inline-hit-test-skip-single: while DynSTC-RT keeps main in single mode
// (dynstc_rt=1), main's inline hit tests skip themselves. Creating a thread
// ends single mode before the child runs, and every test reads the flag again:
// main's write after pthread_create races with the child's write and is
// reported, with the option as without it.
//
// The unsound control reads the flag once, at main's entry. Under dynstc_rt=1
// the stale value skips main's write after pthread_create and the race is
// lost, which shows that the skip fires; under dynstc_rt=0 the flag is clear
// and the control reports the race as well.
//
// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t.ctl -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single -mllvm -tsan-inline-hit-test-skip-single-unsound-control
// RUN: %env_tsan_opts=dynstc_rt=1 %run %t.ctl 2>&1 | FileCheck %s --check-prefix=LOST
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t.ctl 2>&1 | FileCheck %s
// With =miss the flag is tested on a miss only; the same four runs.
// RUN: %clang_tsan -O1 %s -o %t.miss -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=miss
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t.miss 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t.miss 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t.missctl -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=miss -mllvm -tsan-inline-hit-test-skip-single-unsound-control
// RUN: %env_tsan_opts=dynstc_rt=1 %run %t.missctl 2>&1 | FileCheck %s --check-prefix=LOST
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t.missctl 2>&1 | FileCheck %s
// With =fs the flag's copy in the fast state is tested in front; the same
// four runs.
// RUN: %clang_tsan -O1 %s -o %t.fs -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t.fs 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t.fs 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t.fsctl -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-inline-hit-test-skip-single-unsound-control
// RUN: %env_tsan_opts=dynstc_rt=1 %run %t.fsctl 2>&1 | FileCheck %s --check-prefix=LOST
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t.fsctl 2>&1 | FileCheck %s
// REQUIRES: linux
// UNSUPPORTED: !x86_64-target-arch
#include "test.h"

// CHECK: WARNING: ThreadSanitizer: data race
// The race is main's write after pthread_create against the other thread's,
// whichever of the two the report prints first.

int Global;

void *Thread(void *x) {
  barrier_wait(&barrier);
  // CHECK-DAG: {{.*}}inline_hit_skip_single.c:[[@LINE+1]]{{[ :]}}
  Global = 42;
  return NULL;
}

int main() {
  barrier_init(&barrier, 2);
  Global = 1; // main is the only thread: skipped under dynstc_rt=1
  pthread_t t;
  pthread_create(&t, NULL, Thread, NULL);
  // CHECK-DAG: {{.*}}inline_hit_skip_single.c:[[@LINE+1]]{{[ :]}}
  Global = 43;
  barrier_wait(&barrier);
  pthread_join(t, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: DONE

// LOST-NOT: WARNING: ThreadSanitizer
// LOST: DONE
