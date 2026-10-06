// Shape 40: the program defines its own strlen, which takes and releases a
// mutex. DE read the call off the library sync-free table by name, let
// dominance cross it, and the second write lost its check against a thread that
// took the mutex in between.

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-dominance-analysis && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stddef.h>
#include <unistd.h>
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
__attribute__((noinline)) size_t strlen(const char *s) {
  pthread_mutex_lock(&m);
  size_t n = 0;
  while (s[n]) n++;
  pthread_mutex_unlock(&m);
  return n;
}
int x;
static void *t2(void *a) {
  usleep(5000);
  pthread_mutex_lock(&m);
  x = 3;
  pthread_mutex_unlock(&m);
  return 0;
}
__attribute__((noinline)) size_t writer(const char *s) {
  x = 1;
  size_t n = strlen(s); // acquires and releases m inside
  x = 2;
// CHECK: dominance_defined_library_name.c:[[@LINE-1]]{{[: ]}}
  return n;
}
int main(int argc, char **argv) {
  pthread_t t;
  pthread_create(&t, 0, t2, 0);
  writer(argv[0]);
  usleep(20000);
  pthread_join(t, 0);
  return 0;
}
