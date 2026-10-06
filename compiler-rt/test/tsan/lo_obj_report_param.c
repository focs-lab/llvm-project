// RUN: %clang_tsan -O1 %s -o %t && %deflake %run %t 1 2>&1 | FileCheck %s
// RUN: rm -f %t.report && %clang_tsan -O1 -g -mllvm -tsan-lo-obj-spec=%S/lo_obj_param.spec \
// RUN:   -mllvm -tsan-lo-obj-report=%t.report %s -o %t-lo
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// RUN: %deflake %run %t-lo 1 2>&1 | FileCheck %s
// RUN: %deflake %run %t-lo 0 2>&1 | FileCheck %s
// LO-OBJ-G must keep this race: parse_cell reads the cell its param
// directive says pPage's owner guards, without holding that owner's lock,
// while another thread writes the cell. With an unrelated mutex held (1) the
// guarded copy tests and finds the owner's lock not held; with none (0) the
// plain copy runs.
#include "lo_obj_ptr.h"

static PPage *P;
static pthread_mutex_t unrelated = PTHREAD_MUTEX_INITIALIZER;

__attribute__((noinline)) long parse_cell(PPage *pPage, unsigned char *pCell) {
  return pCell[1] + (pPage != 0);
}

static void *Writer(void *x) {
  ((unsigned char *)P->data)[1] = 7;
  barrier_wait(&barrier);
  return 0;
}

int main(int argc, char **argv) {
  const int hold = argc > 1 && argv[1][0] == '1';
  barrier_init(&barrier, 2);
  P = ppage_new(powner_new());
  pthread_t t;
  pthread_create(&t, 0, Writer, 0);
  barrier_wait(&barrier);
  if (hold)
    pthread_mutex_lock(&unrelated);
  fprintf(stderr, "read %ld\n", parse_cell(P, (unsigned char *)P->data));
  if (hold)
    pthread_mutex_unlock(&unrelated);
  pthread_join(t, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

// The directive resolved: parse_cell's read through pCell is guarded.
// GUARDED: parse_cell	read	PPage

// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: parse_cell
// CHECK: DONE
