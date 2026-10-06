// -tsan-memintrin-one-side: a memcpy from a source no other thread can access
// (a constant global, or a local whose address is never captured) calls
// __tsan_memcpy_nosrc, which checks only the destination. The destination's
// race must still be reported (modes const and local), and a mutable shared
// source must keep its read check, so its race is reported too (mode shared,
// the control that the one-sided call is not taken for it). Mode selfref is
// why escape analysis's verdict is not used: a local that holds its own
// address is published by the copy itself, a racy reader of the destination
// then writes the local, and that race is reported against the copy's read
// record -- so the copy must stay two-sided (its address is captured). Mode
// linkerset (audit A18, CE-A) copies a mutable global through a const view of
// its linker set (extern const ... __start_mi_set[]): the source's underlying
// object is only a constant declaration, the entry is written by the other
// thread, and the race must be reported. Modes direct_stock and direct_nosrc
// call the entries themselves on a shared source the other thread writes: the
// stock entry reports the race, the _nosrc entry must not (it skips the
// source; audit A18, T2), and so do direct_move_stock and direct_move_nosrc
// for the memmove pair (A18b, T6). The IR
// lines pin which entry each copy calls. The other thread's accesses happen
// before or after the copy in real time and are unordered with it (test.h's
// barrier is invisible to the race detector).

// RUN: %clang_tsan -O1 -mllvm -tsan-memintrin-one-side %s -o %t
// RUN: %deflake %run %t const | FileCheck %s --check-prefixes=DST
// RUN: %deflake %run %t local | FileCheck %s --check-prefixes=DST
// RUN: %deflake %run %t shared | FileCheck %s --check-prefixes=SRC
// RUN: %deflake %run %t selfref | FileCheck %s --check-prefixes=SELF
// RUN: %deflake %run %t linkerset | FileCheck %s --check-prefixes=LINK
// RUN: %deflake %run %t direct_stock | FileCheck %s --check-prefixes=STOCK
// RUN: %run %t direct_nosrc 2>&1 | FileCheck %s --check-prefixes=NOSRC --implicit-check-not='WARNING: ThreadSanitizer'
// RUN: %deflake %run %t direct_move_stock | FileCheck %s --check-prefixes=STOCK
// RUN: %run %t direct_move_nosrc 2>&1 | FileCheck %s --check-prefixes=NOSRC --implicit-check-not='WARNING: ThreadSanitizer'
// RUN: %clang_tsan -O1 -mllvm -tsan-memintrin-one-side %s -S -emit-llvm -o - | FileCheck %s --check-prefix=IR

#include "test.h"
#include <string.h>

static const char csrc[256] = "a constant source";
char shared_src[256];
char shared_dst[256];
volatile size_t n = 256;
volatile char sink;

// IR-LABEL: define {{.*}}@copy_const(
// IR: @__tsan_memcpy_nosrc(
__attribute__((noinline)) void copy_const(void) { memcpy(shared_dst, csrc, n); }

// IR-LABEL: define {{.*}}@copy_local(
// IR: @__tsan_memcpy_nosrc(
__attribute__((noinline)) void copy_local(void) {
  char loc[256];
  for (int i = 0; i < 256; i++)
    loc[i] = (char)i;
  memcpy(shared_dst, loc, n);
}

// IR-LABEL: define {{.*}}@copy_shared(
// IR-NOT: @__tsan_memcpy_nosrc(
// IR: @__tsan_memcpy(
__attribute__((noinline)) void copy_shared(void) {
  char tmp[256];
  memcpy(tmp, shared_src, n);
  sink = tmp[n - 1];
}

// IR-LABEL: define {{.*}}@copy_selfref(
// IR-NOT: @__tsan_memcpy_nosrc(
// IR: @__tsan_memcpy(
struct node {
  struct node *self;
  char pad[56];
};
volatile size_t node_size = sizeof(struct node);

