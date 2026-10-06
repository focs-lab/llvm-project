// close_range and closefrom release only numbers the runtime knows as open: a
// release over a number nobody opened would order the caller before the next
// creator of that number, which the kernel does not (the deviation from A64 L2).
// T writes x and calls closefrom(100), above every open number; the main
// thread then gets 100 from dup2 and reads x. The race is reported (a runtime
// that released over every entry it holds, open or not, hid it).
// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
#include "test.h"

void closefrom(int lowfd);
int __tsan_evconf_latch; // the model is on only in a program with EVCONF

long x;

static void *closer(void *arg) {
  barrier_wait(&barrier);
  *(volatile long *)&x = 1;
  closefrom(100);
  barrier_wait(&barrier);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  // The runtime's entries for numbers 0-1023 exist once one of them is used: a
  // range close skips a block none of whose numbers it ever saw.
  (void)write(2, "", 0);
  pthread_t t;
  pthread_create(&t, 0, closer, 0);
  barrier_wait(&barrier);
  barrier_wait(&barrier); // T wrote x and closed from 100
  int m = dup2(0, 100);
  long v = *(volatile long *)&x;
  fprintf(stderr, "m=%d v=%ld\n", m, v);
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: m=100 v=1
