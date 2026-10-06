//===-- tsan_interface_ann.cpp --------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file is a part of ThreadSanitizer (TSan), a race detector.
//
//===----------------------------------------------------------------------===//
#include "sanitizer_common/sanitizer_libc.h"
#include "sanitizer_common/sanitizer_internal_defs.h"
#include "sanitizer_common/sanitizer_placement_new.h"
#include "sanitizer_common/sanitizer_stacktrace.h"
#include "sanitizer_common/sanitizer_vector.h"
#include "tsan_interface_ann.h"
#include "tsan_report.h"
#include "tsan_rtl.h"
#include "tsan_mman.h"
#include "tsan_flags.h"
#include "tsan_platform.h"

#define CALLERPC ((uptr)__builtin_return_address(0))

using namespace __tsan;

namespace __tsan {
atomic_uint8_t lo_obj_enabled;  // see tsan_rtl.h

class ScopedAnnotation {
 public:
  ScopedAnnotation(ThreadState *thr, const char *aname, uptr pc)
      : thr_(thr) {
    FuncEntry(thr_, pc);
    DPrintf("#%d: annotation %s()\n", thr_->tid, aname);
  }

  ~ScopedAnnotation() {
    FuncExit(thr_);
    CheckedMutex::CheckNoLocks();
  }
 private:
  ThreadState *const thr_;
};

#define SCOPED_ANNOTATION_RET(typ, ret)                     \
  if (!flags()->enable_annotations)                         \
    return ret;                                             \
  ThreadState *thr = cur_thread();                          \
  const uptr caller_pc = (uptr)__builtin_return_address(0); \
  ScopedAnnotation sa(thr, __func__, caller_pc);            \
  const uptr pc = StackTrace::GetCurrentPc();               \
  (void)pc;

#define SCOPED_ANNOTATION(typ) SCOPED_ANNOTATION_RET(typ, )

static const int kMaxDescLen = 128;

struct ExpectRace {
  ExpectRace *next;
  ExpectRace *prev;
  atomic_uintptr_t hitcount;
  atomic_uintptr_t addcount;
  uptr addr;
  uptr size;
  char *file;
  int line;
  char desc[kMaxDescLen];
};

struct DynamicAnnContext {
  Mutex mtx;
  ExpectRace benign;

  DynamicAnnContext() : mtx(MutexTypeAnnotations) {}
};

static DynamicAnnContext *dyn_ann_ctx;
static char dyn_ann_ctx_placeholder[sizeof(DynamicAnnContext)] ALIGNED(64);

static void AddExpectRace(ExpectRace *list,
    char *f, int l, uptr addr, uptr size, char *desc) {
  ExpectRace *race = list->next;
  for (; race != list; race = race->next) {
    if (race->addr == addr && race->size == size) {
      atomic_store_relaxed(&race->addcount,
          atomic_load_relaxed(&race->addcount) + 1);
      return;
    }
  }
  race = static_cast<ExpectRace *>(Alloc(sizeof(ExpectRace)));
  race->addr = addr;
  race->size = size;
  race->file = f;
  race->line = l;
  race->desc[0] = 0;
  atomic_store_relaxed(&race->hitcount, 0);
  atomic_store_relaxed(&race->addcount, 1);
  if (desc) {
    int i = 0;
    for (; i < kMaxDescLen - 1 && desc[i]; i++)
      race->desc[i] = desc[i];
    race->desc[i] = 0;
  }
  race->prev = list;
  race->next = list->next;
  race->next->prev = race;
  list->next = race;
}

static ExpectRace *FindRace(ExpectRace *list, uptr addr, uptr size) {
  for (ExpectRace *race = list->next; race != list; race = race->next) {
    uptr maxbegin = max(race->addr, addr);
    uptr minend = min(race->addr + race->size, addr + size);
    if (maxbegin < minend)
      return race;
  }
  return 0;
}

static bool CheckContains(ExpectRace *list, uptr addr, uptr size) {
  ExpectRace *race = FindRace(list, addr, size);
  if (race == 0)
    return false;
  DPrintf("Hit expected/benign race: %s addr=%zx:%d %s:%d\n",
      race->desc, race->addr, (int)race->size, race->file, race->line);
  atomic_fetch_add(&race->hitcount, 1, memory_order_relaxed);
  return true;
}

static void InitList(ExpectRace *list) {
  list->next = list;
  list->prev = list;
}

void InitializeDynamicAnnotations() {
  dyn_ann_ctx = new(dyn_ann_ctx_placeholder) DynamicAnnContext;
  InitList(&dyn_ann_ctx->benign);
}

bool IsExpectedReport(uptr addr, uptr size) {
  ReadLock lock(&dyn_ann_ctx->mtx);
  return CheckContains(&dyn_ann_ctx->benign, addr, size);
}
}  // namespace __tsan

