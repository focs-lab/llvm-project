// Shape 35: the callee stores &local through a pointer loaded from its
// argument array (a[0] == &gp); that publishes local through gp, so local's
// write must stay checked against a thread writing it through gp.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>
_Atomic(int *) gp;
atomic_int done;
__attribute__((noinline)) static void f(void **a) {
  int local = 0;
  *(_Atomic(int *) *)a[0] = &local; // publishes &local through gp
  usleep(1000);
  local = 1;
// CHECK: ea_store_through_unseen_slot.c:[[@LINE-1]]{{[: ]}}
  while (!atomic_load_explicit(&done, memory_order_acquire)) ;
}
// Acquire: local's initialization happens before t2's write, so the one race
// is with local = 1.
static void *t2(void *arg) {
  int *q;
  while (!(q = atomic_load_explicit(&gp, memory_order_acquire))) ;
  *q = 2;
  atomic_store_explicit(&done, 1, memory_order_release);
  return 0;
}
int main(void) {
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  void *a[1];
  a[0] = (void *)&gp;
  f(a);
  pthread_join(t, 0);
  return 0;
}
