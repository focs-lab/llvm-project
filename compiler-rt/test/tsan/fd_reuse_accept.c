// The kernel's descriptor-number reuse orders a free of number n before the
// call that returns n next (P-X86-FD); the runtime models it with a release on
// n's sync object at every free it sees and an acquire at every new number.
// The previous owner P writes x and frees its connection n; the main thread's
// next accept returns n (the lowest free number: the second client socket is
// created before the connection, so n is also the highest) and reads x.
// Nothing else orders the two (the barrier is invisible to TSan, and
// connect/accept order only the connecting thread before the accepting one,
// both the main thread here), so stock TSan reports the race and the model
// does not. Frees and creators:
//   default close and accept; ACCEPT4 accept4; RANGE glibc's close_range
//   (flags 0); CLOSEFROM closefrom(n).
// Twins where the race is reported:
//   in KEEP P keeps n open, accept returns another number (the edge is per
//   number); in CLOEXEC P calls close_range with CLOSE_RANGE_CLOEXEC, which
//   frees nothing, then the main thread closes n itself and accept returns n:
//   only M's own release is on n; in UNSHARE P's close_range with
//   CLOSE_RANGE_UNSHARE frees n only in P's private copy of the table, M again
//   closes n in the shared table and accept returns it: P's release must not be
//   on n (it was, before A64b M1), and the split is reported, turning the model
//   off.
// Unseen frees: SYSCLOSE frees n with syscall(SYS_close), IGNSYNC with close
// inside AnnotateIgnoreSync (the release is ignored). The reuse is reported as
// a WARNING (exit code 66), counted, EVCONF's latch is set and the quiet mode
// latches off; the edge is missing and the race is reported. NORACE is SYSCLOSE
// without the write of x: the unseen free alone gives exit code 66. Every build
// prints EVCONF's latch (the test defines it, as an EVCONF build does).
// The model is on only in a program that defines the latch, that is one with
// EVCONF elisions; the NOLATCH builds do not, and keep stock's descriptor model
// exactly: the reuse is not ordered and the race is reported, and an unseen
// free is not reported.
// RUN: %clang_tsan -O1 %s -o %t && %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t.a4 -DACCEPT4 && %run %t.a4 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t.range -DRANGE && %run %t.range 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t.from -DCLOSEFROM && %run %t.from 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t.keep -DKEEP && %deflake %run %t.keep 2>&1 | FileCheck %s --check-prefix=KEEP
// RUN: %clang_tsan -O1 %s -o %t.cloexec -DCLOEXEC && %deflake %run %t.cloexec 2>&1 | FileCheck %s --check-prefix=MCLOSE
// RUN: %clang_tsan -O1 %s -o %t.unshare -DUNSHARE && %deflake %run %t.unshare 2>&1 | FileCheck %s --check-prefix=UNSH
// RUN: %clang_tsan -O1 %s -o %t.norace -DSYSCLOSE -DNORACE && not %run %t.norace 2>&1 | FileCheck %s --check-prefix=NORACE
// RUN: %clang_tsan -O1 %s -o %t.sys -DSYSCLOSE -mllvm -tsan-phase-quiet-words \
// RUN:   -mllvm -tsan-phase-guard-spec=%S/phase_guard_skip_word.spec
// RUN: %env_tsan_opts=phase_guard=1:phase_guard_stats=1 %deflake %run %t.sys 2>&1 | FileCheck %s --check-prefix=SYS
// RUN: %clang_tsan -O1 %s -o %t.ign -DIGNSYNC && %deflake %run %t.ign 2>&1 | FileCheck %s --check-prefix=IGN
// RUN: %clang_tsan -O1 %s -o %t.nolatch -DNOLATCH && %deflake %run %t.nolatch 2>&1 | FileCheck %s --check-prefix=NOLATCH
// RUN: %clang_tsan -O1 %s -o %t.nolatch.range -DNOLATCH -DRANGE && %deflake %run %t.nolatch.range 2>&1 | FileCheck %s --check-prefix=NOLATCH
// RUN: %clang_tsan -O1 %s -o %t.nolatch.sys -DNOLATCH -DSYSCLOSE && %deflake %run %t.nolatch.sys 2>&1 | FileCheck %s --check-prefix=NOLATCH
#include "test.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/syscall.h>

int close_range(unsigned first, unsigned last, int flags);
int accept4(int fd, struct sockaddr *addr, socklen_t *len, int flags);
void closefrom(int lowfd);
void AnnotateIgnoreSyncBegin(const char *f, int l);
void AnnotateIgnoreSyncEnd(const char *f, int l);
#ifdef NOLATCH
extern int __tsan_evconf_latch __attribute__((weak));
#  define LATCH (&__tsan_evconf_latch ? __tsan_evconf_latch : -1)
#else
int __tsan_evconf_latch;
#  define LATCH __atomic_load_n(&__tsan_evconf_latch, __ATOMIC_SEQ_CST)
#endif

