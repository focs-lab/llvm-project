// RUN: %clang_tsan -O1 %s -o %t && %run %t 2>&1 | FileCheck %s
// With LO-OBJ-G (-tsan-lo-obj-spec) the locked accesses are guarded, and the
// program still reports nothing.
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec -mllvm -tsan-lo-obj-report=%t.report %s -o %t-lo \
// RUN:   && %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// LO-OBJ, publication (P3 of lo-obj-design.md): the opener initialises the owner's pages without the owner's lock,
// then publishes the owner through a global list under a static mutex (sqlite3SharedCacheList under
// SQLITE_MUTEX_STATIC_MAIN); afterwards every access holds the owner's lock. The unlocked initialising writes
// happen-before every other thread's access, so no race exists. Stock TSan must report nothing.
#include "lo_obj.h"

static pthread_mutex_t list_mu = PTHREAD_MUTEX_INITIALIZER;
static Owner *shared_list;

static void *Opener2(void *x) {
  Owner *o = 0;
  while (!o) {
    pthread_mutex_lock(&list_mu);
    o = shared_list;
    pthread_mutex_unlock(&list_mu);
  }
  page_write(o->pages[2], 7);
  return 0;
}

int main() {
  pthread_t t;
  pthread_create(&t, 0, Opener2, 0);
  Owner *o = owner_new();
  o->pages[2]->data[3] = 1;  // before publication, unlocked
  pthread_mutex_lock(&list_mu);
  shared_list = o;           // publication
  pthread_mutex_unlock(&list_mu);
  long v = page_read(o->pages[2]);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v + page_read(o->pages[2]));
  return 0;
}

// CHECK-NOT: WARNING: ThreadSanitizer
// CHECK: DONE

// GUARDED-DAG: page_store	write	Page
// GUARDED-DAG: page_load	read	Page