__attribute__((noinline)) void copy_selfref(void) {
  struct node s;
  s.self = &s;
  // pad is left unwritten: the copy's read must be the only record main leaves
  // on the granule the reader writes, or another record would catch the race
  // and the mode would not tell the two rules apart.
  memcpy(shared_dst, &s, node_size);
  barrier_wait(&barrier); // the copy is done; the reader may look
  barrier_wait(&barrier); // the reader has written s; s may die now
}

// IR-LABEL: define {{.*}}@copy_linkerset(
// IR-NOT: @__tsan_memcpy_nosrc(
// IR: @__tsan_memcpy(
struct entry {
  long hits;
  char pad[56];
};
struct entry e1 __attribute__((section("mi_set"), used));
extern const struct entry __start_mi_set[];
volatile size_t entry_size = sizeof(struct entry);

__attribute__((noinline)) void copy_linkerset(void) {
  memcpy(shared_dst, &__start_mi_set[0], entry_size);
}

void *__tsan_memcpy(void *dst, const void *src, unsigned long size);
void *__tsan_memcpy_nosrc(void *dst, const void *src, unsigned long size);
void *__tsan_memmove(void *dst, const void *src, unsigned long size);
void *__tsan_memmove_nosrc(void *dst, const void *src, unsigned long size);

// which: 0 __tsan_memcpy, 1 __tsan_memcpy_nosrc, 2 __tsan_memmove,
// 3 __tsan_memmove_nosrc.
__attribute__((noinline)) void copy_direct(int which) {
  char priv[256];
  if (which == 0)
    __tsan_memcpy(priv, shared_src, n);
  else if (which == 1)
    __tsan_memcpy_nosrc(priv, shared_src, n);
  else if (which == 2)
    __tsan_memmove(priv, shared_src, n);
  else
    __tsan_memmove_nosrc(priv, shared_src, n);
  sink = priv[n - 1];
}

static const char *mode;

void *writer(void *arg) {
  if (!strcmp(mode, "selfref")) {
    barrier_wait(&barrier);
    struct node *p = ((struct node *)shared_dst)->self; // a racy read
    p->pad[0] = 1; // writes main's local, unordered with the copy's read
    barrier_wait(&barrier);
    return 0;
  }
  if (!strcmp(mode, "shared") || !strncmp(mode, "direct", 6))
    memset(shared_src, 1, sizeof(shared_src));
  else if (!strcmp(mode, "linkerset"))
    e1.hits = 1;
  else
    memset(shared_dst, 1, sizeof(shared_dst));
  barrier_wait(&barrier);
  return 0;
}

int main(int argc, char **argv) {
  mode = argc > 1 ? argv[1] : "const";
  barrier_init(&barrier, 2);
  pthread_t t;
  pthread_create(&t, 0, writer, 0);
  if (!strcmp(mode, "selfref")) {
    copy_selfref();
    pthread_join(t, 0);
    fprintf(stderr, "DONE\n");
    return 0;
  }
  barrier_wait(&barrier);
  if (!strcmp(mode, "const"))
    copy_const();
  else if (!strcmp(mode, "local"))
    copy_local();
  else if (!strcmp(mode, "linkerset"))
    copy_linkerset();
  else if (!strcmp(mode, "direct_stock"))
    copy_direct(0);
  else if (!strcmp(mode, "direct_nosrc"))
    copy_direct(1);
  else if (!strcmp(mode, "direct_move_stock"))
    copy_direct(2);
  else if (!strcmp(mode, "direct_move_nosrc"))
    copy_direct(3);
  else
    copy_shared();
  pthread_join(t, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// DST: WARNING: ThreadSanitizer: data race
// DST: Location is global 'shared_dst'
// DST: DONE

// SRC: WARNING: ThreadSanitizer: data race
// SRC: Location is global 'shared_src'
// SRC: DONE

// The reader's racy load of the pointer is reported too (on shared_dst); the
// race that matters is the write into main's local.
// SELF: Location is stack of main thread
// SELF: DONE

// LINK: WARNING: ThreadSanitizer: data race
// LINK: Location is global '{{e1|__start_mi_set}}'
// LINK: DONE

// STOCK: WARNING: ThreadSanitizer: data race
// STOCK: Location is global 'shared_src'
// STOCK: DONE

// NOSRC: DONE