using namespace __tsan;

extern "C" {
void INTERFACE_ATTRIBUTE AnnotateHappensBefore(char *f, int l, uptr addr) {
  SCOPED_ANNOTATION(AnnotateHappensBefore);
  Release(thr, pc, addr);
}

void INTERFACE_ATTRIBUTE AnnotateHappensAfter(char *f, int l, uptr addr) {
  SCOPED_ANNOTATION(AnnotateHappensAfter);
  Acquire(thr, pc, addr);
}

void INTERFACE_ATTRIBUTE AnnotateCondVarSignal(char *f, int l, uptr cv) {
}

void INTERFACE_ATTRIBUTE AnnotateCondVarSignalAll(char *f, int l, uptr cv) {
}

void INTERFACE_ATTRIBUTE AnnotateMutexIsNotPHB(char *f, int l, uptr mu) {
}

void INTERFACE_ATTRIBUTE AnnotateCondVarWait(char *f, int l, uptr cv,
                                             uptr lock) {
}

void INTERFACE_ATTRIBUTE AnnotateRWLockCreate(char *f, int l, uptr m) {
  SCOPED_ANNOTATION(AnnotateRWLockCreate);
  MutexCreate(thr, pc, m, MutexFlagWriteReentrant);
}

void INTERFACE_ATTRIBUTE AnnotateRWLockCreateStatic(char *f, int l, uptr m) {
  SCOPED_ANNOTATION(AnnotateRWLockCreateStatic);
  MutexCreate(thr, pc, m, MutexFlagWriteReentrant | MutexFlagLinkerInit);
}

void INTERFACE_ATTRIBUTE AnnotateRWLockDestroy(char *f, int l, uptr m) {
  SCOPED_ANNOTATION(AnnotateRWLockDestroy);
  MutexDestroy(thr, pc, m);
}

void INTERFACE_ATTRIBUTE AnnotateRWLockAcquired(char *f, int l, uptr m,
                                                uptr is_w) {
  SCOPED_ANNOTATION(AnnotateRWLockAcquired);
  if (is_w)
    MutexPostLock(thr, pc, m, MutexFlagDoPreLockOnPostLock);
  else
    MutexPostReadLock(thr, pc, m, MutexFlagDoPreLockOnPostLock);
}

void INTERFACE_ATTRIBUTE AnnotateRWLockReleased(char *f, int l, uptr m,
                                                uptr is_w) {
  SCOPED_ANNOTATION(AnnotateRWLockReleased);
  if (is_w)
    MutexUnlock(thr, pc, m);
  else
    MutexReadUnlock(thr, pc, m);
}

void INTERFACE_ATTRIBUTE AnnotateTraceMemory(char *f, int l, uptr mem) {
}

void INTERFACE_ATTRIBUTE AnnotateFlushState(char *f, int l) {
}

void INTERFACE_ATTRIBUTE AnnotateNewMemory(char *f, int l, uptr mem,
                                           uptr size) {
}

void INTERFACE_ATTRIBUTE AnnotateNoOp(char *f, int l, uptr mem) {
}

void INTERFACE_ATTRIBUTE AnnotateFlushExpectedRaces(char *f, int l) {
}

void INTERFACE_ATTRIBUTE AnnotateEnableRaceDetection(
    char *f, int l, int enable) {
}

void INTERFACE_ATTRIBUTE AnnotateMutexIsUsedAsCondVar(
    char *f, int l, uptr mu) {
}

void INTERFACE_ATTRIBUTE AnnotatePCQGet(
    char *f, int l, uptr pcq) {
}

void INTERFACE_ATTRIBUTE AnnotatePCQPut(
    char *f, int l, uptr pcq) {
}

void INTERFACE_ATTRIBUTE AnnotatePCQDestroy(
    char *f, int l, uptr pcq) {
}

void INTERFACE_ATTRIBUTE AnnotatePCQCreate(
    char *f, int l, uptr pcq) {
}

void INTERFACE_ATTRIBUTE AnnotateExpectRace(
    char *f, int l, uptr mem, char *desc) {
}

static void BenignRaceImpl(char *f, int l, uptr mem, uptr size, char *desc) {
  Lock lock(&dyn_ann_ctx->mtx);
  AddExpectRace(&dyn_ann_ctx->benign,
                f, l, mem, size, desc);
  DPrintf("Add benign race: %s addr=%zx %s:%d\n", desc, mem, f, l);
}

void INTERFACE_ATTRIBUTE AnnotateBenignRaceSized(
    char *f, int l, uptr mem, uptr size, char *desc) {
  SCOPED_ANNOTATION(AnnotateBenignRaceSized);
  BenignRaceImpl(f, l, mem, size, desc);
}

void INTERFACE_ATTRIBUTE AnnotateBenignRace(
    char *f, int l, uptr mem, char *desc) {
  SCOPED_ANNOTATION(AnnotateBenignRace);
  BenignRaceImpl(f, l, mem, 1, desc);
}

void INTERFACE_ATTRIBUTE AnnotateIgnoreReadsBegin(char *f, int l) {
  SCOPED_ANNOTATION(AnnotateIgnoreReadsBegin);
  ThreadIgnoreBegin(thr, pc);
}

void INTERFACE_ATTRIBUTE AnnotateIgnoreReadsEnd(char *f, int l) {
  SCOPED_ANNOTATION(AnnotateIgnoreReadsEnd);
  ThreadIgnoreEnd(thr);
}

void INTERFACE_ATTRIBUTE AnnotateIgnoreWritesBegin(char *f, int l) {
  SCOPED_ANNOTATION(AnnotateIgnoreWritesBegin);
  ThreadIgnoreBegin(thr, pc);
}

void INTERFACE_ATTRIBUTE AnnotateIgnoreWritesEnd(char *f, int l) {
  SCOPED_ANNOTATION(AnnotateIgnoreWritesEnd);
  ThreadIgnoreEnd(thr);
}

void INTERFACE_ATTRIBUTE AnnotateIgnoreSyncBegin(char *f, int l) {
  SCOPED_ANNOTATION(AnnotateIgnoreSyncBegin);
  ThreadIgnoreSyncBegin(thr, pc);
}

void INTERFACE_ATTRIBUTE AnnotateIgnoreSyncEnd(char *f, int l) {
  SCOPED_ANNOTATION(AnnotateIgnoreSyncEnd);
  ThreadIgnoreSyncEnd(thr);
}

void INTERFACE_ATTRIBUTE AnnotatePublishMemoryRange(
    char *f, int l, uptr addr, uptr size) {
}

void INTERFACE_ATTRIBUTE AnnotateUnpublishMemoryRange(
    char *f, int l, uptr addr, uptr size) {
}

void INTERFACE_ATTRIBUTE AnnotateThreadName(
    char *f, int l, char *name) {
  SCOPED_ANNOTATION(AnnotateThreadName);
  ThreadSetName(thr, name);
}

// We deliberately omit the implementation of WTFAnnotateHappensBefore() and
// WTFAnnotateHappensAfter(). Those are being used by Webkit to annotate
// atomic operations, which should be handled by ThreadSanitizer correctly.
void INTERFACE_ATTRIBUTE WTFAnnotateHappensBefore(char *f, int l, uptr addr) {
}

void INTERFACE_ATTRIBUTE WTFAnnotateHappensAfter(char *f, int l, uptr addr) {
}

void INTERFACE_ATTRIBUTE WTFAnnotateBenignRaceSized(
    char *f, int l, uptr mem, uptr sz, char *desc) {
  SCOPED_ANNOTATION(AnnotateBenignRaceSized);
  BenignRaceImpl(f, l, mem, sz, desc);
}

int INTERFACE_ATTRIBUTE RunningOnValgrind() {
  return flags()->running_on_valgrind;
}

double __attribute__((weak)) INTERFACE_ATTRIBUTE ValgrindSlowdown(void) {
  return 10.0;
}

const char INTERFACE_ATTRIBUTE* ThreadSanitizerQuery(const char *query) {
  if (internal_strcmp(query, "pure_happens_before") == 0)
    return "1";
  else
    return "0";
}

void INTERFACE_ATTRIBUTE
AnnotateMemoryIsInitialized(char *f, int l, uptr mem, uptr sz) {}
void INTERFACE_ATTRIBUTE
AnnotateMemoryIsUninitialized(char *f, int l, uptr mem, uptr sz) {}

// Note: the parameter is called flagz, because flags is already taken
// by the global function that returns flags.
INTERFACE_ATTRIBUTE
void __tsan_mutex_create(void *m, unsigned flagz) {
  SCOPED_ANNOTATION(__tsan_mutex_create);
  MutexCreate(thr, pc, (uptr)m, flagz & MutexCreationFlagMask);
}

INTERFACE_ATTRIBUTE
void __tsan_mutex_destroy(void *m, unsigned flagz) {
  SCOPED_ANNOTATION(__tsan_mutex_destroy);
  MutexDestroy(thr, pc, (uptr)m, flagz);
}

INTERFACE_ATTRIBUTE
void __tsan_mutex_pre_lock(void *m, unsigned flagz) {
  SCOPED_ANNOTATION(__tsan_mutex_pre_lock);
  if (!(flagz & MutexFlagTryLock)) {
    if (flagz & MutexFlagReadLock)
      MutexPreReadLock(thr, pc, (uptr)m);
    else
      MutexPreLock(thr, pc, (uptr)m);
  }
  ThreadIgnoreBegin(thr, 0);
  ThreadIgnoreSyncBegin(thr, 0);
}

INTERFACE_ATTRIBUTE
void __tsan_mutex_post_lock(void *m, unsigned flagz, int rec) {
  SCOPED_ANNOTATION(__tsan_mutex_post_lock);
  ThreadIgnoreSyncEnd(thr);
  ThreadIgnoreEnd(thr);
  if (!(flagz & MutexFlagTryLockFailed)) {
    if (flagz & MutexFlagReadLock)
      MutexPostReadLock(thr, pc, (uptr)m, flagz);
    else
      MutexPostLock(thr, pc, (uptr)m, flagz, rec);
  }
}

INTERFACE_ATTRIBUTE
int __tsan_mutex_pre_unlock(void *m, unsigned flagz) {
  SCOPED_ANNOTATION_RET(__tsan_mutex_pre_unlock, 0);
  int ret = 0;
  if (flagz & MutexFlagReadLock) {
    CHECK(!(flagz & MutexFlagRecursiveUnlock));
    MutexReadUnlock(thr, pc, (uptr)m);
  } else {
    ret = MutexUnlock(thr, pc, (uptr)m, flagz);
  }
  ThreadIgnoreBegin(thr, 0);
  ThreadIgnoreSyncBegin(thr, 0);
  return ret;
}

INTERFACE_ATTRIBUTE
void __tsan_mutex_post_unlock(void *m, unsigned flagz) {
  SCOPED_ANNOTATION(__tsan_mutex_post_unlock);
  ThreadIgnoreSyncEnd(thr);
  ThreadIgnoreEnd(thr);
}

INTERFACE_ATTRIBUTE
void __tsan_mutex_pre_signal(void *addr, unsigned flagz) {
  SCOPED_ANNOTATION(__tsan_mutex_pre_signal);
  ThreadIgnoreBegin(thr, 0);
  ThreadIgnoreSyncBegin(thr, 0);
}

INTERFACE_ATTRIBUTE
void __tsan_mutex_post_signal(void *addr, unsigned flagz) {
  SCOPED_ANNOTATION(__tsan_mutex_post_signal);
  ThreadIgnoreSyncEnd(thr);
  ThreadIgnoreEnd(thr);
}

INTERFACE_ATTRIBUTE
void __tsan_mutex_pre_divert(void *addr, unsigned flagz) {
  SCOPED_ANNOTATION(__tsan_mutex_pre_divert);
  // Exit from ignore region started in __tsan_mutex_pre_lock/unlock/signal.
  ThreadIgnoreSyncEnd(thr);
  ThreadIgnoreEnd(thr);
}

INTERFACE_ATTRIBUTE
void __tsan_mutex_post_divert(void *addr, unsigned flagz) {
  SCOPED_ANNOTATION(__tsan_mutex_post_divert);
  ThreadIgnoreBegin(thr, 0);
  ThreadIgnoreSyncBegin(thr, 0);
}

static void ReportMutexHeldWrongContext(ThreadState *thr, uptr pc) {
  ThreadRegistryLock l(&ctx->thread_registry);
  ScopedReport rep(ReportTypeMutexHeldWrongContext);
  for (uptr i = 0; i < thr->mset.Size(); ++i) {
    MutexSet::Desc desc = thr->mset.Get(i);
    rep.AddMutex(desc.addr, desc.stack_id);
  }
  VarSizeStackTrace trace;
  ObtainCurrentStack(thr, pc, &trace);
  rep.AddStack(trace, true);
  OutputReport(thr, rep);
}

INTERFACE_ATTRIBUTE
void __tsan_check_no_mutexes_held() {
  SCOPED_ANNOTATION(__tsan_check_no_mutexes_held);
  if (thr->mset.Size() == 0) {
    return;
  }
  ReportMutexHeldWrongContext(thr, pc);
}

// -tsan-lo-obj-spec: whether the calling thread holds the mutex at \p addr
// for writing, as the mutex interceptors recorded it. The instrumentation
// skips the checks of accesses the lock annotations protect only while this
// is true. A false answer is always safe (the checks run): an entry the
// per-thread set dropped on overflow, a lock the interceptors did not see, a
// read lock. Under ignore_sync a lock orders nothing, so the answer is false.
INTERFACE_ATTRIBUTE
int __tsan_holds_mutex(void *addr) {
  ThreadState *thr = cur_thread();
  if (thr->ignore_sync)
    return 0;
  return thr->mset.HoldsWrite((uptr)addr);
}

// -tsan-lo-obj-spec's latch directive (audit A39b, B1): called at the entry
// of a function that reads guarded objects without their lock (SQLite's
// sqlite3_serialize copies page images holding no mutex). It is never
// cleared: from then on every test answers "not held" and caches nothing, so
// every check runs for the rest of the process. The function takes and
// releases the owner's lock between its entry and its unlocked reads, so a
// store not ordered before such a read lies in a critical section entered
// after that release, and the release makes the flag visible to that
// section's first test (the store's thread cleared its cached owner at its
// own last unlock). Relaxed accesses: the program's lock gives the order.
static atomic_uint32_t lo_obj_latched;

static bool LoObjLatched() { return atomic_load_relaxed(&lo_obj_latched); }

INTERFACE_ATTRIBUTE
void __tsan_lo_obj_latch() {
  if (LoObjLatched())
    return;
  atomic_store_relaxed(&lo_obj_latched, 1);
  // G-EA: a cached private answer is trusted only while the global epoch is
  // the one it was given at, so every thread's next private test comes here.
  __atomic_fetch_add(&__tsan_lo_obj_private_epoch, 1, __ATOMIC_RELEASE);
#if !SANITIZER_APPLE
  __tsan_lo_obj_cached_owner_local = 0;
#endif
}

// -tsan-lo-obj-spec's run-time test: whether the calling thread holds the lock
// of \p owner, the mutex at \p lock_off in it, or the one a pointer there
// points to (\p lock_is_ptr). The owner comes from a field of the object the
// access touches, which may not be set yet (a cursor being initialised), so
// it is read only if it lies inside a live user heap block; anything else is
// "not held", and the checks run.
INTERFACE_ATTRIBUTE
int __tsan_lo_obj_held(void *owner, uptr lock_off, int lock_is_ptr) {
  if (!owner || LoObjLatched() || !LoObjEnabled())
    return 0;
  ThreadState *thr = cur_thread();
  if (thr->ignore_sync || thr->mset.Size() == 0)
    return 0;
  const uptr o = (uptr)owner;
  const uptr span = lock_is_ptr ? sizeof(uptr) : 1;
  // The owner and its lock field in one live block.
  if (!user_heap_contains(o, lock_off + span))
    return 0;
  const uptr m = lock_is_ptr ? *(const uptr *)(o + lock_off) : o + lock_off;
  if (!m || !thr->mset.HoldsWrite(m))
    return 0;
#if !SANITIZER_APPLE
  __tsan_lo_obj_cached_owner_local = o;
#endif
  return 1;
}

// G-EA: the thread that allocated a private owner's block is the only one
// the spec's argument lets reach it (the opener: SQLite allocates a BtShared
// in sqlite3BtreeOpen). A thread that touches an object the owner's thread
// allocated for that owner gets "not private", so its accesses are checked,
// and a report names it: the access, and the block with its allocation
// stack. Only guarded accesses consult the runtime; a thread reaching the
// owner's objects only through memory intrinsics or interceptors is not
// seen. A race between the opener's unchecked accesses and that thread's
// first access shows as this report, not as a data race.
//
// Invalidation: every block size a private answer was given for (owner or
// root) is recorded; a free of a block of one of those sizes, by any thread,
// bumps __tsan_lo_obj_private_epoch (every thread's cached answer carries the
// epoch it was given at, read before its lookups) and forgets the block's
// report. A seq_cst fence on each side orders recording a size against that
// free's read of the sizes: an answer whose size the free missed sees the
// block gone when it looks it up again after its fence, and refuses. A
// private answer is refused once more sizes appear than are recorded.
static StaticSpinMutex lo_obj_private_mu;
// Set by __tsan_lo_obj_private_enable, which a module compiled with private
// directives calls from a constructor, before any thread starts.
static atomic_uint8_t lo_obj_private_enabled;
static atomic_uintptr_t lo_obj_private_sizes[8];
static atomic_uint32_t lo_obj_private_nsizes;
static uptr lo_obj_private_reported[256];  // under lo_obj_private_mu
static uptr lo_obj_private_nreported;

static bool LoObjPrivateNoteSize(uptr size) {
  const u32 n = atomic_load(&lo_obj_private_nsizes, memory_order_acquire);
  for (u32 i = 0; i < n; i++)
    if (atomic_load(&lo_obj_private_sizes[i], memory_order_relaxed) == size)
      return true;
  SpinMutexLock l(&lo_obj_private_mu);
  const u32 m = atomic_load(&lo_obj_private_nsizes, memory_order_relaxed);
  for (u32 i = 0; i < m; i++)
    if (atomic_load(&lo_obj_private_sizes[i], memory_order_relaxed) == size)
      return true;
  if (m == ARRAY_SIZE(lo_obj_private_sizes))
    return false;
  atomic_store(&lo_obj_private_sizes[m], size, memory_order_relaxed);
  atomic_store(&lo_obj_private_nsizes, m + 1, memory_order_release);
  return true;
}

// The recorded sizes at one moment (LoObjPrivateOwnedBy's shortcut).
struct LoObjSizeSnapshot {
  uptr v[ARRAY_SIZE(lo_obj_private_sizes)];
  u32 n = 0;
  bool has(uptr size) const {
    for (u32 i = 0; i < n; i++)
      if (v[i] == size)
        return true;
    return false;
  }
};

static void LoObjPrivateSnapshotSizes(LoObjSizeSnapshot *s) {
  s->n = atomic_load(&lo_obj_private_nsizes, memory_order_acquire);
  for (u32 i = 0; i < s->n; i++)
    s->v[i] = atomic_load(&lo_obj_private_sizes[i], memory_order_relaxed);
}

static u64 LoObjPrivateEpoch() {
#if !SANITIZER_APPLE
  return __atomic_load_n(&__tsan_lo_obj_private_epoch, __ATOMIC_ACQUIRE);
#else
  return 0;
#endif
}

// Whether the heap block at \p beg is still the one of \p size that \p tid
// allocated.
static bool LoObjPrivateBlockIs(uptr beg, uptr size, Tid tid) {
  uptr b = 0, s = 0;
  return user_heap_block_owner(beg, &b, &s) == tid && b == beg && s == size;
}

// One report per block lifetime: the block is recorded once its report is
// printed, and a free of it forgets it (LoObjPrivateOnFree). It is recorded
// only if a free of it is sure to be seen: its size is recorded, and the
// block is still live, under the epoch read before printing, when the record
// is made. Otherwise the next touch reports again, which is only noisier.
static void ReportLoObjPrivate(ThreadState *thr, uptr pc, uptr owner,
                               uptr beg, uptr size, Tid tid) {
  {
    SpinMutexLock l(&lo_obj_private_mu);
    for (uptr i = 0; i < lo_obj_private_nreported; i++)
      if (lo_obj_private_reported[i] == beg)
        return;
  }
  if (!ShouldReport(thr, ReportTypeLoObjPrivate))
    return;
  // Pairs with the fence in LoObjPrivateOnFree: either that free sees the
  // size and bumps the epoch, or the check below sees the block gone.
  const bool noted = LoObjPrivateNoteSize(size);
  atomic_thread_fence(memory_order_seq_cst);
  const u64 epoch = LoObjPrivateEpoch();
  bool printed;
  {
    ThreadRegistryLock l(&ctx->thread_registry);
    ScopedReport rep(ReportTypeLoObjPrivate);
    VarSizeStackTrace trace;
    ObtainCurrentStack(thr, pc, &trace);
    rep.AddStack(trace, true);
    rep.AddLocation(owner, 1);
    printed = OutputReport(thr, rep);
  }
  if (!printed || !noted)
    return;
  SpinMutexLock l(&lo_obj_private_mu);
  if (LoObjPrivateEpoch() != epoch || !LoObjPrivateBlockIs(beg, size, tid))
    return;
  for (uptr i = 0; i < lo_obj_private_nreported; i++)
    if (lo_obj_private_reported[i] == beg)
      return;
  if (lo_obj_private_nreported < ARRAY_SIZE(lo_obj_private_reported))
    lo_obj_private_reported[lo_obj_private_nreported++] = beg;
}

// One G-EA condition from the pass: the \p size-byte value at \p addr must be
// non-zero, or (\p want_null) zero.
struct LoObjPrivateCond {
  const void *addr;
  u64 size;
  u64 want_null;
};

static bool LoObjPrivateCondsHold(const LoObjPrivateCond *conds, uptr n) {
  if (!conds || !n)
    return false;
  for (uptr i = 0; i < n; i++) {
    u64 v;
    switch (conds[i].size) {
      case 1: v = *(const volatile u8 *)conds[i].addr; break;
      case 2: v = *(const volatile u16 *)conds[i].addr; break;
      case 4: v = *(const volatile u32 *)conds[i].addr; break;
      case 8: v = *(const volatile u64 *)conds[i].addr; break;
      default: return false;
    }
    if ((v == 0) != (conds[i].want_null != 0))
      return false;
  }
  return true;
}

// \p root is the object the access touches: the owner itself, or an object
// whose owner field held \p owner. The owner must be an object of the lock
// type at the start of its block (after an allocator header of at most 16
// bytes, as SQLite's), and the owner's objects (the BtShared, the pages of
// its private cache, its cursors) are allocated by its thread, so "private"
// needs the owner and the root both allocated by this thread. When they come
// from different threads, or the owner is no such object, the owner field is
// not the root's owner: SQLite reads a page-cache extra (btreePageFromDbPage,
// getAndInitPage) or a cursor before it sets MemPage.pBt or BtCursor.pBt, and
// memory reused from elsewhere still holds a stale pointer there. Then the
// answer is "not private", the access is checked, and nothing is reported.
// On success the owner and the root's block are cached, beside up to three
// earlier root blocks of the same owner and epoch.
static bool LoObjPrivateOwnedBy(ThreadState *thr, uptr owner, uptr root,
                                uptr lock_type_size, uptr pc) {
#if defined(__x86_64__)
  // The sizes recorded before the epoch is read, for the shortcut below.
  LoObjSizeSnapshot known;
  LoObjPrivateSnapshotSizes(&known);
#endif
  // The epoch before the lookups: a free after this read is seen by the
  // cached answer as a changed epoch, or by the second lookup below.
  const u64 epoch = LoObjPrivateEpoch();
  uptr beg = 0, size = 0;
  const Tid tid = user_heap_block_owner(owner, &beg, &size);
  if (tid == kInvalidTid || owner - beg > 16 ||
      owner + lock_type_size > beg + size)
    return false;
  uptr rbeg = beg, rsize = size;
  const Tid rtid =
      root == owner ? tid : user_heap_block_owner(root, &rbeg, &rsize);
  if (rtid != tid)
    return false;
  if (tid != thr->tid) {
    ReportLoObjPrivate(thr, pc, owner, beg, size, tid);
    return false;
  }
  // Shortcut (x86-64): both sizes were in the table before this answer read
  // the epoch. A concurrent free of either block clears the block's meta,
  // fences, then reads the table. If that read comes after the snapshot
  // above, it finds the size and bumps the epoch; the bump either precedes
  // the epoch read, and then so does the clear, which the lookups above
  // (later loads: x86 keeps loads in order) have seen, or follows it, and the
  // cached answer then carries an older epoch and is refused. If the free's
  // read came before the snapshot, its clear, drained by its fence, also
  // precedes the lookups. The C++ model gives no such order to loads without
  // a fence, so other targets always take the fenced path.
#if defined(__x86_64__)
  const bool recorded = known.has(size) && known.has(rsize);
#else
  const bool recorded = false;
#endif
  if (!recorded) {
    if (!LoObjPrivateNoteSize(size) || !LoObjPrivateNoteSize(rsize))
      return false;
    // Pairs with the fence in LoObjPrivateOnFree. A free that read the size
    // table before the sizes above were added bumped nothing, but its block
    // is gone by now; one that read it after bumps the epoch read above.
    atomic_thread_fence(memory_order_seq_cst);
    if (!LoObjPrivateBlockIs(beg, size, tid) ||
        !LoObjPrivateBlockIs(rbeg, rsize, tid))
      return false;
  }
#if !SANITIZER_APPLE
  uptr *roots = __tsan_lo_obj_cached_proots_local;
  if (owner != __tsan_lo_obj_cached_private_local ||
      epoch != __tsan_lo_obj_cached_pepoch_local) {
    // The cached root blocks were checked for another owner, or before a
    // free.
    for (int i = 0; i < 2 * kLoObjPrivateRoots; i++)
      roots[i] = 0;
  }
  if (root != owner) {
    bool cached = false;
    for (int i = 0; i < 2 * kLoObjPrivateRoots; i += 2)
      cached |= roots[i] == rbeg && roots[i + 1] == rbeg + rsize;
    if (!cached) {
      // The oldest block makes room.
      for (int i = 2 * kLoObjPrivateRoots - 2; i >= 2; i -= 2) {
        roots[i] = roots[i - 2];
        roots[i + 1] = roots[i - 1];
      }
      roots[0] = rbeg;
      roots[1] = rbeg + rsize;
    }
  }
  __tsan_lo_obj_cached_pepoch_local = epoch;
  __tsan_lo_obj_cached_private_local = owner;
#endif
  return true;
}

// G-EA: called from the constructor the pass emits in private mode. From here
// on every free is fenced against the answers' size records. A module that
// is loaded (dlopen) after threads have started enables it late: a free by a
// thread that has not synchronised with the loader may still skip the fence
// (layer (iii) only).
INTERFACE_ATTRIBUTE
void __tsan_lo_obj_private_enable() {
  atomic_store(&lo_obj_enabled, 1, memory_order_relaxed);
  atomic_store(&lo_obj_private_enabled, 1, memory_order_relaxed);
}

// Called from the constructor the pass emits in every module compiled with
// -tsan-lo-obj-spec. A thread fills a cache only after it has read the flag
// set (__tsan_lo_obj_held), so its own later unlocks and frees read it set too
// and clear what they must.
INTERFACE_ATTRIBUTE
void __tsan_lo_obj_enable() {
  atomic_store(&lo_obj_enabled, 1, memory_order_relaxed);
}

// G-EA (private directives): __tsan_lo_obj_held's answer, or "private": the
// owner's lock is held through a pointer (\p lock_is_ptr), that pointer is
// null, the directives' conditions hold (\p conds, \p nconds), and the
// calling thread allocated both the owner and \p root (LoObjPrivateOwnedBy).
// A null lock pointer, under the conditions, means the owner was never
// published (the spec's argument), so no other thread reaches its objects;
// the thread's lock state does not matter, and neither does ignore_sync.
INTERFACE_ATTRIBUTE
int __tsan_lo_obj_held_or_private(void *owner, uptr lock_off, int lock_is_ptr,
                                  const void *conds, uptr nconds, void *root,
                                  uptr lock_type_size) {
  if (!owner || LoObjLatched() || !LoObjEnabled())
    return 0;
  const uptr o = (uptr)owner;
  const uptr span = lock_is_ptr ? sizeof(uptr) : 1;
  if (!user_heap_contains(o, lock_off + span))
    return 0;
  if (lock_is_ptr && *(const uptr *)(o + lock_off) == 0) {
    if (!LoObjPrivateCondsHold((const LoObjPrivateCond *)conds, nconds))
      return 0;
    return LoObjPrivateOwnedBy(cur_thread(), o, (uptr)root, lock_type_size,
                               GET_CALLER_PC());
  }
  return __tsan_lo_obj_held(owner, lock_off, lock_is_ptr);
}
}  // extern "C"

