//===-- tsan_fd.cpp -------------------------------------------------------===//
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

#include "tsan_fd.h"

#include <sanitizer_common/sanitizer_atomic.h>

#include "tsan_interceptors.h"
#include "tsan_rtl.h"

namespace __tsan {

const int kTableSizeL1 = 1024;
const int kTableSizeL2 = 1024;
const int kTableSize = kTableSizeL1 * kTableSizeL2;

struct FdSync {
  atomic_uint64_t rc;
};

// The kernel's descriptor-number reuse (P-X86-FD as a run-time model): a call
// that returns number n is ordered after the free of n that preceded it, as
// the kernel's fd table orders the two. numsync is the number's sync object,
// released wherever the runtime sees n freed (FdClose, before the real call)
// and acquired wherever it sees n returned (init with fresh), so TSan does not
// report what the kernel orders. num_state says whether n's last free was seen
// with its release (kNumFreed), or not: an entry still open from a seen
// creation (kNumOpen), or freed where the release was ignored
// (kNumFreedUnreleased), means n was freed somewhere the runtime did not see.
enum : u8 { kNumNone, kNumOpen, kNumFreed, kNumFreedUnreleased };

struct FdDesc {
  FdSync *sync;
  // This is used to establish write -> epoll_wait synchronization
  // where epoll_wait receives notification about the write.
  atomic_uintptr_t aux_sync;  // FdSync*
  Tid creation_tid;
  StackID creation_stack;
  bool closed;
  u64 numsync;  // the number's sync object (its address)
  atomic_uint8_t num_state;
};

struct FdContext {
  atomic_uintptr_t tab[kTableSizeL1];
  // Addresses used for synchronization.
  FdSync globsync;
  FdSync filesync;
  FdSync socksync;
  u64 connectsync;
};

static FdContext fdctx;

// Numbers reused after a free the runtime did not see (UnseenFree).
static atomic_uint64_t unseen_frees;

static bool bogusfd(int fd) {
  // Apparently a bogus fd value.
  return fd < 0 || fd >= kTableSize;
}

static FdSync *allocsync(ThreadState *thr, uptr pc) {
  FdSync *s = (FdSync*)user_alloc_internal(thr, pc, sizeof(FdSync),
      kDefaultAlignment, false);
  atomic_store(&s->rc, 1, memory_order_relaxed);
  return s;
}

static FdSync *ref(FdSync *s) {
  if (s && atomic_load(&s->rc, memory_order_relaxed) != (u64)-1)
    atomic_fetch_add(&s->rc, 1, memory_order_relaxed);
  return s;
}

static void unref(ThreadState *thr, uptr pc, FdSync *s) {
  if (s && atomic_load(&s->rc, memory_order_relaxed) != (u64)-1) {
    if (atomic_fetch_sub(&s->rc, 1, memory_order_acq_rel) == 1) {
      CHECK_NE(s, &fdctx.globsync);
      CHECK_NE(s, &fdctx.filesync);
      CHECK_NE(s, &fdctx.socksync);
      user_free(thr, pc, s, false);
    }
  }
}

static FdDesc *fddesc(ThreadState *thr, uptr pc, int fd) {
  CHECK_GE(fd, 0);
  CHECK_LT(fd, kTableSize);
  atomic_uintptr_t *pl1 = &fdctx.tab[fd / kTableSizeL2];
  uptr l1 = atomic_load(pl1, memory_order_consume);
  if (l1 == 0) {
    uptr size = kTableSizeL2 * sizeof(FdDesc);
    // We need this to reside in user memory to properly catch races on it.
    void *p = user_alloc_internal(thr, pc, size, kDefaultAlignment, false);
    internal_memset(p, 0, size);
    MemoryResetRange(thr, (uptr)&fddesc, (uptr)p, size);
    if (atomic_compare_exchange_strong(pl1, &l1, (uptr)p, memory_order_acq_rel))
      l1 = (uptr)p;
    else
      user_free(thr, pc, p, false);
  }
  FdDesc *fds = reinterpret_cast<FdDesc *>(l1);
  return &fds[fd % kTableSizeL2];
}

// EVCONF's latch (a program global, set by a lend and never cleared: while set,
// every clone keeps its checks), present only if the program was built with an
// EVCONF spec.
extern "C" SANITIZER_WEAK_ATTRIBUTE int __tsan_evconf_latch;

// The model is on only in a program that contains EVCONF elisions, which
// define the latch: every other program keeps stock's descriptor model exactly
// (no reuse edge, no unseen-free report, and the creators and close_range
// interceptors added for the model do nothing). The general form of the
// premise (G1: within one file table, a free of n happens before any later call
// that returns n) is adopted only for those programs; adopting it everywhere is
// this function ignoring the latch. The model assumes one file table per
// process: once a thread takes a table of its own (unshare(CLONE_FILES),
// close_range with CLOSE_RANGE_UNSHARE), numbers in the two tables are
// unrelated, and the model turns off for the rest of the run (FdTablesSplit).
static atomic_uint8_t tables_split;
bool FdReuseModel() {
  return &__tsan_evconf_latch != nullptr && !atomic_load_relaxed(&tables_split);
}

// A number returned while its entry says its last free was not seen with a
// release: freed by a call the runtime does not intercept (syscall(SYS_close),
// io_uring, a close inside libc) or under ignore_sync. The reuse edge is
// missing, so nothing that rests on it may elide from here on: EVCONF's latch
// is set and the quiet mode latches off (cause fd-unseen-free). Each one is a
// report (a WARNING, and exit code 66; the first ten printed with stacks) and
// is counted (FdPrintStats, and the phase guard's stats line). Detection is
// evidence, not a certificate: an unseen free is found only when a seen
// creator returns the number next, and the paths that escape it are listed in
// the design note (fd-reuse-model.md). Numbers the runtime never saw created
// (state kNumNone: inherited, or opened by a call it does not intercept) are
// outside the model.
static void UnseenFree(ThreadState *thr, uptr pc, int fd) {
  __atomic_store_n(&__tsan_evconf_latch, 1, __ATOMIC_SEQ_CST);  // the model is on
  bool quiet = false;
#if !SANITIZER_GO
  quiet = PhaseLatchOffFdReuse(thr);
#endif
  // A report, so that a harness keying on WARNING lines or on the exit code
  // sees it (A64 M2); the first few are printed with their stacks.
  const u64 n = atomic_fetch_add(&unseen_frees, 1, memory_order_relaxed);
  ScopedErrorReportLock l;
  if (n < 10) {
    Printf("==================\nWARNING: ThreadSanitizer: descriptor reused "
           "after an unseen free (pid=%d)\n  Descriptor %d was returned again "
           "after a free the runtime did not see (syscall(SYS_close), io_uring, "
           "a close inside libc, or under ignore_sync); its reuse edge is not "
           "modelled. EVCONF's latch is set: its clones keep their checks.%s\n",
           (int)internal_getpid(), fd,
           quiet ? " The phase guard is off for the rest of the run." : "");
    PrintCurrentStack(thr, pc);
    Printf("==================\n");
  }
  ctx->nreported++;
}

// A thread took a file table of its own: the model's one table per process no
// longer holds, so the model turns off for good. Releases already made remain;
// no acquire follows, which only loses edges. EVCONF's latch is set and the
// quiet mode latches off, as at an unseen free, and it is a report.
void FdTablesSplit(ThreadState *thr, uptr pc, const char *how) {
  if (!FdReuseModel() || atomic_exchange(&tables_split, 1, memory_order_relaxed))
    return;
  __atomic_store_n(&__tsan_evconf_latch, 1, __ATOMIC_SEQ_CST);
  bool quiet = false;
#if !SANITIZER_GO
  quiet = PhaseLatchOffFdReuse(thr);
#endif
  ScopedErrorReportLock l;
  Printf("==================\nWARNING: ThreadSanitizer: descriptor tables split "
         "(pid=%d)\n  The process has more than one file table now (%s): "
         "the descriptor-reuse model is off for the rest of the run. EVCONF's "
         "latch is set: its clones keep their checks.%s\n",
         (int)internal_getpid(), how,
         quiet ? " The phase guard is off for the rest of the run." : "");
  PrintCurrentStack(thr, pc);
  Printf("==================\n");
  ctx->nreported++;
}

u64 FdUnseenFrees() { return atomic_load_relaxed(&unseen_frees); }
const char *FdReuseModelState() {
  return &__tsan_evconf_latch == nullptr ? "off"
         : atomic_load_relaxed(&tables_split) ? "split"
                                              : "on";
}

// Once per run in a program the model applies to (A64b M3): "on", or "split"
// after FdTablesSplit, with the unseen frees; an EVCONF run of record requires
// this line with "on" and 0. A program without EVCONF prints nothing here.
void FdPrintStats() {
  if (&__tsan_evconf_latch != nullptr)
    Printf("ThreadSanitizer: descriptor reuse model %s: %llu number(s) reused "
           "after a free the runtime did not see\n", FdReuseModelState(),
           FdUnseenFrees());
}

// A call returned fd as a new number: its last free must have been seen with
// its release.
static void CheckReuse(ThreadState *thr, uptr pc, FdDesc *d, int fd) {
  const u8 st = atomic_load_relaxed(&d->num_state);
  if (st == kNumOpen || st == kNumFreedUnreleased)
    UnseenFree(thr, pc, fd);
}

// pd must be already ref'ed. fresh: the call returned fd as a new number (every
// creator but connect and signalfd on an existing descriptor, which re-init an
// existing one). check: the unseen-free check runs here (FdDup runs it before
// its FdClose, or not at all for a target that may be open).
static void init(ThreadState *thr, uptr pc, int fd, FdSync *s,
    bool write = true, bool fresh = true, bool check = true) {
  FdDesc *d = fddesc(thr, pc, fd);
  if (fresh && FdReuseModel()) {
    if (check)
      CheckReuse(thr, pc, d, fd);
    // After the free of fd that preceded this call (P-X86-FD).
    Acquire(thr, pc, (uptr)&d->numsync);
    atomic_store_relaxed(&d->num_state, kNumOpen);
  }
  // As a matter of fact, we don't intercept all close calls.
  // See e.g. libc __res_iclose().
  if (d->sync) {
    unref(thr, pc, d->sync);
    d->sync = 0;
  }
  unref(thr, pc,
        reinterpret_cast<FdSync *>(
            atomic_load(&d->aux_sync, memory_order_relaxed)));
  atomic_store(&d->aux_sync, 0, memory_order_relaxed);
  if (flags()->io_sync == 0) {
    unref(thr, pc, s);
  } else if (flags()->io_sync == 1) {
    d->sync = s;
  } else if (flags()->io_sync == 2) {
    unref(thr, pc, s);
    d->sync = &fdctx.globsync;
  }
  d->creation_tid = thr->tid;
  d->creation_stack = CurrentStackId(thr, pc);
  d->closed = false;
  // This prevents false positives on fd_close_norace3.cpp test.
  // The mechanics of the false positive are not completely clear,
  // but it happens only if global reset is enabled (flush_memory_ms=1)
  // and may be related to lost writes during asynchronous MADV_DONTNEED.
  SlotLocker locker(thr);
  if (write) {
    // To catch races between fd usage and open.
    MemoryRangeImitateWrite(thr, pc, (uptr)d, 8);
  } else {
    // See the dup-related comment in FdClose.
    MemoryAccess(thr, pc, (uptr)d, 8, kAccessRead | kAccessSlotLocked);
  }
}

void FdInit() {
  atomic_store(&fdctx.globsync.rc, (u64)-1, memory_order_relaxed);
  atomic_store(&fdctx.filesync.rc, (u64)-1, memory_order_relaxed);
  atomic_store(&fdctx.socksync.rc, (u64)-1, memory_order_relaxed);
}

void FdOnFork(ThreadState *thr, uptr pc) {
  // On fork() we need to reset all fd's, because the child is going
  // close all them, and that will cause races between previous read/write
  // and the close.
  for (int l1 = 0; l1 < kTableSizeL1; l1++) {
    FdDesc *tab = (FdDesc*)atomic_load(&fdctx.tab[l1], memory_order_relaxed);
    if (tab == 0)
      break;
    for (int l2 = 0; l2 < kTableSizeL2; l2++) {
      FdDesc *d = &tab[l2];
      MemoryResetRange(thr, pc, (uptr)d, 8);
    }
  }
}

bool FdLocation(uptr addr, int *fd, Tid *tid, StackID *stack, bool *closed) {
  for (int l1 = 0; l1 < kTableSizeL1; l1++) {
    FdDesc *tab = (FdDesc*)atomic_load(&fdctx.tab[l1], memory_order_relaxed);
    if (tab == 0)
      break;
    if (addr >= (uptr)tab && addr < (uptr)(tab + kTableSizeL2)) {
      int l2 = (addr - (uptr)tab) / sizeof(FdDesc);
      FdDesc *d = &tab[l2];
      *fd = l1 * kTableSizeL1 + l2;
      *tid = d->creation_tid;
      *stack = d->creation_stack;
      *closed = d->closed;
      return true;
    }
  }
  return false;
}

void FdAcquire(ThreadState *thr, uptr pc, int fd) {
  if (bogusfd(fd))
    return;
  FdDesc *d = fddesc(thr, pc, fd);
  FdSync *s = d->sync;
  DPrintf("#%d: FdAcquire(%d) -> %p\n", thr->tid, fd, s);
  MemoryAccess(thr, pc, (uptr)d, 8, kAccessRead);
  if (s)
    Acquire(thr, pc, (uptr)s);
}

void FdRelease(ThreadState *thr, uptr pc, int fd) {
  if (bogusfd(fd))
    return;
  FdDesc *d = fddesc(thr, pc, fd);
  FdSync *s = d->sync;
  DPrintf("#%d: FdRelease(%d) -> %p\n", thr->tid, fd, s);
  MemoryAccess(thr, pc, (uptr)d, 8, kAccessRead);
  if (s)
    Release(thr, pc, (uptr)s);
  if (uptr aux_sync = atomic_load(&d->aux_sync, memory_order_acquire))
    Release(thr, pc, aux_sync);
}

void FdAccess(ThreadState *thr, uptr pc, int fd) {
  DPrintf("#%d: FdAccess(%d)\n", thr->tid, fd);
  if (bogusfd(fd))
    return;
  FdDesc *d = fddesc(thr, pc, fd);
  MemoryAccess(thr, pc, (uptr)d, 8, kAccessRead);
}

void FdClose(ThreadState *thr, uptr pc, int fd, bool write, bool model) {
  DPrintf("#%d: FdClose(%d)\n", thr->tid, fd);
  if (bogusfd(fd))
    return;
  FdDesc *d = fddesc(thr, pc, fd);
  {
    // Need to lock the slot to make MemoryAccess and MemoryResetRange atomic
    // with respect to global reset. See the comment in MemoryRangeFreed.
    SlotLocker locker(thr);
    if (!MustIgnoreInterceptor(thr)) {
      if (write) {
        // To catch races between fd usage and close.
        MemoryAccess(thr, pc, (uptr)d, 8,
                     kAccessWrite | kAccessCheckOnly | kAccessSlotLocked);
      } else {
        // This path is used only by dup2/dup3 calls.
        // We do read instead of write because there is a number of legitimate
        // cases where write would lead to false positives:
        // 1. Some software dups a closed pipe in place of a socket before
        // closing
        //    the socket (to prevent races actually).
        // 2. Some daemons dup /dev/null in place of stdin/stdout.
        // On the other hand we have not seen cases when write here catches real
        // bugs.
        MemoryAccess(thr, pc, (uptr)d, 8,
                     kAccessRead | kAccessCheckOnly | kAccessSlotLocked);
      }
    }
    // We need to clear it, because if we do not intercept any call out there
    // that creates fd, we will hit false postives.
    MemoryResetRange(thr, pc, (uptr)d, 8);
  }
  // Before the real call frees the number: whoever the kernel gives it to next
  // is ordered after this (P-X86-FD). Under ignore_sync the release does
  // nothing, and the state says so.
  if (model && FdReuseModel()) {
    Release(thr, pc, (uptr)&d->numsync);
    atomic_store_relaxed(&d->num_state,
                         thr->ignore_sync ? kNumFreedUnreleased : kNumFreed);
  }
  unref(thr, pc, d->sync);
  d->sync = 0;
  unref(thr, pc,
        reinterpret_cast<FdSync *>(
            atomic_load(&d->aux_sync, memory_order_relaxed)));
  atomic_store(&d->aux_sync, 0, memory_order_relaxed);
  d->closed = true;
  d->creation_tid = thr->tid;
  d->creation_stack = CurrentStackId(thr, pc);
}

// close_range and closefrom: every number in [first, last] the runtime knows as
// open from a seen creation is freed as by close. Numbers in any other state
// get no release: one never seen, or freed and not seen created since, may not
// be open at all (closefrom(3) at start-up over numbers nobody opened), and a
// release there would order the caller before every later creator of the
// number, an edge the kernel does not give. An instance created unseen and
// freed here thus loses its edge (stock's behaviour), undetected (A64 L2).
void FdCloseRange(ThreadState *thr, uptr pc, u64 first, u64 last) {
  if (!FdReuseModel())
    return;  // stock does not intercept close_range or closefrom
  if (last >= (u64)kTableSize)
    last = kTableSize - 1;
  for (u64 fd = first; fd <= last;) {
    if (!atomic_load(&fdctx.tab[fd / kTableSizeL2], memory_order_consume)) {
      fd = (fd / kTableSizeL2 + 1) * kTableSizeL2;
      continue;
    }
    FdDesc *d = fddesc(thr, pc, (int)fd);
    const u8 st = atomic_load_relaxed(&d->num_state);
    if (st == kNumOpen)
      FdClose(thr, pc, (int)fd);
    fd++;
  }
}

void FdFileCreate(ThreadState *thr, uptr pc, int fd) {
  DPrintf("#%d: FdFileCreate(%d)\n", thr->tid, fd);
  if (bogusfd(fd))
    return;
  init(thr, pc, fd, &fdctx.filesync);
}

void FdDup(ThreadState *thr, uptr pc, int oldfd, int newfd, bool write) {
  DPrintf("#%d: FdDup(%d, %d)\n", thr->tid, oldfd, newfd);
  if (bogusfd(oldfd) || bogusfd(newfd))
    return;
  // Ignore the case when user dups not yet connected socket.
  FdDesc *od = fddesc(thr, pc, oldfd);
  MemoryAccess(thr, pc, (uptr)od, 8, kAccessRead);
  // dup and fcntl(F_DUPFD) (write) return a free number: check its last free
  // before FdClose marks it freed here. dup2 and dup3 may replace an open
  // target, which FdClose frees.
  if (write && FdReuseModel())
    CheckReuse(thr, pc, fddesc(thr, pc, newfd), newfd);
  FdClose(thr, pc, newfd, write);
  // Checked above or not at all: under ignore_sync FdClose leaves the state
  // freed without a release, which init's check would report (A64b L2).
  init(thr, pc, newfd, ref(od->sync), write, /*fresh=*/true, /*check=*/false);
}

void FdPipeCreate(ThreadState *thr, uptr pc, int rfd, int wfd) {
  DPrintf("#%d: FdCreatePipe(%d, %d)\n", thr->tid, rfd, wfd);
  FdSync *s = allocsync(thr, pc);
  init(thr, pc, rfd, ref(s));
  init(thr, pc, wfd, ref(s));
  unref(thr, pc, s);
}

void FdEventCreate(ThreadState *thr, uptr pc, int fd) {
  DPrintf("#%d: FdEventCreate(%d)\n", thr->tid, fd);
  if (bogusfd(fd))
    return;
  init(thr, pc, fd, allocsync(thr, pc));
}

// A new number from a creator stock does not intercept (openat and the
// fortified opens, memfd_create, timerfd_create, fcntl's F_DUPFD): the model's
// part of init only. Stock's fields (the I/O sync object, the creation, the
// imitated write) stay as stock leaves them: giving these numbers the global
// filesync or the old descriptor's sync would order I/O on unrelated
// descriptors (A64b H1).
void FdNumberCreated(ThreadState *thr, uptr pc, int fd) {
  if (bogusfd(fd) || !FdReuseModel())
    return;
  FdDesc *d = fddesc(thr, pc, fd);
  CheckReuse(thr, pc, d, fd);
  Acquire(thr, pc, (uptr)&d->numsync);
  atomic_store_relaxed(&d->num_state, kNumOpen);
}

// fresh: false for signalfd on an existing descriptor, which modifies it.
void FdSignalCreate(ThreadState *thr, uptr pc, int fd, bool fresh) {
  DPrintf("#%d: FdSignalCreate(%d)\n", thr->tid, fd);
  if (bogusfd(fd))
    return;
  init(thr, pc, fd, 0, true, fresh);
}

void FdInotifyCreate(ThreadState *thr, uptr pc, int fd) {
  DPrintf("#%d: FdInotifyCreate(%d)\n", thr->tid, fd);
  if (bogusfd(fd))
    return;
  init(thr, pc, fd, 0);
}

void FdPollCreate(ThreadState *thr, uptr pc, int fd) {
  DPrintf("#%d: FdPollCreate(%d)\n", thr->tid, fd);
  if (bogusfd(fd))
    return;
  init(thr, pc, fd, allocsync(thr, pc));
}

void FdPollAdd(ThreadState *thr, uptr pc, int epfd, int fd) {
  DPrintf("#%d: FdPollAdd(%d, %d)\n", thr->tid, epfd, fd);
  if (bogusfd(epfd) || bogusfd(fd))
    return;
  FdDesc *d = fddesc(thr, pc, fd);
  // Associate fd with epoll fd only once.
  // While an fd can be associated with multiple epolls at the same time,
  // or with different epolls during different phases of lifetime,
  // synchronization semantics (and examples) of this are unclear.
  // So we don't support this for now.
  // If we change the association, it will also create lifetime management
  // problem for FdRelease which accesses the aux_sync.
  if (atomic_load(&d->aux_sync, memory_order_relaxed))
    return;
  FdDesc *epd = fddesc(thr, pc, epfd);
  FdSync *s = epd->sync;
  if (!s)
    return;
  uptr cmp = 0;
  if (atomic_compare_exchange_strong(
          &d->aux_sync, &cmp, reinterpret_cast<uptr>(s), memory_order_release))
    ref(s);
}

void FdSocketCreate(ThreadState *thr, uptr pc, int fd) {
  DPrintf("#%d: FdSocketCreate(%d)\n", thr->tid, fd);
  if (bogusfd(fd))
    return;
  // It can be a UDP socket.
  init(thr, pc, fd, &fdctx.socksync);
}

void FdSocketAccept(ThreadState *thr, uptr pc, int fd, int newfd) {
  DPrintf("#%d: FdSocketAccept(%d, %d)\n", thr->tid, fd, newfd);
  if (bogusfd(fd))
    return;
  // Synchronize connect->accept.
  Acquire(thr, pc, (uptr)&fdctx.connectsync);
  init(thr, pc, newfd, &fdctx.socksync);
}

void FdSocketConnecting(ThreadState *thr, uptr pc, int fd) {
  DPrintf("#%d: FdSocketConnecting(%d)\n", thr->tid, fd);
  if (bogusfd(fd))
    return;
  // Synchronize connect->accept.
  Release(thr, pc, (uptr)&fdctx.connectsync);
}

void FdSocketConnect(ThreadState *thr, uptr pc, int fd) {
  DPrintf("#%d: FdSocketConnect(%d)\n", thr->tid, fd);
  if (bogusfd(fd))
    return;
  init(thr, pc, fd, &fdctx.socksync, true, /*fresh=*/false);  // fd is not new
}

uptr File2addr(const char *path) {
  (void)path;
  static u64 addr;
  return (uptr)&addr;
}

uptr Dir2addr(const char *path) {
  (void)path;
  static u64 addr;
  return (uptr)&addr;
}

}  //  namespace __tsan
