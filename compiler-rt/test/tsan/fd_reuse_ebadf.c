// A use after close gets no edge from the descriptor-reuse model (A64 H1):
// P writes x and closes n; the main thread then reads from n, which fails with
// EBADF, and reads x. No call returns n, so the kernel's reuse orders nothing
// here, and the race on x is reported as stock reports it. (A late acquire at
// a number's first intercepted use, once in the model, hid it.)
// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
#include "test.h"
#include <errno.h>

int __tsan_evconf_latch; // the model is on only in a program with EVCONF

long x;
int n;

static void *owner(void *arg) {
  barrier_wait(&barrier);
  *(volatile long *)&x = 1;
  close(n);
  barrier_wait(&barrier);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  int p[2];
  if (pipe(p))
    return 1;
  n = p[0];
  pthread_t t;
  pthread_create(&t, 0, owner, 0);
  barrier_wait(&barrier);
  barrier_wait(&barrier); // P wrote x and closed n
  char c;
  int r = read(n, &c, 1);
  int e = errno;
  long v = *(volatile long *)&x;
  fprintf(stderr, "r=%d ebadf=%d v=%ld\n", r, e == EBADF, v);
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: r=-1 ebadf=1 v=1
