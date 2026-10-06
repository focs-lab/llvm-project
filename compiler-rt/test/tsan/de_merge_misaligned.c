// A merged group is aligned as the IR says. A struct pointer cast from a byte
// buffer (undefined in C, common in practice) can put the group across two
// granules; the merged check must then check both, as the separate checks it
// replaces do (audit A38, F7). Here p = raw + 4: p->a lies in the first
// granule, p->b in the second. t3 writes p->b; t1 then writes (w) or reads
// (r) both fields through one merged check, which must report against t3.
//
// RUN: %clang_tsan_stock -O1 %s -o %t.stock
// RUN: %clang_tsan_stock -O1 %s -o %t.de -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-merge
// RUN: not %run %t.stock w 2>&1 | FileCheck %s
// RUN: not %run %t.de w 2>&1 | FileCheck %s
// RUN: not %run %t.stock r 2>&1 | FileCheck %s
// RUN: not %run %t.de r 2>&1 | FileCheck %s
// The groups are merged.
// RUN: %clang_tsan_stock -O1 %s -S -emit-llvm -o - -mllvm -tsan-use-dominance-analysis-dom -mllvm -tsan-de-merge | FileCheck %s --check-prefix=IR

#include "test.h"

struct W {
  int a, b;
} __attribute__((aligned(8)));
static char raw[32] __attribute__((aligned(8)));
static volatile int sink;
static char mode;
static invisible_barrier_t b31;

// IR-LABEL: define {{.*}}@put(
// IR:         call void @__tsan_write8_merged(ptr %p)
// IR-LABEL: define {{.*}}@get(
// IR:         call void @__tsan_read8_merged(ptr %p)
__attribute__((noinline)) void put(struct W *p) {
  p->a = 1;
  p->b = 2;
}

__attribute__((noinline)) int get(struct W *p) { return p->a + p->b; }

static void *t3_first(void *arg) {
  *(int *)(raw + 8) = 3; // p->b
  barrier_wait(&b31);
  return NULL;
}

static void *t1_merged(void *arg) {
  barrier_wait(&b31);
  struct W *p = (struct W *)(raw + 4);
  if (mode == 'w')
    put(p);
  else
    sink = get(p);
  return NULL;
}

int main(int argc, char **argv) {
  mode = argv[1][0];
  barrier_init(&b31, 2);
  pthread_t a, b;
  pthread_create(&a, NULL, t3_first, NULL);
  pthread_create(&b, NULL, t1_merged, NULL);
  pthread_join(a, NULL);
  pthread_join(b, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK:      WARNING: ThreadSanitizer: data race
// CHECK:        #0 {{put|get}}
// CHECK:      Previous write of size 4
// CHECK-NEXT:   #0 t3_first
// CHECK-NOT:  WARNING: ThreadSanitizer
// CHECK:      DONE
// CHECK:      ThreadSanitizer: reported 1 warnings
