// A -fPIC shared library built with -tsan-preserve-most-entries binds lazily
// here (-z lazy), and a lazily bound PLT slot runs the dynamic linker's
// resolver on its first call, which clobbers R10. The library must reach the
// entries through GOT slots filled at load time instead: no PLT slot names an
// entry, the values its code keeps in registers across the first checks of each
// size survive (the same code without instrumentation computes the same
// results), and a race inside the library is reported.
//
// RUN: rm -rf %t-dir && mkdir %t-dir
// The inline hit test is switched off, whatever the harness injects: it would
// take these accesses, and the relocation check is about the _pm entries.
// RUN: %clang_tsan -O2 -fPIC -shared %s -DBUILD_SO -Wl,-z,lazy -o %t-dir/libpm.so -mllvm -tsan-preserve-most-entries -mllvm -tsan-inline-hit-test=false
// RUN: llvm-objdump -R %t-dir/libpm.so | FileCheck %s --check-prefix=DYN
// RUN: %clang_tsan -O1 %s -o %t -L%t-dir -lpm -Wl,-rpath,%t-dir
// RUN: env -u LD_BIND_NOW %deflake %run %t 2>&1 | FileCheck %s
// UNSUPPORTED: !x86_64-target-arch, darwin
#include "test.h"

#ifdef BUILD_SO
// Many values live across the checks, so that some stay in registers the
// resolver would clobber. The first call of Checked makes the library's first
// call to each entry.
#  define BODY                                                                 \
    long a = x * 3, b = x ^ 0x55, c = x + 7, d = x * x, e = x - 11,            \
         f = x << 3, g = x | 0x100, h = x * 17, i = x ^ 0x1234, j = x + 99;    \
    for (int k = 0; k < 64; k++) {                                             \
      L[k] = a + k;                                                            \
      b += L[(k * 7) & 63];                                                    \
      I[k] = (int)(c ^ k);                                                     \
      d += I[(k * 5) & 63];                                                    \
      C[k] = (char)(e + k);                                                    \
      f += C[(k * 3) & 63];                                                    \
      S[k] = (short)(g - k);                                                   \
      h += S[(k * 11) & 63];                                                   \
      i ^= a + b + c + d + e + f + g + h + j;                                  \
      j += i >> 3;                                                             \
    }                                                                          \
    return a + b + c + d + e + f + g + h + i + j;

long Checked(long x, long *L, int *I, char *C, short *S) { BODY }
__attribute__((no_sanitize("thread"))) long Plain(long x, long *L, int *I,
                                                  char *C, short *S) {
  BODY
}

long G;
void LibWrite(long v) { G = v; }
#else
long Checked(long x, long *L, int *I, char *C, short *S);
long Plain(long x, long *L, int *I, char *C, short *S);
void LibWrite(long v);

struct Arrays {
  long L[64];
  int I[64];
  char C[64];
  short S[64];
} A[2];

void *Thread(void *x) {
  barrier_wait(&barrier);
  LibWrite(2);
  return NULL;
}

int main() {
  barrier_init(&barrier, 2);
  pthread_t t;
  // The arrays escape to the thread, and the checks run while it is alive.
  pthread_create(&t, NULL, Thread, A);
  long mismatches = 0;
  for (long x = 1; x < 100; x++)
    mismatches += Checked(x, A[0].L, A[0].I, A[0].C, A[0].S) !=
                  Plain(x, A[1].L, A[1].I, A[1].C, A[1].S);
  fprintf(stderr, "mismatches %ld\n", mismatches);
  LibWrite(1);
  barrier_wait(&barrier);
  pthread_join(t, NULL);
  fprintf(stderr, "DONE\n");
  return 0;
}
#endif

// CHECK: mismatches 0
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: DONE

// DYN-NOT: JUMP_SLOT{{.*}}_pm
// DYN: GLOB_DAT{{ +}}__tsan_{{(read|write)[1248]}}_pm
// DYN-NOT: JUMP_SLOT{{.*}}_pm
