// RUN: %clang_tsan -O1 %s -o %t-plain
// RUN: %deflake %run %t-plain second 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj_private.spec \
// RUN:   -mllvm -tsan-lo-obj-report=%t.report %s -o %t
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// RUN: %run %t clean 2>&1 | FileCheck %s --check-prefix=CLEAN
// RUN: %deflake %run %t stale 2>&1 | FileCheck %s --check-prefix=STALE
// RUN: not %run %t second 2>&1 | FileCheck %s --check-prefix=SECOND
// RUN: %deflake %run %t sharable 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: %deflake %run %t mode2 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: %deflake %run %t reuse 2>&1 | FileCheck %s --check-prefix=REUSE
// RUN: not %run %t reuse-private 2>&1 | FileCheck %s --check-prefix=REUSEPRIV
// RUN: %deflake %run %t fastroot 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: %deflake %run %t listed 2>&1 | FileCheck %s --check-prefix=RACE
// RUN: not %run %t rereport 2>&1 | FileCheck %s --check-prefix=REREPORT
// RUN: %deflake %run %t listed-late 2>&1 | FileCheck %s --check-prefix=LATE \
// RUN:   --implicit-check-not='private object reached'
// RUN: %deflake %run %t midblock 2>&1 | FileCheck %s --check-prefix=RACE \
// RUN:   --implicit-check-not='private object reached'
// RUN: %deflake %run %t rootkeep 2>&1 | FileCheck %s --check-prefix=ROOTKEEP \
// RUN:   --implicit-check-not='private object reached'
// G-EA (private directives): an owner whose mutex pointer is null, while
// g_cfg.separate is set and g_list is null, is private to the thread that
// allocated it, for roots that thread allocated, and those accesses go
// unchecked. The spec's argument is that no second thread reaches such an
// owner's objects; several runs break that on purpose.
//   clean          only the allocating thread touches its page: no report
//   stale          a thread touches a page it allocated whose owner field names
//                  another thread's private owner (reused memory being set up,
//                  as SQLite's page-cache extras): checked, no report; and it
//                  reads a page the main thread allocated whose owner field
//                  names its own private owner, while the main thread writes
//                  it: not private, the race is reported
//   second         another thread touches the owner's page: checked, and the
//                  runtime reports it (with the owner's allocation stack)
//                  instead of the data race, which the owner's unchecked write
//                  has lost; the plain build reports the race
//   sharable       the owner has a mutex (a listed, shared BtShared): the race
//   mode2          the mutex pointer is null but g_cfg.separate is 0 (pcache
//                  mode 2): not private, the race
//   reuse          the second thread caches a private owner, which the main
//                  thread frees; a sharable owner takes its address: the stale
//                  cached answer must not elide, the race
//   reuse-private  the same with a private new owner of the main thread: the
//                  second thread's touch of that owner, at the address its
//                  cached answer names, is reported (the epoch, not the root
//                  block, refuses the cached answer)
//   fastroot       a thread whose cache holds its private owner reads a page
//                  another thread allocated with that owner in its field: the
//                  cached answer is not for that root, the race
//   listed         while g_list is set (a shared BtShared is listed), a page
//                  whose stale owner field names the caller's private owner is
//                  not private: the race
//   rereport       two owners in turn at one address, each touched by a second
//                  thread: two reports
//   listed-late    an answer cached while g_list is null, then a shared owner
//                  is listed: the cached path must not elide, the race
//   midblock       an owner field that names a word 64 bytes into a block of
//                  the caller: not an owner, the race
//   rootkeep       the main thread's answer for (O1, a page in block B1) is
//                  cached; another thread frees the page and allocates one at
//                  its address whose owner field names the main thread's
//                  private O2; the main thread touches O2 itself (a new
//                  answer, root == owner): the cached block B1 must not stay
//                  with O2, so both threads' writes to the new page are
//                  checked, the race
// The barriers are invisible to TSan; pointers change hands under Handoff.
#include "test.h"
#include <string.h>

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

static PPage *P, *Old, *Foreign;
static POwner *OldOwner, *Shared;
static int Reused;
static PPage *Q;
static POwner *O2;
static pthread_mutex_t Handoff = PTHREAD_MUTEX_INITIALIZER;
// The loaded values go here, so that no read is dead.
volatile long Sink;

__attribute__((noinline)) static void page_write(PPage *p) { p->data[3] = 42; }
__attribute__((noinline)) static long page_read(PPage *p) { return p->data[3]; }
__attribute__((noinline)) static long owner_read(POwner *o) { return o->pad; }

static POwner *owner_new(int sharable) {
  POwner *o = (POwner *)calloc(1, sizeof(POwner));
  if (sharable) {
    o->mu = (pthread_mutex_t *)malloc(sizeof(pthread_mutex_t));
    pthread_mutex_init(o->mu, 0);
  }
  return o;
}

static PPage *page_new(POwner *o) {
  PPage *p = (PPage *)calloc(1, sizeof(PPage));
  p->owner = o;
  return p;
}

