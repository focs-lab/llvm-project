// pub() stores a pointer it loaded from its argument into a global: the
// caller's l, whose address the argument's slot held, is published, and the
// write l = 1 must stay checked against a thread writing l through gp.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
#include <pthread.h>
#include <unistd.h>
int *gp;
__attribute__((noinline)) static void pub(int **in) { gp = *in; }
static void *t2(void *a) {
  usleep(5000);
  int *q = gp;
  *q = 2;
  return 0;
}
__attribute__((noinline)) void writer(void) {
  int l = 0;
  int *p = &l;
  pub(&p);
  l = 1;
  usleep(20000);
}
int main(void) {
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  writer();
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
