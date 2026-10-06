// -tsan-inline-hit-test-skip-single with fibers. Creating a fiber goes through
// ThreadCreate, which ends the creator's single mode, and a fiber's own flag is
// always clear. So main's write after __tsan_create_fiber is tested, and races
// with the fiber's write across a switch without synchronization. Each test
// reads the flag through the thread pointer it loads itself.
//
// The unsound control reads main's flag once, at main's entry, where it is set
// under dynstc_rt=1: main's write is then skipped and the race is lost, which
// shows that the skip fires. Under dynstc_rt=0 the control reports the race.
//
// RUN: %clangxx_tsan -O1 %s -o %t -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clangxx_tsan -O1 %s -o %t.ctl -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single -mllvm -tsan-inline-hit-test-skip-single-unsound-control
// RUN: %env_tsan_opts=dynstc_rt=1 %run %t.ctl 2>&1 | FileCheck %s --check-prefix=LOST
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t.ctl 2>&1 | FileCheck %s
// With =miss the flag is tested on a miss only; the same four runs.
// RUN: %clangxx_tsan -O1 %s -o %t.miss -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=miss
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t.miss 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t.miss 2>&1 | FileCheck %s
// RUN: %clangxx_tsan -O1 %s -o %t.missctl -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=miss -mllvm -tsan-inline-hit-test-skip-single-unsound-control
// RUN: %env_tsan_opts=dynstc_rt=1 %run %t.missctl 2>&1 | FileCheck %s --check-prefix=LOST
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t.missctl 2>&1 | FileCheck %s
// With =fs the flag's copy in the fast state is tested in front; the same
// four runs.
// RUN: %clangxx_tsan -O1 %s -o %t.fs -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs
// RUN: %env_tsan_opts=dynstc_rt=1 %deflake %run %t.fs 2>&1 | FileCheck %s
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t.fs 2>&1 | FileCheck %s
// RUN: %clangxx_tsan -O1 %s -o %t.fsctl -mllvm -tsan-inline-hit-test -mllvm -tsan-inline-hit-test-max-loop=0 -mllvm -tsan-inline-hit-test-skip-single=fs -mllvm -tsan-inline-hit-test-skip-single-unsound-control
// RUN: %env_tsan_opts=dynstc_rt=1 %run %t.fsctl 2>&1 | FileCheck %s --check-prefix=LOST
// RUN: %env_tsan_opts=dynstc_rt=0 %deflake %run %t.fsctl 2>&1 | FileCheck %s
// REQUIRES: linux
// UNSUPPORTED: !x86_64-target-arch
#include "sanitizer_common/sanitizer_ucontext.h"
#include "test.h"

char stack[64 * 1024] __attribute__((aligned(16)));

ucontext_t uc, orig_uc;
void *fiber, *orig_fiber;

int var;

void func() {
  var = 1;
  __tsan_switch_to_fiber(orig_fiber, __tsan_switch_to_fiber_no_sync);
  swapcontext(&uc, &orig_uc);
}

int main() {
  orig_fiber = __tsan_get_current_fiber();
  fiber = __tsan_create_fiber(0);
  getcontext(&uc);
  uc.uc_stack.ss_sp = stack;
  uc.uc_stack.ss_size = sizeof(stack);
  uc.uc_link = 0;
  makecontext(&uc, func, 0);
  var = 2;
  __tsan_switch_to_fiber(fiber, __tsan_switch_to_fiber_no_sync);
  swapcontext(&orig_uc, &uc);
  __tsan_destroy_fiber(fiber);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: DONE

// LOST-NOT: WARNING: ThreadSanitizer
// LOST: DONE
