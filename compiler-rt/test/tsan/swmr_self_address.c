// Shape 42: head.next = &head writes head and publishes its address in the same
// store. SWMR took it for a plain write in main's single-threaded prefix and
// elided the direct read of head.v, which races with a thread writing head.v
// through the loaded pointer.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-swmr && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <unistd.h>
struct node { struct node *next; int v; };
static struct node head;
static void *w1(void *a) { usleep(2000); head.next->v = 1; return 0; }
static void *w2(void *a) { return (void *)(long)head.v; }
// CHECK: swmr_self_address.c:[[@LINE-1]]{{[: ]}}
int main(int argc, char **argv) {
  pthread_t a, b;
  head.next = &head;
  head.v = argc;
  pthread_create(&a, 0, w1, 0);
  pthread_create(&b, 0, w2, 0);
  pthread_join(a, 0); pthread_join(b, 0);
  return 0;
}