long x;
int conn;

static void *owner(void *arg) {
  barrier_wait(&barrier); // the main thread created its sockets
#ifndef NORACE
  *(volatile long *)&x = 1;
#endif
#if defined(RANGE)
  close_range(conn, conn, 0); // glibc's, which the runtime intercepts
#elif defined(CLOSEFROM)
  closefrom(conn);
#elif defined(CLOEXEC)
  close_range(conn, conn, 4 /* CLOSE_RANGE_CLOEXEC */);
#elif defined(UNSHARE)
  close_range(conn, conn, 2 /* CLOSE_RANGE_UNSHARE */);
#elif defined(SYSCLOSE)
  syscall(SYS_close, conn);
#elif defined(IGNSYNC)
  AnnotateIgnoreSyncBegin(__FILE__, __LINE__);
  close(conn);
  AnnotateIgnoreSyncEnd(__FILE__, __LINE__);
#elif !defined(KEEP)
  close(conn);
#endif
  barrier_wait(&barrier);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  int ls = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in a = {0};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t len = sizeof(a);
  if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof(a)) ||
      listen(ls, 4) || getsockname(ls, (struct sockaddr *)&a, &len))
    return 1;
  int c1 = socket(AF_INET, SOCK_STREAM, 0);
  int c2 = socket(AF_INET, SOCK_STREAM, 0); // before the connection: not n
  if (connect(c1, (struct sockaddr *)&a, sizeof(a)))
    return 1;
  conn = accept(ls, 0, 0);
  int n = conn;
  pthread_t t;
  pthread_create(&t, 0, owner, 0);
  barrier_wait(&barrier);
  barrier_wait(&barrier); // P wrote x (and freed n)
#if defined(CLOEXEC) || defined(UNSHARE)
  close(n); // in the shared table: M's own release
#endif
  if (connect(c2, (struct sockaddr *)&a, sizeof(a)))
    return 1;
#ifdef ACCEPT4
  int m = accept4(ls, 0, 0, 0);
#else
  int m = accept(ls, 0, 0);
#endif
  long v = *(volatile long *)&x;
  fprintf(stderr, "same=%d v=%ld latch=%d\n", m == n, v, LATCH);
  pthread_join(t, 0);
  return 0;
}

// CHECK-NOT: WARNING: ThreadSanitizer
// CHECK: same=1 v=1 latch=0
// CHECK: ThreadSanitizer: descriptor reuse model on: 0 number(s) reused

// MCLOSE: WARNING: ThreadSanitizer: data race
// MCLOSE: same=1 v=1 latch=0

// UNSH: WARNING: ThreadSanitizer: descriptor tables split
// UNSH: close_range with CLOSE_RANGE_UNSHARE
// UNSH: WARNING: ThreadSanitizer: data race
// UNSH: same=1 v=1 latch=1
// UNSH: ThreadSanitizer: descriptor reuse model split: 0 number(s) reused

// NORACE: WARNING: ThreadSanitizer: descriptor reused after an unseen free
// NORACE-NOT: data race
// NORACE: same=1 v=0 latch=1
// NORACE: ThreadSanitizer: descriptor reuse model on: 1 number(s) reused

// KEEP: WARNING: ThreadSanitizer: data race
// KEEP: same=0 v=1 latch=0

// SYS: WARNING: ThreadSanitizer: descriptor reused after an unseen free
// SYS: Descriptor {{[0-9]+}} was returned again after a free the runtime did not see{{.*}}EVCONF's latch is set{{.*}}The phase guard is off
// SYS: WARNING: ThreadSanitizer: data race
// SYS: same=1 v=1 latch=1
// SYS: ThreadSanitizer: phase guard: {{.*}}latch=off {{.*}}latch-cause=fd-unseen-free {{.*}}fd-unseen-free=1
// SYS: ThreadSanitizer: descriptor reuse model on: 1 number(s) reused after a free the runtime did not see

// NOLATCH-NOT: descriptor reused
// NOLATCH: WARNING: ThreadSanitizer: data race
// NOLATCH-NOT: descriptor reused
// NOLATCH: same=1 v=1 latch=-1
// NOLATCH-NOT: descriptor reuse

// IGN: WARNING: ThreadSanitizer: descriptor reused after an unseen free
// IGN: WARNING: ThreadSanitizer: data race
// IGN: same=1 v=1 latch=1
