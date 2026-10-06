// RUN: %clang_tsan -O1 %s -o %t-plain && %deflake %run %t-plain 2>&1 | FileCheck %s
// The latch in G-EA's private mode (audit A39c, C4): the main thread's write
// to its private owner's page is skipped and its answer cached; then the
// latched function runs. The latch bumps the private epoch, so the cached
// answer is refused and every later test answers "not private": the write
// after it is checked, and its race with a second thread is a data race.
// RUN: cat %S/lo_obj_private.spec > %t.spec && echo 'latch serialize_like' >> %t.spec
// RUN: %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%t.spec %s -o %t-latch
// RUN: %deflake %run %t-latch 2>&1 | FileCheck %s --implicit-check-not='private object reached'
// Without the latch line the cached answer skips the write, and the second
// thread's read is reported as reaching a private object (lo_obj_private.c's
// "second"): the control.
// RUN: %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj_private.spec %s -o %t-nolatch
// RUN: not %run %t-nolatch 2>&1 | FileCheck %s --check-prefix=PRIVATE
#include "test.h"

typedef struct POwner {
  long pad;
  pthread_mutex_t *mu;
} POwner;
typedef struct PPage {
  POwner *owner;
  long data[8];
} PPage;
struct cfg {
  int pad;
  int separate;
} g_cfg;
POwner *g_list;
volatile long Sink;

__attribute__((noinline)) static void page_write(PPage *p) { p->data[3] = 42; }
__attribute__((noinline)) static long page_read(PPage *p) { return p->data[3]; }
__attribute__((noinline)) static void serialize_like(void) { Sink = 0; }

static void *Second(void *x) {
  barrier_wait(&barrier);
  Sink = page_read((PPage *)x);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  g_cfg.separate = 1;
  POwner *o = (POwner *)calloc(1, sizeof(POwner)); // no mutex: private
  PPage *p = (PPage *)calloc(1, sizeof(PPage));
  p->owner = o;
  page_write(p); // private: skipped, the answer cached
  serialize_like();
  pthread_t t;
  pthread_create(&t, 0, Second, p);
  page_write(p); // after the latch: checked
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: page_read
// CHECK: page_write
// CHECK: DONE

// PRIVATE: WARNING: ThreadSanitizer: private object reached by a second thread (G-EA)
// PRIVATE-NOT: WARNING: ThreadSanitizer: data race
// PRIVATE: DONE
