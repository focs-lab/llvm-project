// In the child of a multi-threaded process only the forking thread exists,
// and the runtime ignores every access there. The active-thread count must
// say so, letting the single-thread fast paths (the DynSTC guard reads the
// count) skip calls whose checks would be ignored anyway. The parent's count
// is unchanged.
//
// RUN: %clang_tsan -O1 %s -o %t && %run %t 2>&1 | FileCheck %s
// UNSUPPORTED: darwin
#include "test.h"
#include <sys/wait.h>

extern volatile unsigned __tsan_active_thread_count;

void *Thread(void *x) {
  barrier_wait(&barrier);
  return NULL;
}

int main() {
  barrier_init(&barrier, 2);
  pthread_t t;
  pthread_create(&t, NULL, Thread, NULL);
  fprintf(stderr, "parent before fork: %u\n", __tsan_active_thread_count);
  pid_t pid = fork();
  if (pid == 0) {
    fprintf(stderr, "child: %u\n", __tsan_active_thread_count);
    _exit(0);
  }
  waitpid(pid, NULL, 0);
  fprintf(stderr, "parent after fork: %u\n", __tsan_active_thread_count);
  barrier_wait(&barrier);
  pthread_join(t, NULL);
  return 0;
}

// CHECK: parent before fork: 2
// CHECK: child: 1
// CHECK: parent after fork: 2
