// Shape 43: __builtin_setjmp lowers to llvm.eh.sjlj.setjmp, which carries no
// returns_twice attribute. __builtin_longjmp returns through it after
// pthread_create, so the store after it runs beside the reader thread; STC
// took it for main's single-threaded prefix.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-single-threaded && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <unistd.h>
static int G, rounds;
static void *jb[5];
static void *reader(void *a) { usleep(1000); return (void *)(long)G; }
__attribute__((noinline)) static void jump(void) { __builtin_longjmp(jb, 1); }
int main(int argc, char **argv) {
  pthread_t t1;
  __builtin_setjmp(jb);
  G = argc + rounds;
// CHECK: stc_builtin_setjmp.c:[[@LINE-1]]{{[: ]}}
  if (rounds++ == 0) { pthread_create(&t1, 0, reader, 0); usleep(500); jump(); }
  pthread_join(t1, 0);
  return G < 0; // 0: %deflake takes a nonzero exit for a report and stops
}
