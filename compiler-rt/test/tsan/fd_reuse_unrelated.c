// The descriptor-reuse model orders a free of a number before its next
// creation, nothing else (A64b H1): the creators it intercepts beyond stock
// (openat and the fortified opens, memfd_create, timerfd_create, fcntl's
// F_DUPFD) must not give their numbers stock's I/O sync objects, or a write on
// one descriptor would be ordered before a read on an unrelated one. FILE: T
// writes x and then to a memfd; the main thread reads an openat'd /dev/null and
// x. SOCKET: T writes x and sends on an F_DUPFD copy of a UDP socket; the main
// thread receives on another socket and reads x (stock's socket model orders a
// send on a socket it saw created before a receive, but it never saw the copy
// created). Both races are reported, as stock reports them.
// RUN: %clang_tsan -O1 %s -o %t.file -DFILE_CASE && %deflake %run %t.file 2>&1 | FileCheck %s
// RUN: %clang_tsan -O1 %s -o %t.sock -DSOCKET_CASE && %deflake %run %t.sock 2>&1 | FileCheck %s
#include "test.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>

int memfd_create(const char *name, unsigned flags);
int __tsan_evconf_latch; // the model is on only in a program with EVCONF

long x;
struct sockaddr_in addr;

static void *writer(void *arg) {
  barrier_wait(&barrier);
  *(volatile long *)&x = 1;
#ifdef FILE_CASE
  int a = memfd_create("unrelated", 0);
  (void)write(a, "1", 1);
#else
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  int d = fcntl(s, F_DUPFD, 0);
  (void)sendto(d, "1", 1, 0, (struct sockaddr *)&addr, sizeof(addr));
#endif
  barrier_wait(&barrier);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
#ifdef FILE_CASE
  int b = openat(AT_FDCWD, "/dev/null", O_RDONLY);
#else
  int b = socket(AF_INET, SOCK_DGRAM, 0);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t len = sizeof(addr);
  if (bind(b, (struct sockaddr *)&addr, sizeof(addr)) ||
      getsockname(b, (struct sockaddr *)&addr, &len))
    return 1;
#endif
  pthread_t t;
  pthread_create(&t, 0, writer, 0);
  barrier_wait(&barrier);
  barrier_wait(&barrier); // T wrote x and then the descriptor
  char c;
  int r = read(b, &c, 1);
  long v = *(volatile long *)&x;
  fprintf(stderr, "r=%d v=%ld\n", r, v);
  pthread_join(t, 0);
  return 0;
}

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: r={{[01]}} v=1
