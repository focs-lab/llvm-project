// RUN: %clangxx_tsan -O1 %s -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: rm -f %t.report && %clangxx_tsan -O1 -g -mllvm -tsan-lo-obj-report=%t.report -mllvm -tsan-lo-obj-spec=%S/lo_obj.spec %s \
// RUN:   -o %t-lo && %deflake %run %t-lo 2>&1 | FileCheck %s
// RUN: FileCheck %s --check-prefix=GUARDED < %t.report
// UNSUPPORTED: darwin
// LO-OBJ-G must keep this race (audit A24b, N6): the main fiber holds the
// owner's lock and has it cached; the thread then switches to another fiber,
// which holds nothing. The cache lives in the OS thread's TLS, so the switch
// must drop it, and the fiber's write keeps its check. The fiber holds an
// unrelated mutex of its own around the write, so that write_page runs its
// guarded copy and the test must miss the cache (audit A25, finding 4d).
#include "sanitizer_common/sanitizer_ucontext.h"
#include "lo_obj.h"

char stack[64 * 1024] __attribute__((aligned(16)));
ucontext_t uc, orig_uc;
void *fiber, *orig_fiber;
static Page *P;
static pthread_mutex_t fiber_mu = PTHREAD_MUTEX_INITIALIZER;

__attribute__((noinline)) static long read_page(Page *p) { return p->data[1]; }
__attribute__((noinline)) static void write_page(Page *p) { p->data[4] = 4; }

void func() {
  pthread_mutex_lock(&fiber_mu);
  write_page(P);
  pthread_mutex_unlock(&fiber_mu);
  __tsan_switch_to_fiber(orig_fiber, 0);
  swapcontext(&uc, &orig_uc);
}

static void *Reader(void *x) {
  barrier_wait(&barrier);
  fprintf(stderr, "read %ld\n", P->data[4]);
  return 0;
}

int main() {
  barrier_init(&barrier, 2);
  Owner *o = owner_new();
  P = o->pages[0];
  pthread_t t;
  pthread_create(&t, 0, Reader, 0);
  orig_fiber = __tsan_get_current_fiber();
  fiber = __tsan_create_fiber(0);
  getcontext(&uc);
  uc.uc_stack.ss_sp = stack;
  uc.uc_stack.ss_size = sizeof(stack);
  uc.uc_link = 0;
  makecontext(&uc, func, 0);
  enter(o);
  long v = read_page(P);  // tested: held, and the owner is cached
  __tsan_switch_to_fiber(fiber, 0);
  swapcontext(&orig_uc, &uc);
  leave(o);
  __tsan_destroy_fiber(fiber);
  barrier_wait(&barrier);
  pthread_join(t, 0);
  fprintf(stderr, "DONE %ld\n", v);
  return 0;
}


// Its accesses are planned for a test (audit A25b, finding 4):
// GUARDED-DAG: write_page{{[A-Za-z0-9_]*}}	write	Page
// GUARDED-DAG: read_page{{[A-Za-z0-9_]*}}	read	Page
// CHECK: WARNING: ThreadSanitizer: data race
// CHECK: write_page
// CHECK: DONE
