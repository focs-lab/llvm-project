// SQLite's shape for LO-OBJ (lock ownership relative to an object; lo-obj-design.md): an owner (BtShared) holds a
// mutex and the pages it owns; each page points back to its owner (MemPage.pBt). Accesses go through the owner's
// lock (sqlite3BtreeEnter/Leave). Every function is noinline so that the accesses stay where the tests put them.
#include "test.h"

typedef struct Owner Owner;
typedef struct Page {
  Owner *owner;
  long data[8];
} Page;
struct Owner {
  pthread_mutex_t mu;
  Page *pages[4];
};

__attribute__((noinline)) static void enter(Owner *o) { pthread_mutex_lock(&o->mu); }
__attribute__((noinline)) static void leave(Owner *o) { pthread_mutex_unlock(&o->mu); }

__attribute__((noinline)) static Owner *owner_new(void) {
  Owner *o = (Owner *)calloc(1, sizeof(Owner));
  pthread_mutex_init(&o->mu, 0);
  for (int i = 0; i < 4; i++) {
    o->pages[i] = (Page *)calloc(1, sizeof(Page));
    o->pages[i]->owner = o;
  }
  return o;
}

// The locked accessors: the page's own owner's lock is taken, and the access
// runs in a function called with it held, as SQLite's btree code runs under
// sqlite3BtreeEnter (a function entered holding no mutex runs LO-OBJ-G's
// plain copy, which tests nothing).
__attribute__((noinline)) static void page_store(Page *p, long v) {
  p->data[3] = v;
}
__attribute__((noinline)) static long page_load(Page *p) { return p->data[3]; }
__attribute__((noinline)) static void page_write(Page *p, long v) {
  enter(p->owner);
  page_store(p, v);
  leave(p->owner);
}
__attribute__((noinline)) static long page_read(Page *p) {
  enter(p->owner);
  long v = page_load(p);
  leave(p->owner);
  return v;
}
