// A pointer loaded from memory is not judged by what the function saw stored
// there: a->q = &l does not vouch for a->p, which the caller set to &g. The
// write *a->p must stay checked against a thread writing g.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race
#include <pthread.h>
#include <unistd.h>
int g;
struct s { int *p; int *q; };
static void *t2(void *a) {
  usleep(5000);
  g = 3;
  return 0;
}
__attribute__((noinline)) static void f(struct s *a) {
  int l = 0;
  a->q = &l;
  *a->p = 1;
// CHECK: ea_loaded_sibling_field.c:[[@LINE-1]]{{[: ]}}
  a->q = 0;
}
int main(void) {
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  struct s st = {&g, 0};
  f(&st);
  usleep(20000);
  pthread_join(t, 0);
  return 0;
}
