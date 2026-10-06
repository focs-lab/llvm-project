// E2: a release store of &s into a global counts as a safe publication when
// every load of the global is an acquire. This unit has no load of G at all;
// G is external, and the other unit loads it relaxed, which orders nothing.
// Its write races with main's write to s.f, and only main's record reports
// it. Since only -tsan-ea-trust-first-receiver counts such a publication at
// all, the test runs under it as well.

// RUN: %clang_tsan -O1 %s -DREADER -c -o %t.reader.o
// RUN: %clang_tsan -O1 %s %t.reader.o -o %t -mllvm -tsan-use-escape-analysis-global && %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s %t.reader.o -o %t -mllvm -tsan-use-escape-analysis-global -mllvm -tsan-ea-trust-first-receiver && %deflake %run %t 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stdatomic.h>

struct S {
  int f;
  int pad;
};
extern _Atomic(struct S *) G;
void *reader(void *arg);

#ifdef READER
void *reader(void *arg) {
  struct S *p;
  while (!(p = atomic_load_explicit(&G, memory_order_relaxed)))
    ;
  p->f = 2;
  return 0;
}
#else
_Atomic(struct S *) G;

int main(int argc, char **argv) {
  pthread_t t;
  pthread_create(&t, 0, reader, 0);
  struct S s;
  s.f = 1;
// CHECK: ea_external_acquire_only_slot.c:[[@LINE-1]]{{[: ]}}
  if (argc > 5) // the publication in a later block than the write
    s.pad = 3;
  atomic_store_explicit(&G, &s, memory_order_release);
  pthread_join(t, 0);
  return s.f == 7;
}
#endif
