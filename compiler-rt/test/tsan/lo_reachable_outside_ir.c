// Shape 31: a static mutex that another unit reaches without any use of it in
// this unit's IR -- through the linker's __start_/__stop_ bounds of its named
// section, or through an alias with external linkage. The other unit's
// release_it() releases the mutex while this unit holds it. Lock ownership
// took the mutex for private, kept it held across the call, and dropped the
// instrumentation of the write after it. The race must be reported.
// (Without GlobalOpt the alias survives; at -O1 it becomes the definition,
// whose linkage is external, so the alias case is checked at -O0.)

// RUN: %clang_tsan -O1 -DHELPER -c %s -o %t.helper.o
// RUN: %clang_tsan -O1 -mllvm -tsan-use-lock-ownership %s %t.helper.o -o %t && %deflake %run %t 2>&1 | FileCheck %s
// RUN: %clang_tsan -O0 -DHELPER -DUSE_ALIAS -c %s -o %t.helper-alias.o
// RUN: %clang_tsan -O0 -DUSE_ALIAS -mllvm -tsan-use-lock-ownership %s %t.helper-alias.o -o %t.alias && %deflake %run %t.alias 2>&1 | FileCheck %s
//
// CHECK: WARNING: ThreadSanitizer: data race

#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#ifdef HELPER

#ifdef USE_ALIAS
extern pthread_mutex_t m_alias;
void release_it(void) { pthread_mutex_unlock(&m_alias); }
#else
extern pthread_mutex_t __start_app_locks[], __stop_app_locks[];
void release_it(void) {
  for (pthread_mutex_t *p = __start_app_locks; p < __stop_app_locks; p++)
    pthread_mutex_unlock(p);
}
#endif

#else

#ifdef USE_ALIAS
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
extern pthread_mutex_t m_alias __attribute__((alias("m")));
#else
static pthread_mutex_t m __attribute__((section("app_locks"))) =
    PTHREAD_MUTEX_INITIALIZER;
#endif
static int Data;
void release_it(void);

static void *a(void *arg) {
  pthread_mutex_lock(&m);
  release_it(); // releases m
  Data = 1;
// CHECK: lo_reachable_outside_ir.c:[[@LINE-1]]{{[: ]}}
  return 0;
}

static void *b(void *arg) {
  usleep(10000);
  pthread_mutex_lock(&m);
  Data += 2;
  pthread_mutex_unlock(&m);
  return 0;
}

int main() {
  pthread_t t1, t2;
  pthread_create(&t1, 0, a, 0);
  pthread_create(&t2, 0, b, 0);
  pthread_join(t1, 0);
  pthread_join(t2, 0);
  fprintf(stderr, "DONE\n");
  return 0;
}

#endif

// CHECK: DONE
