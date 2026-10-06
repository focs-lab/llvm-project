// -tsan-constant-data-underlying skips a read whose address is based only on
// constant globals. A constant table of pointers is not such a read: what its
// entries point to is mutable. Nor is a select between an element of a
// constant table and a mutable object, which may read the mutable one. Both
// reads race with the other thread's write and must be reported.
//
// RUN: %clang_tsan -O2 -DPOINTER_TABLE %s -o %t.ptab -mllvm -tsan-constant-data-underlying && %deflake %run %t.ptab 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-PTAB
// RUN: %clang_tsan -O2 -DSELECT %s -o %t.sel -mllvm -tsan-constant-data-underlying && %deflake %run %t.sel 2>&1 | FileCheck %s --check-prefixes=CHECK,PIN-SEL
//
// Control: a read through a select of two constant tables -- which the stock
// rule, stripping one GEP, does not recognise -- is skipped with the flag and
// checked without it. And the select negative really reads through a select
// or phi at -O2 (the index keeps the load from being split and folded).
// RUN: %clang_tsan_stock -O2 -S -emit-llvm %s -o - -mllvm -tsan-constant-data-underlying | FileCheck %s --check-prefixes=SKIPPED,NEGIR
// RUN: %clang_tsan_stock -O2 -S -emit-llvm %s -o - | FileCheck %s --check-prefix=CHECKED

#include <pthread.h>
#include <unistd.h>

static const int table_a[4] = {1, 2, 3, 4};
static const int table_b[4] = {5, 6, 7, 8};
static const int table_c[4] = {9, 10, 11, 12};

static int a, b;
static int *const pointers[2] = {&a, &b};

// SKIPPED-LABEL: define {{.*}}@lookup(
// SKIPPED-NOT:     call void @__tsan_read4
// SKIPPED:         ret i32
// CHECKED-LABEL: define {{.*}}@lookup(
// CHECKED:         call void @__tsan_read4
// CHECKED-NEXT:    load i32
// CHECKED-LABEL: define {{.*}}@read_through_table(
__attribute__((noinline)) int lookup(int c, int j) {
  return (c ? table_a : table_b)[j];
}

__attribute__((noinline)) int read_through_table(int i) { return *pointers[i]; }

// NEGIR-LABEL: define {{.*}}@read_either(
// NEGIR:         {{select|phi}} {{.*}}ptr
// NEGIR:         call void @__tsan_read4
// NEGIR-NEXT:    load i32
// NEGIR-LABEL: define {{.*}}@writer(
__attribute__((noinline)) int read_either(int c, int i) {
  const int *p = c ? &table_c[i] : &a;
  return *p;
}

static void *writer(void *arg) {
  usleep(100000);
  a = 7; // races with the read of a in main
  return 0;
}

int main(int argc, char **argv) {
  pthread_t t;
  pthread_create(&t, 0, writer, 0);
  int s = lookup(argc % 2, argc % 4);
#if defined(POINTER_TABLE)
  s += read_through_table(argc - 1); // reads a
#elif defined(SELECT)
  s += read_either(argc - 1, argc % 4); // reads a
#endif
  usleep(300000);
  pthread_join(t, 0);
  return s == 12345;
}

// CHECK: WARNING: ThreadSanitizer: data race
// Pinned: each variant reports the read whose address is not constant data,
// the check the flag must keep.
// PIN-PTAB: #{{[0-9]+}} read_through_table {{.*}}constant_data_underlying.c:38{{[: ]}}
// PIN-SEL: #{{[0-9]+}} read_either {{.*}}constant_data_underlying.c:47{{[: ]}}
