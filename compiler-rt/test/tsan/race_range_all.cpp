// RUN: %clangxx_tsan -O1 %s -o %t && not %run %t 2>&1 | FileCheck %s

// __tsan_write_range_all checks and records every granule of the range, even
// after one of them reports a race: two threads race with it on elements 0 and
// 2, and both races are reported. The stock __tsan_write_range stops at the
// first racing granule (and skips a range whose first granule holds the
// marker a report leaves), so on the same shape it reports only element 0 --
// which is why the compiler's loop ranges cannot use it.

#include "test.h"

extern "C" {
void __tsan_write_range(void *addr, unsigned long size);
void __tsan_write_range_all(void *addr, unsigned long size);
}

long a[4], b[4];

void *Thread1(void *x) {
  a[0] = 1;
  b[0] = 1;
  barrier_wait(&barrier);
  return 0;
}

void *Thread2(void *x) {
  a[2] = 1;
  b[2] = 1;
  barrier_wait(&barrier);
  return 0;
}

int main() {
  barrier_init(&barrier, 3);
  pthread_t t1, t2;
  pthread_create(&t1, 0, Thread1, 0);
  pthread_create(&t2, 0, Thread2, 0);
  barrier_wait(&barrier);
  fprintf(stderr, "PHASE all\n");
  __tsan_write_range_all(a, sizeof(a));
  fprintf(stderr, "PHASE stock\n");
  __tsan_write_range(b, sizeof(b));
  fprintf(stderr, "DONE\n");
  pthread_join(t1, 0);
  pthread_join(t2, 0);
  return 0;
}

// CHECK: PHASE all
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: Location is global 'a'
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: Location is global 'a'
// CHECK: PHASE stock
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: Location is global 'b'
// CHECK-NOT: WARNING: ThreadSanitizer: data race
// CHECK: DONE
