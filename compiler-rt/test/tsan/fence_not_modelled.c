// The runtime does not model fences: __tsan_atomic_thread_fence is a hardware
// fence and nothing else. So message passing through a release fence and a
// relaxed store, read back by a relaxed load and an acquire fence -- correct
// C11 -- is reported as a race. -tsan-de-fence-nosync relies on exactly this:
// if TSan ever gives fences their meaning, this test fails, and that flag has
// to be revisited.
//
// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s

#include <pthread.h>
#include <stdatomic.h>

int data; // not static, and read into a volatile: GlobalOpt must not fold it
static atomic_int flag;
static volatile int sink;

static void *producer(void *arg) {
  data = 42;
  atomic_thread_fence(memory_order_release);
  atomic_store_explicit(&flag, 1, memory_order_relaxed);
  return 0;
}

int main() {
  pthread_t t;
  pthread_create(&t, 0, producer, 0);
  while (!atomic_load_explicit(&flag, memory_order_relaxed)) {
  }
  atomic_thread_fence(memory_order_acquire);
  sink = data;
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
