// Shape 48: publish() is nocapture readonly (its memcpy of 8 bytes becomes an
// i64 copy) and copies main's pointer to local out of the box into g_ptr. The
// write local = 1 must stay checked against t2's write through g_ptr.
// Reproducer by the paper lane (paper-lane-evidence/ea-memcpy-through-caller-box).

// RUN: %clang_tsan -O1 %s -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <string.h>
int *g_ptr;
sem_t go;
__attribute__((noinline)) void publish(int **c) { memcpy(&g_ptr, c, sizeof(int *)); }
static void *t2(void *a) { sem_wait(&go); *g_ptr = 3; return 0; }
int main(void) {
  int local = 0;
  int *box[1] = { &local };
  pthread_t t;
  sem_init(&go, 0, 0);
  pthread_create(&t, 0, t2, 0);
  publish(box);
  sem_post(&go);
  local = 1;
// CHECK: ea_nocapture_contents.c:[[@LINE-1]]{{[: ]}}
  pthread_join(t, 0);
  printf("%d\n", local);
  return 0;
}