// Called by the free paths (tsan_mman.cpp) for every freed block, after the
// block is freed.
void __tsan::LoObjPrivateOnFree(uptr p, uptr size) {
#if !SANITIZER_APPLE
  // Without G-EA a free costs one load. With it, the flag is set before any
  // thread starts, so every free is fenced, pairing with the fences in
  // LoObjPrivateOwnedBy and ReportLoObjPrivate.
  if (!atomic_load(&lo_obj_private_enabled, memory_order_relaxed))
    return;
  atomic_thread_fence(memory_order_seq_cst);
  const u32 n = atomic_load(&lo_obj_private_nsizes, memory_order_acquire);
  for (u32 i = 0; i < n; i++) {
    if (atomic_load(&lo_obj_private_sizes[i], memory_order_relaxed) != size)
      continue;
    __atomic_fetch_add(&__tsan_lo_obj_private_epoch, 1, __ATOMIC_RELEASE);
    SpinMutexLock l(&lo_obj_private_mu);
    for (uptr j = 0; j < lo_obj_private_nreported;)
      if (lo_obj_private_reported[j] == p)
        lo_obj_private_reported[j] =
            lo_obj_private_reported[--lo_obj_private_nreported];
      else
        j++;
    return;
  }
#else
  (void)p;
  (void)size;
#endif
}

