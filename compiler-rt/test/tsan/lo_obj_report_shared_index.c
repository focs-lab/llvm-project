// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-report=%t.report -mllvm -tsan-lo-obj-spec=%S/lo_obj_index.spec %s -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// RUN: %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj_index_bytes.spec %s -o %t-bytes && %run %t-bytes 2>&1 \
// RUN:   | FileCheck %s --check-prefix=BYTES
// LO-OBJ-G must keep this race: memory that objects of different owners
// share, reached through a pointer member of an owned object that no bytes
// directive names, keeps its checks. SQLite's wal-index has this shape: each
// connection's Wal points into the same shared memory, and connections with
// different BtShareds read and write it under different mutexes, or none.
// The accessors run with their Idx's owner's lock held, so they run their
// guarded copies, and the tests answer "held". The control (BYTES) names the
// shared memory as each Idx's bytes: both accesses are then elided and the
// race is lost, which shows that only the missing directive keeps them.
#include "lo_obj_ptr.h"

typedef struct Idx {
  POwner *owner;
  long *shm; // shared by every Idx of the file
} Idx;

static Idx *A, *B;

__attribute__((noinline)) static void index_store(Idx *x) { x->shm[3] = 1; }
__attribute__((noinline)) static long index_load(Idx *x) { return x->shm[3]; }

static void *Reader(void *x) {
  barrier_wait(&barrier);
  penter(B->owner);
  long v = index_load(B);
  pleave(B->owner);
  fprintf(stderr, "read %ld\n", v);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  long *shm = (long *)calloc(8, sizeof(long));
  A = (Idx *)calloc(1, sizeof(Idx));
  B = (Idx *)calloc(1, sizeof(Idx));
  A->owner = powner_new();
  B->owner = powner_new();
  A->shm = B->shm = shm;
  pthread_t t;
  pthread_create(&t, 0, Reader, 0);
  penter(A->owner);
  index_store(A);
  pleave(A->owner);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}


// Its accesses are planned for a test (audit A25b, finding 4):
// GUARDED-DAG: index_store	read	Idx
// GUARDED-DAG: index_load	read	Idx
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: {{index_store|index_load}}
// CHECK: DONE

// BYTES-NOT: WARNING: ThreadSanitizer
// BYTES: DONE