// An owner at the address \p want, if the allocator gives it back within a
// few tries (the freed block is usually the next one of its size).
static POwner *owner_at(POwner *want, int sharable) {
  POwner *spare[16];
  int n = 0;
  POwner *o = owner_new(sharable);
  while (o != want && n < 16) {
    spare[n++] = o;
    o = owner_new(sharable);
  }
  while (n)
    free(spare[--n]);
  fprintf(stderr, o == want ? "REUSED\n" : "NEW\n");
  return o;
}

static void *Stale(void *x) {
  PPage *q = page_new((POwner *)x);  // another thread's private owner
  page_write(q);
  Sink = page_read(q);
  free(q);
  POwner *mine = owner_new(0);
  pthread_mutex_lock(&Handoff);
  Foreign->owner = mine;
  PPage *f = Foreign;
  pthread_mutex_unlock(&Handoff);
  Sink = page_read(f);  // not private: the root is the main thread's
  barrier_wait(&barrier);
  return 0;
}

static void *Second(void *x) {
  barrier_wait(&barrier);
  Sink = page_read((PPage *)x);
  return 0;
}

static void *Reuse(void *x) {
  POwner *o = owner_new(0);
  PPage *old = page_new(o);
  Sink = page_read(old);  // this thread owns o: cached as private
  pthread_mutex_lock(&Handoff);
  OldOwner = o;
  Old = old;
  pthread_mutex_unlock(&Handoff);
  barrier_wait(&barrier);
  barrier_wait(&barrier);
  pthread_mutex_lock(&Handoff);
  PPage *p = P;
  const int reused = Reused;
  pthread_mutex_unlock(&Handoff);
  barrier_wait(&barrier);
  if (reused)
    Sink = owner_read(o);  // the new owner, at the cached owner's address
  Sink = page_read(p);
  return 0;
}

// A page at \p want (a freed page's address), owned by \p o, if the allocator
// gives the address back within a few tries.
static PPage *page_at(PPage *want, POwner *o) {
  PPage *spare[16];
  int n = 0;
  PPage *p = page_new(o);
  while (p != want && n < 16) {
    spare[n++] = p;
    p = page_new(o);
  }
  while (n)
    free(spare[--n]);
  fprintf(stderr, p == want ? "REUSED\n" : "NEW\n");
  return p;
}

static void *RootKeep(void *x) {
  barrier_wait(&barrier);
  pthread_mutex_lock(&Handoff);
  PPage *p1 = P;
  free(p1);
  Q = page_at(p1, O2);  // this thread's page, the main thread's owner
  pthread_mutex_unlock(&Handoff);
  barrier_wait(&barrier);
  barrier_wait(&barrier);
  page_write(Q);
  barrier_wait(&barrier);
  return 0;
}

static void *FastRootOther(void *x) {
  pthread_mutex_lock(&Handoff);
  POwner *o = OldOwner;
  pthread_mutex_unlock(&Handoff);
  PPage *q = page_new(o);  // this thread's page, the other's owner
  pthread_mutex_lock(&Handoff);
  Foreign = q;
  pthread_mutex_unlock(&Handoff);
  barrier_wait(&barrier);
  page_write(q);
  barrier_wait(&barrier);
  return 0;
}

