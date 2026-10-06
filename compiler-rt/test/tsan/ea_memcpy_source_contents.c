// Shape 46: d->name is what s->name held -- gbuf, stored by cfg_new(), which
// writer() never saw -- copied by memcpy. The write through it must stay
// checked against a thread writing gbuf.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int gbuf[4];
struct cfg {
  int *name;
  long pad[7];
};
__attribute__((noinline)) struct cfg *cfg_new(void) {
  struct cfg *c = malloc(sizeof *c);
  memset(c, 0, sizeof *c);
  c->name = gbuf;
  return c;
}
static void *t2(void *a) {
  usleep(5000);
  gbuf[0] = 3;
  return 0;
}
__attribute__((noinline)) void writer(void) {
  struct cfg *s = cfg_new();
  struct cfg *d = malloc(sizeof *d);
  memcpy(d, s, sizeof *d);
  d->name[0] = 1;
// CHECK: ea_memcpy_source_contents.c:[[@LINE-1]]{{[: ]}}
  // d and s are not freed. A free(d) here is a call that may write through d,
  // so shape 39's rule would escape d's recorded pointee, and the block's
  // escape state would then keep the check above by itself: the test passed
  // on a compiler without 46's fix.
}
int main(void) {
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  writer();
  usleep(20000);
  pthread_join(t, 0);
  return 0;
}
