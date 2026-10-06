// A module without quiet words needs the phase guard's hooks whatever latched
// first (A62c L1): with them off, a quiet thread's ignore bit outlives the
// release, creation or handler that would have ended its trap, and an inline
// word of that module, which keeps bit 31, can equal the thread's own atomic
// record (A62b L4). The main module latches off through
// __tsan_phase_latch_off while M has skipped nothing since the first creation,
// so the hooks go off at the busy thread's next release. Then a module built
// with the spec but without quiet words is loaded: its __tsan_phase_init must
// turn the hooks back on, latched (before the fix it returned early and left
// them off).
// RUN: %clang_tsan -O1 %s -fPIC -shared -DLIB -o %t.so \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_skip_word.spec
// RUN: %clang_tsan -O1 %s -o %t -ldl -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_skip_word.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %run %t %t.so 2>&1 | FileCheck %s
#ifdef LIB
int lib_fn(void) { return 1; }
#else
#  include "test.h"
#  include <dlfcn.h>
#  include <stdatomic.h>

void __tsan_phase_latch_off(void) __attribute__((weak));
int __tsan_phase_hooks_on(void) __attribute__((weak));
_Atomic int stop;
pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
long h;

static void *busy(void *arg) {
  while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
    pthread_mutex_lock(&mu);
    pthread_mutex_unlock(&mu);
    h++; // after the release: never quiet for long
  }
  return 0;
}

int main(int argc, char **argv) {
  pthread_t b;
  pthread_create(&b, 0, busy, 0);
  if (__tsan_phase_latch_off)
    __tsan_phase_latch_off();
  for (int i = 0; i < 1000 && __tsan_phase_hooks_on && __tsan_phase_hooks_on();
       i++)
    usleep(1000); // the busy thread's next release clears the hooks
  fprintf(stderr, "BEFORE %d\n", __tsan_phase_hooks_on ? __tsan_phase_hooks_on() : -1);
  void *lib = dlopen(argv[1], RTLD_NOW);
  if (!lib) {
    fprintf(stderr, "dlopen: %s\n", dlerror());
    return 1;
  }
  fprintf(stderr, "AFTER %d\n", __tsan_phase_hooks_on ? __tsan_phase_hooks_on() : -1);
  atomic_store_explicit(&stop, 1, memory_order_relaxed);
  pthread_join(b, 0);
  return 0;
}
#endif

// CHECK: BEFORE 0
// CHECK: AFTER 1
// CHECK: ThreadSanitizer: phase guard: {{.*}}latch=off {{.*}}latch-cause=compiler-latch-off {{.*}}hooks=on
