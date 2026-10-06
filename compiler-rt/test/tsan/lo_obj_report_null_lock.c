// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-report=%t.report -mllvm -tsan-lo-obj-spec=%S/lo_obj_ptr.spec %s \
// RUN:   -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// LO-OBJ-G must keep this race (audit A24, finding 10b): the owner's mutex
// pointer is NULL (a private SQLite BtShared). Each side holds some unrelated
// mutex, taken before the accessor is called so that the accessor runs its
// guarded copy (audit A25, finding 2); the test reaches the runtime, which
// must answer "not held".
#include "test.h"

typedef struct POwner {
  long pad;
  pthread_mutex_t *mu;
} POwner;
typedef struct PPage {
  POwner *owner;
  long data[8];
} PPage;

static PPage *P;
static pthread_mutex_t m1 = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t m2 = PTHREAD_MUTEX_INITIALIZER;

__attribute__((noinline)) static void page_write(PPage *p) {
  p->data[3] = 42;
}

__attribute__((noinline)) static long page_read(PPage *p) {
  return p->data[3];
}

static void *Writer(void *x) {
  barrier_wait(&barrier);
  pthread_mutex_lock(&m1);
  page_write(P);
  pthread_mutex_unlock(&m1);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  POwner *o = (POwner *)calloc(1, sizeof(POwner));  // o->mu == NULL
  P = (PPage *)calloc(1, sizeof(PPage));
  P->owner = o;
  pthread_t t;
  pthread_create(&t, 0, Writer, 0);
  pthread_mutex_lock(&m2);
  long v = page_read(P);
  pthread_mutex_unlock(&m2);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v);
  return 0;
}


// Its accesses are planned for a test (audit A25b, finding 4):
// GUARDED-DAG: page_write	write	PPage
// GUARDED-DAG: page_read	read	PPage
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK-DAG: page_write
// CHECK-DAG: page_read
// CHECK: DONE
