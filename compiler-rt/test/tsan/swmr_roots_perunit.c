// SWMR's thread-root rule in per-unit compiles (audit A37, H1). Unit A writes
// its static g in main after calling through hook, which unit B defines and
// which starts a thread that reads g. Unit A sees neither the hook's target
// nor the thread: the rule runs in whole-program compiles only, so here g
// keeps its checks and the race is reported, as by stock.
//
// RUN: %clang_tsan_stock -O1 -c %s -DUNIT_A -o %t.a.o -mllvm -tsan-use-swmr -mllvm -tsan-swmr-thread-roots
// RUN: %clang_tsan_stock -O1 -c %s -DUNIT_B -o %t.b.o -mllvm -tsan-use-swmr -mllvm -tsan-swmr-thread-roots
// RUN: %clang_tsan_stock %t.a.o %t.b.o -o %t
// RUN: not %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan_stock -O1 -c %s -DUNIT_A -o %t.a.stock.o
// RUN: %clang_tsan_stock -O1 -c %s -DUNIT_B -o %t.b.stock.o
// RUN: %clang_tsan_stock %t.a.stock.o %t.b.stock.o -o %t.stock
// RUN: not %run %t.stock 2>&1 | FileCheck %s

#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#ifdef UNIT_A
static int g;
int get_g(void) { return g; }
extern void (*hook)(void);
__attribute__((noinline)) static void init(int v) { g = v; }
int main(int argc, char **argv) {
  hook();
  usleep(100000);
  init(argc);
  sleep(1);
  fprintf(stderr, "DONE\n");
  return 0;
}
#else
int get_g(void);
static void *t(void *a) {
  for (int i = 0; i < 50; i++) {
    get_g();
    usleep(10000);
  }
  return 0;
}
static void spawn(void) {
  pthread_t p;
  pthread_create(&p, 0, t, 0);
}
void (*hook)(void) = spawn;
#endif

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: DONE
