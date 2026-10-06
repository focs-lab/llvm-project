// SWMR's thread-root rule and library code that calls back into the program
// (audit A37, H2). A logger thread, running while main writes g, prints to an
// ostream whose streambuf is the program's: std::ostream::operator<< starts
// no thread, but it calls Buf::overflow, which reads g. The rule must not
// take "starts no thread" for "runs no program code": g keeps its checks and
// the race is reported, as by stock.
//
// RUN: echo '# tsan-external-symbols v1' > %t.ext
// RUN: %clangxx_tsan_stock -O1 %s -o %t -mllvm -tsan-use-swmr -mllvm -tsan-swmr-thread-roots -mllvm -tsan-whole-program -mllvm -tsan-external-symbols=%t.ext
// RUN: not %run %t 2>&1 | FileCheck %s
// RUN: %clangxx_tsan_stock -O1 %s -o %t.stock
// RUN: not %run %t.stock 2>&1 | FileCheck %s

#include <ostream>
#include <pthread.h>
#include <stdio.h>
#include <streambuf>
#include <unistd.h>

static int g;
volatile int sink; // keeps the read of g: `return g ? c : c` folds to `c`

struct Buf : std::streambuf {
  int_type overflow(int_type c) override {
    sink = g;
    return c;
  }
};

static void *logger(void *p) {
  for (int i = 0; i < 100; i++) {
    *(std::ostream *)p << i;
    usleep(1000);
  }
  return 0;
}

static void *reader(void *) { return (void *)(long)g; }

int main(int argc, char **) {
  std::ostream *out = new std::ostream(new Buf);
  pthread_t l, r;
  pthread_create(&l, 0, logger, out);
  usleep(20000);
  g = argc;
  pthread_create(&r, 0, reader, 0);
  pthread_join(l, 0);
  pthread_join(r, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: DONE