int main(int argc, char **argv) {
  const char *mode = argv[1];
  barrier_init(&barrier, 2);
  g_cfg.separate = strcmp(mode, "mode2") != 0;
  pthread_t t;
  if (!strcmp(mode, "clean")) {
    P = page_new(owner_new(0));
    page_write(P);
    Sink = page_read(P);
  } else if (!strcmp(mode, "stale")) {
    Foreign = page_new(0);
    pthread_create(&t, 0, Stale, owner_new(0));
    barrier_wait(&barrier);
    page_write(Foreign);
    pthread_join(t, 0);
  } else if (!strcmp(mode, "reuse") || !strcmp(mode, "reuse-private")) {
    pthread_create(&t, 0, Reuse, 0);
    barrier_wait(&barrier);
    pthread_mutex_lock(&Handoff);
    POwner *old = OldOwner;
    free(Old);
    free(old);
    POwner *o = owner_at(old, !strcmp(mode, "reuse"));
    Reused = o == old;
    PPage *np = page_new(o);
    P = np;
    pthread_mutex_unlock(&Handoff);
    barrier_wait(&barrier);
    page_write(np);
    barrier_wait(&barrier);
    pthread_join(t, 0);
  } else if (!strcmp(mode, "fastroot")) {
    POwner *o = owner_new(0);
    PPage *mine = page_new(o);
    Sink = page_read(mine);  // primes this thread's cache with o
    pthread_mutex_lock(&Handoff);
    OldOwner = o;
    pthread_mutex_unlock(&Handoff);
    pthread_create(&t, 0, FastRootOther, 0);
    barrier_wait(&barrier);
    pthread_mutex_lock(&Handoff);
    PPage *q = Foreign;
    pthread_mutex_unlock(&Handoff);
    Sink = page_read(mine);
    barrier_wait(&barrier);
    Sink = page_read(q);  // the other thread's root: not this cache's
    pthread_join(t, 0);
  } else if (!strcmp(mode, "listed")) {
    Shared = owner_new(1);
    g_list = Shared;  // a shared owner is listed
    POwner *mine = owner_new(0);
    PPage *r = page_new(mine);  // for Shared, its owner field still stale
    Sink = page_read(r);
    pthread_create(&t, 0, Second, r);
    page_write(r);
    barrier_wait(&barrier);
    pthread_join(t, 0);
  } else if (!strcmp(mode, "listed-late")) {
    POwner *mine = owner_new(0);
    PPage *r = page_new(mine);
    // Before the priming: setting its mutex is a store to a lock field,
    // which clears this thread's cached answers.
    Shared = owner_new(1);
    pthread_create(&t, 0, Second, r);
    // Nothing is freed and no lock field is written from here to the write,
    // so neither the epoch nor a cleared cache can refuse the cached answer
    // in the list test's place.
    Sink = page_read(r);  // private, and cached with r's block
    g_list = Shared;  // now a shared owner is listed
    page_write(r);
    barrier_wait(&barrier);
    pthread_join(t, 0);
  } else if (!strcmp(mode, "midblock")) {
    char *big = (char *)calloc(1, 512);
    P = page_new((POwner *)(big + 64));
    pthread_create(&t, 0, Second, P);
    page_write(P);
    barrier_wait(&barrier);
    pthread_join(t, 0);
  } else if (!strcmp(mode, "rootkeep")) {
    PPage *p1 = page_new(owner_new(0));
    POwner *o2 = owner_new(0);
    Sink = page_read(p1);  // private, cached with p1's block
    pthread_mutex_lock(&Handoff);
    P = p1;
    O2 = o2;
    pthread_mutex_unlock(&Handoff);
    pthread_create(&t, 0, RootKeep, 0);
    barrier_wait(&barrier);
    barrier_wait(&barrier);
    pthread_mutex_lock(&Handoff);
    PPage *q = Q;
    pthread_mutex_unlock(&Handoff);
    Sink = owner_read(o2);  // root == owner: a new answer for O2
    barrier_wait(&barrier);
    page_write(q);
    barrier_wait(&barrier);
    pthread_join(t, 0);
  } else if (!strcmp(mode, "rereport")) {
    POwner *o1 = owner_new(0);
    PPage *p1 = page_new(o1);
    page_write(p1);
    pthread_create(&t, 0, Second, p1);
    barrier_wait(&barrier);
    pthread_join(t, 0);
    free(p1);
    free(o1);
    POwner *o2 = owner_at(o1, 0);
    PPage *p2 = page_new(o2);
    page_write(p2);
    pthread_create(&t, 0, Second, p2);
    barrier_wait(&barrier);
    pthread_join(t, 0);
  } else {
    P = page_new(owner_new(!strcmp(mode, "sharable")));
    pthread_create(&t, 0, Second, P);
    page_write(P);
    barrier_wait(&barrier);
    pthread_join(t, 0);
  }
  fprintf(stderr, "DONE\n");
  return 0;
}

// GUARDED: page_write{{.*}}write{{.*}}PPage
// GUARDED: page_read{{.*}}read{{.*}}PPage
// GUARDED: owner_read{{.*}}read{{.*}}POwner

// CLEAN-NOT: WARNING: ThreadSanitizer
// CLEAN: DONE

// STALE-NOT: private object reached
// STALE: WARNING: ThreadSanitizer: data race
// STALE-NOT: private object reached
// STALE: DONE

// SECOND: WARNING: ThreadSanitizer: private object reached by a second thread (G-EA)
// SECOND: page_read
// SECOND: Location is heap block
// SECOND: allocated by main thread
// SECOND: owner_new
// SECOND-NOT: WARNING: ThreadSanitizer: data race
// SECOND: DONE

// RACE: WARNING: ThreadSanitizer: data race
// RACE: DONE

// ROOTKEEP: REUSED
// ROOTKEEP: WARNING: ThreadSanitizer: data race
// ROOTKEEP: page_write
// ROOTKEEP: DONE

// Both threads also race on Sink, so the page's race is checked by its frame.
// LATE: WARNING: ThreadSanitizer: data race
// LATE: page_write
// LATE: DONE

// REUSE: REUSED
// REUSE: WARNING: ThreadSanitizer: data race
// REUSE: DONE

// REUSEPRIV: REUSED
// REUSEPRIV: WARNING: ThreadSanitizer: private object reached by a second thread (G-EA)
// REUSEPRIV: owner_read
// REUSEPRIV: DONE

// REREPORT: WARNING: ThreadSanitizer: private object reached by a second thread (G-EA)
// REREPORT: REUSED
// REREPORT: WARNING: ThreadSanitizer: private object reached by a second thread (G-EA)
// REREPORT: DONE
