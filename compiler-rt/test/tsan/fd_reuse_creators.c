// The descriptor-reuse edge for every creator the runtime intercepts besides
// accept (fd_reuse_accept.c): P writes x and closes its descriptor n; the main
// thread then gets n back from the creator under test and reads x. The only
// order between the two is the kernel's reuse of n, which the runtime models,
// so nothing is reported. In the KEEP build P keeps n open, the creator returns
// another number, and the race is reported.
// In the FIRST build the number comes back from syscall(SYS_openat), which the
// runtime does not intercept: no edge (as in stock; a late one at the first use
// would also order a use after close, A64 H1), and the race is reported. In the
// UNSEEN build P frees n with syscall(SYS_close) and dup returns it: the unseen
// free is reported and the race with it.
// RUN: %clang_tsan -O1 %s -DC=0 -o %t.0 && %run %t.0 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=1 -o %t.1 && %run %t.1 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=2 -o %t.2 && %run %t.2 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=3 -o %t.3 && %run %t.3 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=4 -o %t.4 && %run %t.4 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=5 -o %t.5 && %run %t.5 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=6 -o %t.6 && %run %t.6 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=8 -o %t.8 && %run %t.8 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=9 -o %t.9 && %run %t.9 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=10 -o %t.10 && %run %t.10 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=11 -o %t.11 && %run %t.11 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=12 -o %t.12 && %run %t.12 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=13 -o %t.13 && %run %t.13 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -DC=0 -DKEEP -o %t.keep && %deflake %run %t.keep 2>&1 | FileCheck %s --check-prefix=KEEP
// RUN: %clang_tsan -O1 %s -DC=7 -o %t.first && %deflake %run %t.first 2>&1 | FileCheck %s --check-prefix=FIRST
// RUN: %clang_tsan -O1 %s -DC=4 -DUNSEEN -o %t.unseen && %deflake %run %t.unseen 2>&1 | FileCheck %s --check-prefix=UNSEEN
#include "test.h"
#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>

int memfd_create(const char *name, unsigned flags);
int __open_2(const char *name, int oflag);
int __openat_2(int dirfd, const char *name, int oflag);
int openat64(int dirfd, const char *name, int oflag, ...);
int __open64_2(const char *name, int oflag);
int __openat64_2(int dirfd, const char *name, int oflag);
int fcntl64(int fd, int cmd, ...);

int __tsan_evconf_latch; // the model is on only in a program with EVCONF

long x;
int n;

static void *owner(void *arg) {
  barrier_wait(&barrier);
  *(volatile long *)&x = 1;
#if defined(UNSEEN)
  syscall(SYS_close, n);
#elif !defined(KEEP)
  close(n);
#endif
  barrier_wait(&barrier);
  return 0;
}

static int create(void) {
  switch (C) {
  case 0: return openat(AT_FDCWD, "/dev/null", O_RDONLY);
  case 1: return __open_2("/dev/null", O_RDONLY);
  case 2: return __openat_2(AT_FDCWD, "/dev/null", O_RDONLY);
  case 3: return fcntl(0, F_DUPFD_CLOEXEC, 0);
  case 4: return dup(0);
  case 5: return memfd_create("fd_reuse", 0);
  case 6: return timerfd_create(CLOCK_MONOTONIC, 0);
  case 7: {
    int fd = syscall(SYS_openat, AT_FDCWD, "/dev/null", O_RDONLY);
    char c;
    (void)read(fd, &c, 1); // the first intercepted use
    return fd;
  }
  case 8: return fcntl(0, F_DUPFD, 0);
  case 9: return openat64(AT_FDCWD, "/dev/null", O_RDONLY);
  case 10: return __open64_2("/dev/null", O_RDONLY);
  case 11: return __openat64_2(AT_FDCWD, "/dev/null", O_RDONLY);
  case 12: return fcntl64(0, F_DUPFD, 0);
  case 13: return dup2(0, n); // onto the free number
  }
  return -1;
}

int main() {
  barrier_init(&barrier, 2);
  int p[2];
  if (pipe(p))
    return 1;
  n = p[0];
  pthread_t t;
  pthread_create(&t, 0, owner, 0);
  barrier_wait(&barrier);
  barrier_wait(&barrier); // P wrote x (and freed n)
  int m = create();
  long v = *(volatile long *)&x;
  fprintf(stderr, "same=%d v=%ld\n", m == n, v);
  pthread_join(t, 0);
  return 0;
}

// CHECK-NOT: WARNING: ThreadSanitizer
// CHECK-NOT: reused after a free
// CHECK: same=1 v=1

// KEEP: WARNING: ThreadSanitizer: data race
// KEEP: same=0 v=1

// FIRST: WARNING: ThreadSanitizer: data race
// FIRST: same=1 v=1

// UNSEEN: WARNING: ThreadSanitizer: descriptor reused after an unseen free
// UNSEEN: WARNING: ThreadSanitizer: data race
// UNSEEN: same=1 v=1
