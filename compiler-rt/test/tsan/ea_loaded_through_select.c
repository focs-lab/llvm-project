// Shape 45: **s writes what x->p or y->p holds -- counter, stored by init(),
// which writer() never saw -- through a pointer loaded via a select of the two
// slots. The write must stay checked against a thread writing counter.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
int counter;
struct box {
  int *p;
};
__attribute__((noinline)) void init(struct box *b) { b->p = &counter; }
static void *t2(void *a) {
  usleep(5000);
  counter = 3;
  return 0;
}
__attribute__((noinline)) void writer(int c) {
  struct box *x = malloc(sizeof *x), *y = malloc(sizeof *y);
  init(x);
  init(y);
  int **s = c ? &x->p : &y->p;
  **s = 1;
// CHECK: ea_loaded_through_select.c:[[@LINE-1]]{{[: ]}}
  free(x);
  free(y);
}
int main(int argc, char **argv) {
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  writer(argc > 5);
  usleep(20000);
  pthread_join(t, 0);
  return 0;
}
