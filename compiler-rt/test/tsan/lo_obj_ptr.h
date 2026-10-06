// SQLite's lock-pointer shape for LO-OBJ-G (lo_obj_ptr.spec): an owner holds a
// POINTER to its mutex (BtShared.mutex), and each page points back to its
// owner (MemPage.pBt). Every function is noinline so that the accesses stay
// where the tests put them.
#include "test.h"

typedef struct POwner {
  long pad;
  pthread_mutex_t *mu;
} POwner;
typedef struct PPage {
  POwner *owner;
  long data[8];
} PPage;

__attribute__((noinline)) static void penter(POwner *o) {
  pthread_mutex_lock(o->mu);
}
__attribute__((noinline)) static void pleave(POwner *o) {
  pthread_mutex_unlock(o->mu);
}
__attribute__((noinline)) static POwner *powner_new(void) {
  POwner *o = (POwner *)calloc(1, sizeof(POwner));
  o->mu = (pthread_mutex_t *)calloc(1, sizeof(pthread_mutex_t));
  pthread_mutex_init(o->mu, 0);
  return o;
}
__attribute__((noinline)) static PPage *ppage_new(POwner *o) {
  PPage *p = (PPage *)calloc(1, sizeof(PPage));
  p->owner = o;
  return p;
}
