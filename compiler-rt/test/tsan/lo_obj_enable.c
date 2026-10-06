// The LO-OBJ-G runtime answers no owner test with "held" until a module
// compiled with -tsan-lo-obj-spec has called __tsan_lo_obj_enable (from the
// constructor the pass emits); until then the lock, unlock and free hooks that
// keep the answers' caches true are skipped. This program has no spec and
// calls the entries itself: with the owner's lock held the test says 0 before
// the enable and 1 after; the "held" answer fills the cached owner, and the
// unlock (its hook now run) clears it.
// RUN: %clang_tsan -O1 %s -o %t && %run %t 2>&1 | FileCheck %s
#include "test.h"
#include <stdint.h>

int __tsan_lo_obj_held(void *owner, unsigned long lock_off, int lock_is_ptr);
void __tsan_lo_obj_enable(void);
extern __thread uintptr_t __tsan_lo_obj_cached_owner;

struct Owner {
  pthread_mutex_t mu;
  long x;
};

int main() {
  struct Owner *o = (struct Owner *)malloc(sizeof(*o));
  pthread_mutex_init(&o->mu, 0);
  pthread_mutex_lock(&o->mu);
  int before = __tsan_lo_obj_held(o, 0, 0);
  uintptr_t cached_before = __tsan_lo_obj_cached_owner;
  __tsan_lo_obj_enable();
  int after = __tsan_lo_obj_held(o, 0, 0);
  int cached = __tsan_lo_obj_cached_owner == (uintptr_t)o;
  pthread_mutex_unlock(&o->mu);
  int cleared = __tsan_lo_obj_cached_owner == 0;
  fprintf(stderr, "held before=%d after=%d cached before=%d after=%d cleared=%d\n",
          before, after, cached_before != 0, cached, cleared);
  pthread_mutex_destroy(&o->mu);
  free(o);
  return 0;
}

// CHECK: held before=0 after=1 cached before=0 after=1 cleared=1
