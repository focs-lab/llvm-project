//===-- tsan_rtl_access.cpp -----------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file is a part of ThreadSanitizer (TSan), a race detector.
//
// Definitions of memory access and function entry/exit entry points.
//===----------------------------------------------------------------------===//

#include "sanitizer_common/sanitizer_ptrauth.h"
#include "tsan_rtl.h"
#if TSAN_REX_FILTER
#include "tsan_filter.h"
#endif

namespace __tsan {

// The ignore branch of the access paths: an ignored access returns, but a
// quiet thread's trap (quiet mode, tsan_phase.cpp) goes on to record it.
// may_stay: an atomic or interceptor access, which keeps the thread quiet if
// it lies inside a registered object.
#if !SANITIZER_GO
#  define PHASE_IGNORED(thr, addr, size, may_stay) \
    (!PhaseTrap(thr, pc, addr, size, may_stay))
#else
#  define PHASE_IGNORED(thr, addr, size, may_stay) true
#endif

// The slow side of the access paths' one-mask test (FastState::SkipsAccesses:
// the ignore bit or the single bit, one test of the word already in a
// register). With the phase guard either bit can mean something else: the
// ignore bit a quiet thread's trap, which PhaseTrap records; the single bit
// the main thread's phase skip (SetPhaseSkip), which only compiled code obeys,
// dynstc_single being clear. True if the access is skipped; otherwise
// fast_state is the word to check it with, its single bit cleared, so the
// paths' Shadow::KeepSingle words stay right.
ALWAYS_INLINE bool SkippedAfterMask(ThreadState* thr, uptr pc, uptr addr,
                                    uptr size, bool may_stay,
                                    FastState& fast_state) {
#if SANITIZER_GO
  return true;  // Go sets only the ignore bit
#else
  if (fast_state.GetIgnoreBit()) {
    if (PHASE_IGNORED(thr, addr, size, may_stay))
      return true;
    // Recorded. A trap that keeps the thread quiet leaves the ignore bit in
    // thr->fast_state (the trap stays armed), but the word must not carry it:
    // bit 31 is the shadow's is_atomic, and a range inside a registered
    // object recorded as atomic hides its race with another thread's atomic
    // (A47a M1). An atomic access keeps is_atomic from its type.
    fast_state = thr->fast_state;
    fast_state.ClearIgnoreBit();
  }
  if (thr->dynstc_single)  // see ThreadState::dynstc_single
    return true;
  fast_state.SetSingleBit(false);
  return false;
#endif
}

ALWAYS_INLINE USED bool TryTraceMemoryAccess(ThreadState* thr, uptr pc,
                                             uptr addr, uptr size,
                                             AccessType typ) {
  DCHECK(size == 1 || size == 2 || size == 4 || size == 8);
  if (!kCollectHistory)
    return true;
  EventAccess* ev;
  if (UNLIKELY(!TraceAcquire(thr, &ev)))
    return false;
  u64 size_log = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
  uptr pc_delta = pc - thr->trace_prev_pc + (1 << (EventAccess::kPCBits - 1));
  thr->trace_prev_pc = pc;
  if (LIKELY(pc_delta < (1 << EventAccess::kPCBits))) {
    ev->is_access = 1;
    ev->is_read = !!(typ & kAccessRead);
    ev->is_atomic = !!(typ & kAccessAtomic);
    ev->size_log = size_log;
    ev->pc_delta = pc_delta;
    DCHECK_EQ(ev->pc_delta, pc_delta);
    ev->addr = CompressAddr(addr);
    TraceRelease(thr, ev);
    return true;
  }
  auto* evex = reinterpret_cast<EventAccessExt*>(ev);
  evex->is_access = 0;
  evex->is_func = 0;
  evex->type = EventType::kAccessExt;
  evex->is_read = !!(typ & kAccessRead);
  evex->is_atomic = !!(typ & kAccessAtomic);
  evex->size_log = size_log;
  // Note: this is important, see comment in EventAccessExt.
  evex->_ = 0;
  evex->addr = CompressAddr(addr);
  evex->pc = pc;
  TraceRelease(thr, evex);
  return true;
}

ALWAYS_INLINE
bool TryTraceMemoryAccessRange(ThreadState* thr, uptr pc, uptr addr, uptr size,
                               AccessType typ) {
  if (!kCollectHistory)
    return true;
  EventAccessRange* ev;
  if (UNLIKELY(!TraceAcquire(thr, &ev)))
    return false;
  thr->trace_prev_pc = pc;
  ev->is_access = 0;
  ev->is_func = 0;
  ev->type = EventType::kAccessRange;
  ev->is_read = !!(typ & kAccessRead);
  ev->is_free = !!(typ & kAccessFree);
  ev->size_lo = size;
  ev->pc = CompressAddr(pc);
  ev->addr = CompressAddr(addr);
  ev->size_hi = size >> EventAccessRange::kSizeLoBits;
  TraceRelease(thr, ev);
  return true;
}

void TraceMemoryAccessRange(ThreadState* thr, uptr pc, uptr addr, uptr size,
                            AccessType typ) {
  if (LIKELY(TryTraceMemoryAccessRange(thr, pc, addr, size, typ)))
    return;
  TraceSwitchPart(thr);
  UNUSED bool res = TryTraceMemoryAccessRange(thr, pc, addr, size, typ);
  DCHECK(res);
}

void TraceFunc(ThreadState* thr, uptr pc) {
  if (LIKELY(TryTraceFunc(thr, pc)))
    return;
  TraceSwitchPart(thr);
  UNUSED bool res = TryTraceFunc(thr, pc);
  DCHECK(res);
}

NOINLINE void TraceRestartFuncEntry(ThreadState* thr, uptr pc) {
  TraceSwitchPart(thr);
  FuncEntry(thr, pc);
}

NOINLINE void TraceRestartFuncExit(ThreadState* thr) {
  TraceSwitchPart(thr);
  FuncExit(thr);
}

void TraceMutexLock(ThreadState* thr, EventType type, uptr pc, uptr addr,
                    StackID stk) {
  DCHECK(type == EventType::kLock || type == EventType::kRLock);
  if (!kCollectHistory)
    return;
  EventLock ev;
  ev.is_access = 0;
  ev.is_func = 0;
  ev.type = type;
  ev.pc = CompressAddr(pc);
  ev.stack_lo = stk;
  ev.stack_hi = stk >> EventLock::kStackIDLoBits;
  ev._ = 0;
  ev.addr = CompressAddr(addr);
  TraceEvent(thr, ev);
}

void TraceMutexUnlock(ThreadState* thr, uptr addr) {
  if (!kCollectHistory)
    return;
  EventUnlock ev;
  ev.is_access = 0;
  ev.is_func = 0;
  ev.type = EventType::kUnlock;
  ev._ = 0;
  ev.addr = CompressAddr(addr);
  TraceEvent(thr, ev);
}

void TraceTime(ThreadState* thr) {
  if (!kCollectHistory)
    return;
  FastState fast_state = thr->fast_state;
  EventTime ev;
  ev.is_access = 0;
  ev.is_func = 0;
  ev.type = EventType::kTime;
  ev.sid = static_cast<u64>(fast_state.sid());
  ev.epoch = static_cast<u64>(fast_state.epoch());
  ev._ = 0;
  TraceEvent(thr, ev);
}

NOINLINE void DoReportRace(ThreadState* thr, RawShadow* shadow_mem, Shadow cur,
                           Shadow old,
                           AccessType typ) SANITIZER_NO_THREAD_SAFETY_ANALYSIS {
  // For the free shadow markers the first element (that contains kFreeSid)
  // triggers the race, but the second element contains info about the freeing
  // thread, take it.
  if (old.sid() == kFreeSid)
    old = Shadow(LoadShadow(&shadow_mem[1]));
  // This prevents trapping on this address in future.
  for (uptr i = 0; i < kShadowCnt; i++)
    StoreShadow(&shadow_mem[i], i == 0 ? Shadow::kRodata : Shadow::kEmpty);
  // See the comment in MemoryRangeFreed as to why the slot is locked
  // for free memory accesses. ReportRace must not be called with
  // the slot locked because of the fork. But MemoryRangeFreed is not
  // called during fork because fork sets ignore_reads_and_writes,
  // so simply unlocking the slot should be fine.
  if (typ & kAccessSlotLocked)
    SlotUnlock(thr);
  ReportRace(thr, shadow_mem, cur, Shadow(old), typ);
  if (typ & kAccessSlotLocked)
    SlotLock(thr);
}

#if TSAN_EVICTION_STATS
// Shadow-cell eviction counters (COMPILER_RT_TSAN_EVICTION_STATS). Called
// only on the slow path where no slot was empty or rewritable. "Concurrent
// foreign": the overwritten access belongs to another thread and the current
// thread's clock does not cover it, so it could still have raced with a
// later conflicting access. The atomic reads the mutex interceptors issue on
// the mutex word are the bulk of these in lock-heavy code and can only race
// with a plain access to the mutex itself; the "plain" subset excludes them.
//
// The counters are per thread and plain (ThreadState; handed to Context when
// the thread finishes): a shared counter was a lock-prefixed increment on one
// cache line at every eviction, and the out-of-line call it sat in cost every
// access callback a callee-saved prologue on the path that evicts nothing.
// Only the rare work -- the per-granule watch and the trace line -- is out of
// line, and it is the last thing on the path.
// preserve_most: the callee saves every register the caller might hold, so
// the access callbacks this is inlined into need no callee-saved prologue
// for the sake of this call.
static NOINLINE __attribute__((preserve_most)) void NoteEvictionSlow(
    ThreadState* thr, RawShadow* shadow_mem, Shadow old, Shadow cur) {
  // Watched granules: the application address of this shadow cell.
  int w = -1;
  const uptr app = ShadowToMem(shadow_mem) & ~(uptr)7;
  for (int i = 0; i < ctx->evict_watch_n; i++)
    if (ctx->evict_watch_addr[i] == app) {
      w = i;
      atomic_fetch_add(&ctx->evict_watch_total[i], 1, memory_order_relaxed);
      break;
    }
  if (old.sid() == cur.sid() || thr->clock.Get(old.sid()) >= old.epoch())
    return;
  const bool atomic = old.IsAtomic();
  if (w >= 0) {
    atomic_fetch_add(&ctx->evict_watch_foreign[w], 1, memory_order_relaxed);
    if (!atomic)
      atomic_fetch_add(&ctx->evict_watch_plain[w], 1, memory_order_relaxed);
  }
  if (flags()->trace_evictions)
    Printf("ThreadSanitizer: evicted concurrent %s %s at %p "
           "(tid=%d clock[%d]=%d; evicted sid=%d epoch=%d)\n",
           atomic ? "atomic" : "plain",
           old.IsRead() ? "read" : "write",
           (void*)ShadowToMem(shadow_mem), thr->tid,
           static_cast<int>(old.sid()),
           static_cast<int>(thr->clock.Get(old.sid())),
           static_cast<int>(old.sid()), static_cast<int>(old.epoch()));
}

ALWAYS_INLINE void NoteEviction(ThreadState* thr, RawShadow* shadow_mem,
                                Shadow old, Shadow cur) {
  thr->evict_total++;
  if (old.sid() != cur.sid() && thr->clock.Get(old.sid()) < old.epoch()) {
    thr->evict_concurrent_foreign++;
    if (!old.IsAtomic())
      thr->evict_concurrent_foreign_plain++;
  }
  if (UNLIKELY(ctx->evict_slow))
    NoteEvictionSlow(thr, shadow_mem, old, cur);
}
#endif

// A race report leaves the granule [kRodata, empty, empty, empty] and stores
// nothing of the access that raced. kAccessKeepOnRace marks a check that
// stands for several of the program's accesses: a merged group, or a granule
// of a loop range. Checked one by one, the accesses after the one that raced
// would be stored, so a later race on one of them is still reported; the one
// wider check stores the record anyway, in the first free cell after the
// marker (audit A26, H2). Other threads may have filled the granule while the
// report ran; the record then evicts a cell chosen by the trace position, as
// CheckRaces does, but never cell 0 (the marker, or a freed granule's
// FreedMarker) nor a freed granule's cell 1, the freeing thread's record
// (audit A38, F6).
ALWAYS_INLINE void StoreAfterRace(ThreadState* thr, RawShadow* shadow_mem,
                                  Shadow cur) {
  for (uptr i = 1; i < kShadowCnt; i++) {
    if (LoadShadow(&shadow_mem[i]) == Shadow::kEmpty) {
      StoreShadow(&shadow_mem[i], cur.raw());
      return;
    }
  }
  const uptr first =
      Shadow(LoadShadow(&shadow_mem[0])).sid() == kFreeSid ? 2 : 1;
  const uptr index =
      first + atomic_load_relaxed(&thr->trace_pos) / sizeof(Event) %
                  (kShadowCnt - first);
  StoreShadow(&shadow_mem[index], cur.raw());
}

#if !TSAN_VECTORIZE
ALWAYS_INLINE
bool ContainsSameAccess(RawShadow* s, Shadow cur, int unused0, int unused1,
                        AccessType typ) {
  for (uptr i = 0; i < kShadowCnt; i++) {
    auto old = LoadShadow(&s[i]);
    if (!(typ & kAccessRead)) {
      if (old == cur.raw())
        return true;
      continue;
    }
    auto masked = static_cast<RawShadow>(static_cast<u32>(old) |
                                         static_cast<u32>(Shadow::kRodata));
    if (masked == cur.raw())
      return true;
    if (!(typ & kAccessNoRodata) && !SANITIZER_GO) {
      if (old == Shadow::kRodata)
        return true;
    }
  }
  return false;
}

ALWAYS_INLINE
bool CheckRaces(ThreadState* thr, RawShadow* shadow_mem, Shadow cur,
                int unused0, int unused1, AccessType typ) {
  bool stored = false;
  for (uptr idx = 0; idx < kShadowCnt; idx++) {
    RawShadow* sp = &shadow_mem[idx];
    Shadow old(LoadShadow(sp));
    if (LIKELY(old.raw() == Shadow::kEmpty)) {
      if (!(typ & kAccessCheckOnly) && !stored)
        StoreShadow(sp, cur.raw());
      return false;
    }
    if (LIKELY(!(cur.access() & old.access())))
      continue;
    if (LIKELY(cur.sid() == old.sid())) {
      if (!(typ & kAccessCheckOnly) &&
          LIKELY(cur.access() == old.access() && old.IsRWWeakerOrEqual(typ))) {
        StoreShadow(sp, cur.raw());
        stored = true;
      }
      continue;
    }
    if (LIKELY(old.IsBothReadsOrAtomic(typ)))
      continue;
    if (LIKELY(thr->clock.Get(old.sid()) >= old.epoch()))
      continue;
    DoReportRace(thr, shadow_mem, cur, old, typ);
    if (typ & kAccessKeepOnRace)
      StoreAfterRace(thr, shadow_mem, cur);
    return true;
  }
  // We did not find any races and had already stored
  // the current access info, so we are done.
  if (LIKELY(stored))
    return false;
  // Choose a random candidate slot and replace it.
  uptr index =
      atomic_load_relaxed(&thr->trace_pos) / sizeof(Event) % kShadowCnt;
#if TSAN_EVICTION_STATS
  Shadow old(LoadShadow(&shadow_mem[index]));
#endif
  StoreShadow(&shadow_mem[index], cur.raw());
#if TSAN_EVICTION_STATS
  NoteEviction(thr, shadow_mem, old, cur);
#endif
  return false;
}

#  define LOAD_CURRENT_SHADOW(cur, shadow_mem) UNUSED int access = 0, shadow = 0

#else /* !TSAN_VECTORIZE */

ALWAYS_INLINE
bool ContainsSameAccess(RawShadow* unused0, Shadow unused1, m128 shadow,
                        m128 access, AccessType typ) {
  // Note: we could check if there is a larger access of the same type,
  // e.g. we just allocated/memset-ed a block (so it contains 8 byte writes)
  // and now do smaller reads/writes, these can also be considered as "same
  // access". However, it will make the check more expensive, so it's unclear
  // if it's worth it. But this would conserve trace space, so it's useful
  // besides potential speed up.
  if (!(typ & kAccessRead)) {
    const m128 same = _mm_cmpeq_epi32(shadow, access);
    return _mm_movemask_epi8(same);
  }
  // For reads we need to reset read bit in the shadow,
  // because we need to match read with both reads and writes.
  // Shadow::kRodata has only read bit set, so it does what we want.
  // We also abuse it for rodata check to save few cycles
  // since we already loaded Shadow::kRodata into a register.
  // Reads from rodata can't race.
  // Measurements show that they can be 10-20% of all memory accesses.
  // Shadow::kRodata has epoch 0 which cannot appear in shadow normally
  // (thread epochs start from 1). So the same read bit mask
  // serves as rodata indicator.
  const m128 read_mask = _mm_set1_epi32(static_cast<u32>(Shadow::kRodata));
  const m128 masked_shadow = _mm_or_si128(shadow, read_mask);
  m128 same = _mm_cmpeq_epi32(masked_shadow, access);
  // Range memory accesses check Shadow::kRodata before calling this,
  // Shadow::kRodatas is not possible for free memory access
  // and Go does not use Shadow::kRodata.
  if (!(typ & kAccessNoRodata) && !SANITIZER_GO) {
    const m128 ro = _mm_cmpeq_epi32(shadow, read_mask);
    same = _mm_or_si128(ro, same);
  }
  return _mm_movemask_epi8(same);
}

NOINLINE void DoReportRaceV(ThreadState* thr, RawShadow* shadow_mem, Shadow cur,
                            u32 race_mask, m128 shadow, AccessType typ) {
  // race_mask points which of the shadow elements raced with the current
  // access. Extract that element.
  CHECK_NE(race_mask, 0);
  u32 old;
  // Note: _mm_extract_epi32 index must be a constant value.
  switch (__builtin_ffs(race_mask) / 4) {
    case 0:
      old = _mm_extract_epi32(shadow, 0);
      break;
    case 1:
      old = _mm_extract_epi32(shadow, 1);
      break;
    case 2:
      old = _mm_extract_epi32(shadow, 2);
      break;
    case 3:
      old = _mm_extract_epi32(shadow, 3);
      break;
  }
  Shadow prev(static_cast<RawShadow>(old));
  // For the free shadow markers the first element (that contains kFreeSid)
  // triggers the race, but the second element contains info about the freeing
  // thread, take it.
  if (prev.sid() == kFreeSid)
    prev = Shadow(static_cast<RawShadow>(_mm_extract_epi32(shadow, 1)));
  DoReportRace(thr, shadow_mem, cur, prev, typ);
}

ALWAYS_INLINE
bool CheckRaces(ThreadState* thr, RawShadow* shadow_mem, Shadow cur,
                m128 shadow, m128 access, AccessType typ) {
  // Note: empty/zero slots don't intersect with any access.
  const m128 zero = _mm_setzero_si128();
  const m128 mask_access = _mm_set1_epi32(0x000000ff);
  const m128 mask_sid = _mm_set1_epi32(0x0000ff00);
  const m128 mask_read_atomic = _mm_set1_epi32(0xc0000000);
  const m128 access_and = _mm_and_si128(access, shadow);
  const m128 access_xor = _mm_xor_si128(access, shadow);
  const m128 intersect = _mm_and_si128(access_and, mask_access);
  const m128 not_intersect = _mm_cmpeq_epi32(intersect, zero);
  const m128 not_same_sid = _mm_and_si128(access_xor, mask_sid);
  const m128 same_sid = _mm_cmpeq_epi32(not_same_sid, zero);
  const m128 both_read_or_atomic = _mm_and_si128(access_and, mask_read_atomic);
  const m128 no_race =
      _mm_or_si128(_mm_or_si128(not_intersect, same_sid), both_read_or_atomic);
  const int race_mask = _mm_movemask_epi8(_mm_cmpeq_epi32(no_race, zero));
  if (UNLIKELY(race_mask))
    goto SHARED;

STORE : {
  if (typ & kAccessCheckOnly)
    return false;
  // We could also replace different sid's if access is the same,
  // rw weaker and happens before. However, just checking access below
  // is not enough because we also need to check that !both_read_or_atomic
  // (reads from different sids can be concurrent).
  // Theoretically we could replace smaller accesses with larger accesses,
  // but it's unclear if it's worth doing.
  const m128 mask_access_sid = _mm_set1_epi32(0x0000ffff);
  const m128 not_same_sid_access = _mm_and_si128(access_xor, mask_access_sid);
  const m128 same_sid_access = _mm_cmpeq_epi32(not_same_sid_access, zero);
  const m128 access_read_atomic =
      _mm_set1_epi32((typ & (kAccessRead | kAccessAtomic)) << 30);
  const m128 rw_weaker =
      _mm_cmpeq_epi32(_mm_max_epu32(shadow, access_read_atomic), shadow);
  const m128 rewrite = _mm_and_si128(same_sid_access, rw_weaker);
  const int rewrite_mask = _mm_movemask_epi8(rewrite);
  int index = __builtin_ffs(rewrite_mask);
  if (UNLIKELY(index == 0)) {
    const m128 empty = _mm_cmpeq_epi32(shadow, zero);
    const int empty_mask = _mm_movemask_epi8(empty);
    index = __builtin_ffs(empty_mask);
#if TSAN_EVICTION_STATS
    if (UNLIKELY(index == 0)) {
      index = (atomic_load_relaxed(&thr->trace_pos) / 2) % 16;
      Shadow old(LoadShadow(&shadow_mem[index / 4]));
      StoreShadow(&shadow_mem[index / 4], cur.raw());
      NoteEviction(thr, shadow_mem, old, cur);
      return false;
    }
#else
    if (UNLIKELY(index == 0))
      index = (atomic_load_relaxed(&thr->trace_pos) / 2) % 16;
#endif
  }
  StoreShadow(&shadow_mem[index / 4], cur.raw());
  // We could zero other slots determined by rewrite_mask.
  // That would help other threads to evict better slots,
  // but it's unclear if it's worth it.
  return false;
}

SHARED:
  m128 thread_epochs = _mm_set1_epi32(0x7fffffff);
  // Need to unwind this because _mm_extract_epi8/_mm_insert_epi32
  // indexes must be constants.
#  define LOAD_EPOCH(idx)                                                     \
    if (LIKELY(race_mask & (1 << (idx * 4)))) {                               \
      u8 sid = _mm_extract_epi8(shadow, idx * 4 + 1);                         \
      u16 epoch = static_cast<u16>(thr->clock.Get(static_cast<Sid>(sid)));    \
      thread_epochs = _mm_insert_epi32(thread_epochs, u32(epoch) << 16, idx); \
    }
  LOAD_EPOCH(0);
  LOAD_EPOCH(1);
  LOAD_EPOCH(2);
  LOAD_EPOCH(3);
#  undef LOAD_EPOCH
  const m128 mask_epoch = _mm_set1_epi32(0x3fff0000);
  const m128 shadow_epochs = _mm_and_si128(shadow, mask_epoch);
  const m128 concurrent = _mm_cmplt_epi32(thread_epochs, shadow_epochs);
  const int concurrent_mask = _mm_movemask_epi8(concurrent);
  if (LIKELY(concurrent_mask == 0))
    goto STORE;

  DoReportRaceV(thr, shadow_mem, cur, concurrent_mask, shadow, typ);
  if (typ & kAccessKeepOnRace)
    StoreAfterRace(thr, shadow_mem, cur);
  return true;
}

#  define LOAD_CURRENT_SHADOW(cur, shadow_mem)                         \
    const m128 access = _mm_set1_epi32(static_cast<u32>((cur).raw())); \
    const m128 shadow = _mm_load_si128(reinterpret_cast<m128*>(shadow_mem))
#endif

char* DumpShadow(char* buf, RawShadow raw) {
  if (raw == Shadow::kEmpty) {
    internal_snprintf(buf, 64, "0");
    return buf;
  }
  Shadow s(raw);
  AccessType typ;
  s.GetAccess(nullptr, nullptr, &typ);
  internal_snprintf(buf, 64, "{tid=%u@%u access=0x%x typ=%x}",
                    static_cast<u32>(s.sid()), static_cast<u32>(s.epoch()),
                    s.access(), static_cast<u32>(typ));
  return buf;
}

// TryTrace* and TraceRestart* functions allow to turn memory access and func
// entry/exit callbacks into leaf functions with all associated performance
// benefits. These hottest callbacks do only 2 slow path calls: report a race
// and trace part switching. Race reporting is easy to turn into a tail call, we
// just always return from the runtime after reporting a race. But trace part
// switching is harder because it needs to be in the middle of callbacks. To
// turn it into a tail call we immidiately return after TraceRestart* functions,
// but TraceRestart* functions themselves recurse into the callback after
// switching trace part. As the result the hottest callbacks contain only tail
// calls, which effectively makes them leaf functions (can use all registers,
// no frame setup, etc).
#if !SANITIZER_GO
NOINLINE void PhaseMemoryAccess(ThreadState* thr, uptr pc, uptr addr,
                                uptr size, AccessType typ);
#endif

NOINLINE void TraceRestartMemoryAccess(ThreadState* thr, uptr pc, uptr addr,
                                       uptr size, AccessType typ) {
  TraceSwitchPart(thr);
  MemoryAccess(thr, pc, addr, size, typ);
}

ALWAYS_INLINE USED void MemoryAccess(ThreadState* thr, uptr pc, uptr addr,
                                     uptr size, AccessType typ) {
#if TSAN_REX_FILTER
  // First, try to filter-out the memory access
  if (g_filter && ((typ == kAccessRead) || (typ == kAccessWrite)) &&
      g_filter->CheckRedundancy(pc, addr, typ == kAccessWrite, thr))
    return;
#endif

  RawShadow* shadow_mem = MemToShadow(addr);
  UNUSED char memBuf[4][64];
  DPrintf2("#%d: Access: %d@%d %p/%zd typ=0x%x {%s, %s, %s, %s}\n", thr->tid,
           static_cast<int>(thr->fast_state.sid()),
           static_cast<int>(thr->fast_state.epoch()), (void*)addr, size,
           static_cast<int>(typ), DumpShadow(memBuf[0], shadow_mem[0]),
           DumpShadow(memBuf[1], shadow_mem[1]),
           DumpShadow(memBuf[2], shadow_mem[2]),
           DumpShadow(memBuf[3], shadow_mem[3]));

  FastState fast_state = thr->fast_state;
#if !SANITIZER_GO
  // R3: a phase entry tests the single bit (dynstc_single || phase_skip) on
  // the fast state it has just loaded, before the hit test, and skips the
  // access on it, as compiled code built with
  // -tsan-inline-hit-test-skip-single=fs does inline. The compiler calls a
  // phase entry only where that inline test would skip (emitCheck's
  // fallback), so every other access keeps a plain entry, which checks it
  // while the main thread skips. typ is a constant in every entry: the test
  // exists only in the phase entries.
  if (typ & kAccessPhaseSkip) {
    if (UNLIKELY(fast_state.GetSingleBit()))
      return;
    typ &= ~kAccessPhaseSkip;
  }
#endif
  // The hit test first, as in a runtime without the phase guard, on a word
  // without the ignore and single bits: the ignore bit doubles as the word's
  // is_atomic and the single bit as its is_read, so a word that kept them
  // could equal an atomic or a read record and bypass a quiet thread's trap
  // or the main thread's check (A47a M1). Without them a hit needs the
  // thread's own record of the same bytes at its current epoch (this very
  // access, or for a read a write of them), or the kRodata marker. None can
  // stand in for a trapped access, because an armed thread's records of the
  // epoch are of registered objects (a may_stay access) or lock-scoped ones,
  // whose hit loses no check, and an attested handler's reads are of the
  // pointees its attestation names as frozen: the premises. Every trap is
  // also armed with the epoch past the thread's earlier records (a release's
  // increment follows PhaseRelease; __tsan_phase_startup_end,
  // PhaseHandlerExit and a failed release CAS move it). That is defence in
  // depth, not the reason a hit is harmless: where a premise fails, the move
  // turns a repeat of the very same access into a violation, and it never
  // orders the first one (A62b L2). The marker (read-only data, or a granule that reported a race) skips the read
  // as a runtime without the guard skips it. Clearing the two bits is one
  // instruction; the mask test that follows is the one a miss already takes.
  FastState word_state = fast_state;
  word_state.ClearSkipBits();
  Shadow cur(word_state, addr, size, typ, Shadow::KeepSingle());

  LOAD_CURRENT_SHADOW(cur, shadow_mem);
  if (LIKELY(ContainsSameAccess(shadow_mem, cur, shadow, access, typ)))
    return;
  if (UNLIKELY(fast_state.SkipsAccesses())) {
#if !SANITIZER_GO
    if (UNLIKELY(phase_traps))
      return PhaseMemoryAccess(thr, pc, addr, size, typ);
#endif
    return;
  }
  if (!TryTraceMemoryAccess(thr, pc, addr, size, typ))
    return TraceRestartMemoryAccess(thr, pc, addr, size, typ);
  CheckRaces(thr, shadow_mem, cur, shadow, access, typ);
}

#if !SANITIZER_GO
// MemoryAccess's slow side with the guard on (out of line, so the access path
// is the one of a runtime without it): a quiet thread's trap, a real ignore
// region, or the main thread's phase skip, as SkippedAfterMask tells them
// apart; an access it does not skip is checked as MemoryAccess checks it.
NOINLINE void PhaseMemoryAccess(ThreadState* thr, uptr pc, uptr addr,
                                uptr size, AccessType typ) {
  FastState fast_state = thr->fast_state;
  if (SkippedAfterMask(thr, pc, addr, size, typ & kAccessAtomic, fast_state))
    return;
  RawShadow* shadow_mem = MemToShadow(addr);
  Shadow cur(fast_state, addr, size, typ, Shadow::KeepSingle());
  LOAD_CURRENT_SHADOW(cur, shadow_mem);
  if (ContainsSameAccess(shadow_mem, cur, shadow, access, typ))
    return;
  if (!TryTraceMemoryAccess(thr, pc, addr, size, typ))
    return TraceRestartMemoryAccess(thr, pc, addr, size, typ);
  CheckRaces(thr, shadow_mem, cur, shadow, access, typ);
}
#endif

// N1: compiled code built with -tsan-inline-hit-test runs MemoryAccess's
// fast-path test itself and calls a *_miss2 entry only when it fails, handing
// over what it computed: the thread, the shadow cell and the access word. The
// entry continues exactly where MemoryAccess continues after its own test.
ALWAYS_INLINE void MemoryAccessGivenTest(ThreadState* thr, uptr pc, uptr addr,
                                         uptr size, AccessType typ,
                                         RawShadow* shadow_mem, u32 cur_raw) {
  Shadow cur(static_cast<RawShadow>(cur_raw));
  FastState fast_state = thr->fast_state;
  if (UNLIKELY(fast_state.SkipsAccesses())) {
    if (SkippedAfterMask(thr, pc, addr, size, typ & kAccessAtomic, fast_state))
      return;
    // Checked after all (a quiet thread's trap, A45a R5 and L3, or the main
    // thread's phase skip): the caller's word carried the ignore bit, which the
    // shadow word reads as is_atomic, or the single bit, read as is_read, so
    // it is rebuilt from the fast state the slow side left; the shadow is
    // loaded after the trap, which took the phase lock and may have reported.
    cur = Shadow(fast_state, addr, size, typ, Shadow::KeepSingle());
  }
  LOAD_CURRENT_SHADOW(cur, shadow_mem);
  if (!TryTraceMemoryAccess(thr, pc, addr, size, typ))
    return TraceRestartMemoryAccess(thr, pc, addr, size, typ);
  CheckRaces(thr, shadow_mem, cur, shadow, access, typ);
}

#if !SANITIZER_GO
// The constants the inline test compiles in (ThreadSanitizer.cpp,
// -tsan-inline-hit-test; the handoff notes' n1-inline-spec.md). Checked
// once at start: a runtime that disagrees would have compiled code read the
// wrong memory without a word, so it aborts instead.
void CheckInlineHitTestAbi(ThreadState* thr) {
#  if SANITIZER_LINUX && defined(__x86_64__) && !SANITIZER_ANDROID
  CHECK_EQ(reinterpret_cast<uptr>(&thr->fast_state) - reinterpret_cast<uptr>(thr),
           0);
  CHECK_EQ(reinterpret_cast<uptr>(&thr->current) - reinterpret_cast<uptr>(thr),
           40);
  // -tsan-inline-hit-test-skip-single loads the single-mode flag as a u32.
  CHECK_EQ(reinterpret_cast<uptr>(&thr->dynstc_single) -
               reinterpret_cast<uptr>(thr),
           12);
  CHECK_EQ(sizeof(thr->dynstc_single), 4);
  CHECK_EQ(reinterpret_cast<uptr>(thr),
           reinterpret_cast<uptr>(__tsan_thread_placeholder_local));
  CHECK_EQ(static_cast<u32>(Shadow::kRodata), 0x40000000u);
  // Access word: the first u32 of the thread (as compiled code loads it) |
  // byte mask | read bit.
  const u32 fs_word = *reinterpret_cast<const u32*>(thr);
  Shadow w(thr->fast_state, 0x1003, 2, kAccessRead);
  CHECK_EQ(static_cast<u32>(w.raw()), fs_word | (3u << 3) | 0x40000000u);
  // -tsan-inline-hit-test-skip-single=fs tests bit 30 of that word: the
  // single bit, which a Shadow built from the fast state drops.
  FastState single_fs = thr->fast_state;
  single_fs.SetSingleBit(true);
  u32 single_word;
  internal_memcpy(&single_word, &single_fs, sizeof(single_word));
  CHECK_EQ(single_word, fs_word | 0x40000000u);
  single_fs.SetSingleBit(false);
  internal_memcpy(&single_word, &single_fs, sizeof(single_word));
  CHECK_EQ(single_word, fs_word & ~0x40000000u);
  single_fs.SetSingleBit(true);
  CHECK_EQ(static_cast<u32>(
               Shadow(single_fs, 0x1000, 4, kAccessWrite).raw()) & 0x40000000u,
           0);
  // The access paths' word keeps it, as compiled code's does.
  CHECK_EQ(static_cast<u32>(Shadow(single_fs, 0x1000, 4, kAccessWrite,
                                   Shadow::KeepSingle())
                                .raw()) &
               0x40000000u,
           0x40000000u);
  // Shadow cell: a global, the stack, and addresses in the heap and the
  // executable's ranges (the mapping is arithmetic; nothing is dereferenced).
  static char probe_global;
  char probe_stack;
  const uptr probes[] = {reinterpret_cast<uptr>(&probe_global),
                         reinterpret_cast<uptr>(&probe_stack),
                         0x7b0000001008ull, 0x55555555a010ull};
  for (uptr a : probes)
    CHECK_EQ(reinterpret_cast<uptr>(MemToShadow(a)),
             0x100000000000ull + ((a & 0xffff8ffffffffff8ull) << 1));
#  endif
}

// The constants -tsan-inline-func-entry-exit compiles in (ThreadSanitizer.cpp,
// inlineFuncEntryExit; the handoff notes' inline-func-entry-exit.md):
// FuncEntry/FuncExit's fast path. Checked once at start, as for the inline hit
// test: a runtime that disagreed would have compiled code write the wrong
// memory.
void CheckInlineFuncEntryExitAbi(ThreadState* thr) {
#  if SANITIZER_LINUX && defined(__x86_64__) && !SANITIZER_ANDROID
  auto off = [thr](const void* field) {
    return reinterpret_cast<uptr>(field) - reinterpret_cast<uptr>(thr);
  };
  CHECK_EQ(off(&thr->current), 40);
  CHECK_EQ(off(&thr->shadow_stack_pos), 16);
  CHECK_EQ(off(&thr->trace_pos), 24);
  CHECK_EQ(reinterpret_cast<uptr>(thr),
           reinterpret_cast<uptr>(__tsan_thread_placeholder_local));
  CHECK_EQ(TracePart::kAlignment, 0xff0);
  CHECK_EQ(sizeof(Event), 8);
  CHECK(kCollectHistory);
  const uptr pcs[] = {0, 0x55555555a010ull, 0x7ffff7a01234ull};
  for (uptr pc : pcs) {
    EventFunc ev = {};
    ev.is_access = 0;
    ev.is_func = 1;
    ev.pc = pc;
    u64 word;
    internal_memcpy(&word, &ev, sizeof(word));
    CHECK_EQ(word, (static_cast<u64>(pc) << 2) | 2);
  }
#  endif
}
#endif

void MemoryAccess16(ThreadState* thr, uptr pc, uptr addr, AccessType typ);

NOINLINE
void RestartMemoryAccess16(ThreadState* thr, uptr pc, uptr addr,
                           AccessType typ) {
  TraceSwitchPart(thr);
  MemoryAccess16(thr, pc, addr, typ);
}

ALWAYS_INLINE USED void MemoryAccess16(ThreadState* thr, uptr pc, uptr addr,
                                       AccessType typ) {
  const uptr size = 16;
  FastState fast_state = thr->fast_state;
  if (UNLIKELY(fast_state.SkipsAccesses()) &&
      SkippedAfterMask(thr, pc, addr, size, typ & kAccessAtomic, fast_state))
    return;
  Shadow cur(fast_state, 0, 8, typ, Shadow::KeepSingle());
  RawShadow* shadow_mem = MemToShadow(addr);
  bool traced = false;
  {
    LOAD_CURRENT_SHADOW(cur, shadow_mem);
    if (LIKELY(ContainsSameAccess(shadow_mem, cur, shadow, access, typ)))
      goto SECOND;
    if (!TryTraceMemoryAccessRange(thr, pc, addr, size, typ))
      return RestartMemoryAccess16(thr, pc, addr, typ);
    traced = true;
    // A check that keeps its record (kAccessKeepOnRace) stands for other
    // checks of the same bytes, which would have gone on to the second
    // granule: so does it.
    if (UNLIKELY(CheckRaces(thr, shadow_mem, cur, shadow, access, typ)) &&
        !(typ & kAccessKeepOnRace))
      return;
  }
SECOND:
  shadow_mem += kShadowCnt;
  LOAD_CURRENT_SHADOW(cur, shadow_mem);
  if (LIKELY(ContainsSameAccess(shadow_mem, cur, shadow, access, typ)))
    return;
  if (!traced && !TryTraceMemoryAccessRange(thr, pc, addr, size, typ))
    return RestartMemoryAccess16(thr, pc, addr, typ);
  CheckRaces(thr, shadow_mem, cur, shadow, access, typ);
}

NOINLINE
void RestartUnalignedMemoryAccess(ThreadState* thr, uptr pc, uptr addr,
                                  uptr size, AccessType typ) {
  TraceSwitchPart(thr);
  UnalignedMemoryAccess(thr, pc, addr, size, typ);
}

ALWAYS_INLINE USED void UnalignedMemoryAccess(ThreadState* thr, uptr pc,
                                              uptr addr, uptr size,
                                              AccessType typ) {
  DCHECK_LE(size, 8);
  FastState fast_state = thr->fast_state;
  if (UNLIKELY(fast_state.SkipsAccesses()) &&
      SkippedAfterMask(thr, pc, addr, size, typ & kAccessAtomic, fast_state))
    return;
  RawShadow* shadow_mem = MemToShadow(addr);
  bool traced = false;
  uptr size1 = Min<uptr>(size, RoundUp(addr + 1, kShadowCell) - addr);
  {
    Shadow cur(fast_state, addr, size1, typ, Shadow::KeepSingle());
    LOAD_CURRENT_SHADOW(cur, shadow_mem);
    if (LIKELY(ContainsSameAccess(shadow_mem, cur, shadow, access, typ)))
      goto SECOND;
    if (!TryTraceMemoryAccessRange(thr, pc, addr, size, typ))
      return RestartUnalignedMemoryAccess(thr, pc, addr, size, typ);
    traced = true;
    // A check that keeps its record (kAccessKeepOnRace) stands for other
    // checks of the same bytes, which would have gone on to the second
    // granule: so does it.
    if (UNLIKELY(CheckRaces(thr, shadow_mem, cur, shadow, access, typ)) &&
        !(typ & kAccessKeepOnRace))
      return;
  }
SECOND:
  uptr size2 = size - size1;
  if (LIKELY(size2 == 0))
    return;
  shadow_mem += kShadowCnt;
  Shadow cur(fast_state, 0, size2, typ, Shadow::KeepSingle());
  LOAD_CURRENT_SHADOW(cur, shadow_mem);
  if (LIKELY(ContainsSameAccess(shadow_mem, cur, shadow, access, typ)))
    return;
  if (!traced && !TryTraceMemoryAccessRange(thr, pc, addr, size, typ))
    return RestartUnalignedMemoryAccess(thr, pc, addr, size, typ);
  CheckRaces(thr, shadow_mem, cur, shadow, access, typ);
}

void ShadowSet(RawShadow* p, RawShadow* end, RawShadow v) {
  DCHECK_LE(p, end);
  DCHECK(IsShadowMem(p));
  DCHECK(IsShadowMem(end));
  UNUSED const uptr kAlign = kShadowCnt * kShadowSize;
  DCHECK_EQ(reinterpret_cast<uptr>(p) % kAlign, 0);
  DCHECK_EQ(reinterpret_cast<uptr>(end) % kAlign, 0);
#if !TSAN_VECTORIZE
  for (; p < end; p += kShadowCnt) {
    p[0] = v;
    for (uptr i = 1; i < kShadowCnt; i++) p[i] = Shadow::kEmpty;
  }
#else
  m128 vv = _mm_setr_epi32(
      static_cast<u32>(v), static_cast<u32>(Shadow::kEmpty),
      static_cast<u32>(Shadow::kEmpty), static_cast<u32>(Shadow::kEmpty));
  m128* vp = reinterpret_cast<m128*>(p);
  m128* vend = reinterpret_cast<m128*>(end);
  for (; vp < vend; vp++) _mm_store_si128(vp, vv);
#endif
}

static void MemoryRangeSet(uptr addr, uptr size, RawShadow val) {
  if (size == 0)
    return;
  DCHECK_EQ(addr % kShadowCell, 0);
  DCHECK_EQ(size % kShadowCell, 0);
  // If a user passes some insane arguments (memset(0)),
  // let it just crash as usual.
  if (!IsAppMem(addr) || !IsAppMem(addr + size - 1))
    return;
  RawShadow* begin = MemToShadow(addr);
  RawShadow* end = begin + size / kShadowCell * kShadowCnt;
  // Don't want to touch lots of shadow memory.
  // If a program maps 10MB stack, there is no need reset the whole range.
  // UnmapOrDie/MmapFixedNoReserve does not work on Windows.
  if (SANITIZER_WINDOWS ||
      size <= common_flags()->clear_shadow_mmap_threshold) {
    ShadowSet(begin, end, val);
    return;
  }
  // The region is big, reset only beginning and end.
  const uptr kPageSize = GetPageSizeCached();
  // Set at least first kPageSize/2 to page boundary.
  RawShadow* mid1 =
      Min(end, reinterpret_cast<RawShadow*>(RoundUp(
                   reinterpret_cast<uptr>(begin) + kPageSize / 2, kPageSize)));
  ShadowSet(begin, mid1, val);
  // Reset middle part.
  RawShadow* mid2 = RoundDown(end, kPageSize);
  if (mid2 > mid1) {
    if (!MmapFixedSuperNoReserve((uptr)mid1, (uptr)mid2 - (uptr)mid1))
      Die();
  }
  // Set the ending.
  ShadowSet(mid2, end, val);
}

void MemoryResetRange(ThreadState* thr, uptr pc, uptr addr, uptr size) {
  uptr addr1 = RoundDown(addr, kShadowCell);
  uptr size1 = RoundUp(size + addr - addr1, kShadowCell);
  MemoryRangeSet(addr1, size1, Shadow::kEmpty);
}

void MemoryRangeFreed(ThreadState* thr, uptr pc, uptr addr, uptr size) {
#if !SANITIZER_GO
  if (UNLIKELY(thr->phase_quiet))
    PhaseQuietEnd(thr);
#endif
#if TSAN_REX_FILTER
  // Remove all address entries from the filter to consider memory reuse
  if (g_filter)
    g_filter->OnMemoryFreed(addr, size);
#endif

  // Callers must lock the slot to ensure synchronization with the reset.
  // The problem with "freed" memory is that it's not "monotonic"
  // with respect to bug detection: freed memory is bad to access,
  // but then if the heap block is reallocated later, it's good to access.
  // As the result a garbage "freed" shadow can lead to a false positive
  // if it happens to match a real free in the thread trace,
  // but the heap block was reallocated before the current memory access,
  // so it's still good to access. It's not the case with data races.
  DCHECK(thr->slot_locked);
  DCHECK_EQ(addr % kShadowCell, 0);
  size = RoundUp(size, kShadowCell);
  // Processing more than 1k (2k of shadow) is expensive,
  // can cause excessive memory consumption (user does not necessary touch
  // the whole range) and most likely unnecessary.
  size = Min<uptr>(size, 1024);
  const AccessType typ = kAccessWrite | kAccessFree | kAccessSlotLocked |
                         kAccessCheckOnly | kAccessNoRodata;
  TraceMemoryAccessRange(thr, pc, addr, size, typ);
  RawShadow* shadow_mem = MemToShadow(addr);
  Shadow cur(thr->fast_state, 0, kShadowCell, typ);
#if TSAN_VECTORIZE
  const m128 access = _mm_set1_epi32(static_cast<u32>(cur.raw()));
  const m128 freed = _mm_setr_epi32(
      static_cast<u32>(Shadow::FreedMarker()),
      static_cast<u32>(Shadow::FreedInfo(cur.sid(), cur.epoch())), 0, 0);
  for (; size; size -= kShadowCell, shadow_mem += kShadowCnt) {
    const m128 shadow = _mm_load_si128((m128*)shadow_mem);
    if (UNLIKELY(CheckRaces(thr, shadow_mem, cur, shadow, access, typ)))
      return;
    _mm_store_si128((m128*)shadow_mem, freed);
  }
#else
  for (; size; size -= kShadowCell, shadow_mem += kShadowCnt) {
    if (UNLIKELY(CheckRaces(thr, shadow_mem, cur, 0, 0, typ)))
      return;
    StoreShadow(&shadow_mem[0], Shadow::FreedMarker());
    StoreShadow(&shadow_mem[1], Shadow::FreedInfo(cur.sid(), cur.epoch()));
    StoreShadow(&shadow_mem[2], Shadow::kEmpty);
    StoreShadow(&shadow_mem[3], Shadow::kEmpty);
  }
#endif
}

void MemoryRangeImitateWrite(ThreadState* thr, uptr pc, uptr addr, uptr size) {
#if !SANITIZER_GO
  if (UNLIKELY(thr->phase_quiet))
    PhaseQuietEnd(thr);
#endif
  DCHECK_EQ(addr % kShadowCell, 0);
  size = RoundUp(size, kShadowCell);
  TraceMemoryAccessRange(thr, pc, addr, size, kAccessWrite);
  Shadow cur(thr->fast_state, 0, 8, kAccessWrite);
  MemoryRangeSet(addr, size, cur.raw());
}

void MemoryRangeImitateWriteOrResetRange(ThreadState* thr, uptr pc, uptr addr,
                                         uptr size) {
#if !SANITIZER_GO
  if (UNLIKELY(thr->phase_quiet))
    PhaseQuietEnd(thr);
#endif
  if (thr->ignore_reads_and_writes == 0)
    MemoryRangeImitateWrite(thr, pc, addr, size);
  else
    MemoryResetRange(thr, pc, addr, size);
}

ALWAYS_INLINE
bool MemoryAccessRangeOne(ThreadState* thr, RawShadow* shadow_mem, Shadow cur,
                          AccessType typ) {
  LOAD_CURRENT_SHADOW(cur, shadow_mem);
  if (LIKELY(ContainsSameAccess(shadow_mem, cur, shadow, access, typ)))
    return false;
  return CheckRaces(thr, shadow_mem, cur, shadow, access, typ);
}

template <bool is_read>
NOINLINE void RestartMemoryAccessRange(ThreadState* thr, uptr pc, uptr addr,
                                       uptr size) {
  TraceSwitchPart(thr);
  MemoryAccessRangeT<is_read>(thr, pc, addr, size);
}

#if !SANITIZER_GO
template <bool is_read>
NOINLINE void PhaseMemoryAccessRange(ThreadState* thr, uptr pc, uptr addr,
                                     uptr size);
template <bool is_read>
NOINLINE void PhaseMemoryAccessRangeAll(ThreadState* thr, uptr pc, uptr addr,
                                        uptr size);
#endif

// kPhase: the instance the guard's slow side runs (out of line, so the plain
// instance is the range path of a runtime without the guard).
template <bool is_read, bool kPhase>
ALWAYS_INLINE void MemoryAccessRangeImpl(ThreadState* thr, uptr pc, uptr addr,
                                         uptr size) {
  const AccessType typ =
      (is_read ? kAccessRead : kAccessWrite) | kAccessNoRodata;
  RawShadow* shadow_mem = MemToShadow(addr);
  DPrintf2("#%d: MemoryAccessRange: @%p %p size=%d is_read=%d\n", thr->tid,
           (void*)pc, (void*)addr, (int)size, is_read);

#if SANITIZER_DEBUG
  if (!IsAppMem(addr)) {
    Printf("Access to non app mem %zx\n", addr);
    DCHECK(IsAppMem(addr));
  }
  if (!IsAppMem(addr + size - 1)) {
    Printf("Access to non app mem %zx\n", addr + size - 1);
    DCHECK(IsAppMem(addr + size - 1));
  }
  if (!IsShadowMem(shadow_mem)) {
    Printf("Bad shadow addr %p (%zx)\n", static_cast<void*>(shadow_mem), addr);
    DCHECK(IsShadowMem(shadow_mem));
  }
  if (!IsShadowMem(shadow_mem + size * kShadowCnt - 1)) {
    Printf("Bad shadow addr %p (%zx)\n",
           static_cast<void*>(shadow_mem + size * kShadowCnt - 1),
           addr + size - 1);
    DCHECK(IsShadowMem(shadow_mem + size * kShadowCnt - 1));
  }
#endif

  // Access to .rodata section, no races here.
  // Measurements show that it can be 10-20% of all memory accesses.
  // Check here once to not check for every access separately.
  // Note: we could (and should) do this only for the is_read case
  // (writes shouldn't go to .rodata). But it happens in Chromium tests:
  // https://bugs.chromium.org/p/chromium/issues/detail?id=1275581#c19
  // Details are unknown since it happens only on CI machines.
  if (*shadow_mem == Shadow::kRodata)
    return;

  FastState fast_state = thr->fast_state;
  if (UNLIKELY(fast_state.SkipsAccesses())) {
#if !SANITIZER_GO
    if constexpr (!kPhase) {
      if (UNLIKELY(phase_traps))
        return PhaseMemoryAccessRange<is_read>(thr, pc, addr, size);
      return;
    } else {
      if (SkippedAfterMask(thr, pc, addr, size, true, fast_state))
        return;
      // The main thread's phase skip carries the single bit (SetPhaseSkip),
      // so its range test lives on this slow side; were the bit lost, the
      // range would only be checked.
      if (UNLIKELY(thr->phase_skip) &&
          PhaseRangeSkips(thr, addr, size, !is_read))
        return;
    }
#else
    return;
#endif
  }

  if (!TryTraceMemoryAccessRange(thr, pc, addr, size, typ))
    return RestartMemoryAccessRange<is_read>(thr, pc, addr, size);

  if (UNLIKELY(addr % kShadowCell)) {
    // Handle unaligned beginning, if any.
    uptr size1 = Min(size, RoundUp(addr, kShadowCell) - addr);
    size -= size1;
    Shadow cur(fast_state, addr, size1, typ, Shadow::KeepSingle());
    if (UNLIKELY(MemoryAccessRangeOne(thr, shadow_mem, cur, typ)))
      return;
    shadow_mem += kShadowCnt;
  }
  // Handle middle part, if any.
  Shadow cur(fast_state, 0, kShadowCell, typ, Shadow::KeepSingle());
  for (; size >= kShadowCell; size -= kShadowCell, shadow_mem += kShadowCnt) {
    if (UNLIKELY(MemoryAccessRangeOne(thr, shadow_mem, cur, typ)))
      return;
  }
  // Handle ending, if any.
  if (UNLIKELY(size)) {
    Shadow cur(fast_state, 0, size, typ, Shadow::KeepSingle());
    if (UNLIKELY(MemoryAccessRangeOne(thr, shadow_mem, cur, typ)))
      return;
  }
}

template <bool is_read>
void MemoryAccessRangeT(ThreadState* thr, uptr pc, uptr addr, uptr size) {
  MemoryAccessRangeImpl<is_read, false>(thr, pc, addr, size);
}

#if !SANITIZER_GO
template <bool is_read>
NOINLINE void PhaseMemoryAccessRange(ThreadState* thr, uptr pc, uptr addr,
                                     uptr size) {
  MemoryAccessRangeImpl<is_read, true>(thr, pc, addr, size);
}
#endif

template void MemoryAccessRangeT<true>(ThreadState* thr, uptr pc, uptr addr,
                                       uptr size);
template void MemoryAccessRangeT<false>(ThreadState* thr, uptr pc, uptr addr,
                                        uptr size);

// A range the compiler checks in place of the per-access checks of a loop
// (-tsan-de-loop-ranges). Unlike MemoryAccessRangeT, every granule is checked
// and recorded whatever an earlier one found. MemoryAccessRangeT returns at
// the first granule that reports a race, and skips the whole range when its
// first granule holds kRodata -- the marker a race report leaves behind -- so
// after one report on a[0] it would never check the rest of a again, while
// the per-access checks it replaces each check their own granule. Reads still
// pass over .rodata granule by granule, as those per-access checks do. A
// granule that reports a race keeps its record (kAccessKeepOnRace): it stands
// for every access of the loop to that granule, and those after the racing one
// would have been stored.
template <bool is_read>
NOINLINE void RestartMemoryAccessRangeAll(ThreadState* thr, uptr pc, uptr addr,
                                          uptr size) {
  TraceSwitchPart(thr);
  MemoryAccessRangeAllT<is_read>(thr, pc, addr, size);
}

template <bool is_read, bool kPhase>
ALWAYS_INLINE void MemoryAccessRangeAllImpl(ThreadState* thr, uptr pc,
                                            uptr addr, uptr size) {
  if (size == 0)
    return;
  const AccessType typ =
      (is_read ? kAccessRead : kAccessWrite) | kAccessKeepOnRace;
  RawShadow* shadow_mem = MemToShadow(addr);
  FastState fast_state = thr->fast_state;
  // Both bits in one test, as the other paths take it; without the guard only
  // the ignore bit skips (every granule is recorded in single mode too).
  if (UNLIKELY(fast_state.SkipsAccesses())) {
#if !SANITIZER_GO
    if constexpr (!kPhase) {
      if (UNLIKELY(phase_traps))
        return PhaseMemoryAccessRangeAll<is_read>(thr, pc, addr, size);
      if (fast_state.GetIgnoreBit())
        return;
    } else {
      if (fast_state.GetIgnoreBit()) {
        if (PHASE_IGNORED(thr, addr, size, true))
          return;
        fast_state = thr->fast_state;
        fast_state.ClearIgnoreBit();  // as in SkippedAfterMask (A47a M1)
      }
      if (UNLIKELY(thr->phase_skip) &&
          PhaseRangeSkips(thr, addr, size, !is_read))
        return;
    }
#else
    if (fast_state.GetIgnoreBit())
      return;
#endif
  }
  if (!TryTraceMemoryAccessRange(thr, pc, addr, size, typ))
    return RestartMemoryAccessRangeAll<is_read>(thr, pc, addr, size);

  if (UNLIKELY(addr % kShadowCell)) {
    const uptr size1 = Min(size, RoundUp(addr, kShadowCell) - addr);
    size -= size1;
    Shadow head(fast_state, addr, size1, typ);
    MemoryAccessRangeOne(thr, shadow_mem, head, typ);
    shadow_mem += kShadowCnt;
  }
  Shadow cur(fast_state, 0, kShadowCell, typ);
  for (; size >= kShadowCell; size -= kShadowCell, shadow_mem += kShadowCnt)
    MemoryAccessRangeOne(thr, shadow_mem, cur, typ);
  if (UNLIKELY(size)) {
    Shadow tail(fast_state, 0, size, typ);
    MemoryAccessRangeOne(thr, shadow_mem, tail, typ);
  }
}

template <bool is_read>
void MemoryAccessRangeAllT(ThreadState* thr, uptr pc, uptr addr, uptr size) {
  MemoryAccessRangeAllImpl<is_read, false>(thr, pc, addr, size);
}

#if !SANITIZER_GO
template <bool is_read>
NOINLINE void PhaseMemoryAccessRangeAll(ThreadState* thr, uptr pc, uptr addr,
                                        uptr size) {
  MemoryAccessRangeAllImpl<is_read, true>(thr, pc, addr, size);
}
#endif

template void MemoryAccessRangeAllT<true>(ThreadState* thr, uptr pc,
                                          uptr addr, uptr size);
template void MemoryAccessRangeAllT<false>(ThreadState* thr, uptr pc,
                                           uptr addr, uptr size);

#if !SANITIZER_GO
#  if SANITIZER_LINUX && defined(__x86_64__) && !SANITIZER_ANDROID
// The batch entries' byte masks, row log2(size), column addr & 7.
extern "C" const u8 __tsan_batch_mask_table[4][8];
#  endif

// The constants tsan_rtl_amd64.S's batch check entries hard-code. Checked
// once at start: a runtime that disagreed would have them read the wrong
// memory, or compare the wrong words, without a word.
void CheckBatchEntryAbi(ThreadState* thr) {
#  if SANITIZER_LINUX && defined(__x86_64__) && !SANITIZER_ANDROID
  CHECK_EQ(reinterpret_cast<uptr>(&thr->fast_state) - reinterpret_cast<uptr>(thr),
           0);
  CHECK_EQ(reinterpret_cast<uptr>(&thr->current) - reinterpret_cast<uptr>(thr),
           40);
  CHECK_EQ(reinterpret_cast<uptr>(thr),
           reinterpret_cast<uptr>(__tsan_thread_placeholder_local));
  CHECK_EQ(static_cast<u32>(Shadow::kRodata), 0x40000000u);
  // Access word: the first u32 of the thread | byte mask | read bit, the mask
  // from the table for every size and offset.
  const u32 fs_word = *reinterpret_cast<const u32*>(thr);
  for (u32 lg = 0; lg < 4; lg++)
    for (u32 off = 0; off < 8; off++) {
      Shadow w(thr->fast_state, off, 1u << lg, kAccessRead);
      CHECK_EQ(static_cast<u32>(w.raw()),
               fs_word | __tsan_batch_mask_table[lg][off] | 0x40000000u);
    }
  // Shadow cell: a global, the stack, and addresses in the heap and the
  // executable's ranges (the mapping is arithmetic; nothing is dereferenced).
  static char probe_global;
  char probe_stack;
  const uptr probes[] = {reinterpret_cast<uptr>(&probe_global),
                         reinterpret_cast<uptr>(&probe_stack),
                         0x7b0000001008ull, 0x55555555a010ull};
  for (uptr a : probes)
    CHECK_EQ(reinterpret_cast<uptr>(MemToShadow(a)),
             0x100000000000ull + ((a & 0xffff8ffffffffff8ull) << 1));
#  endif
}
#endif

}  // namespace __tsan

#if !SANITIZER_GO
// The miss entries of the inline hit test (see MemoryAccessGivenTest).
#  define TSAN_MISS2(NAME, SIZE, TYP)                                          \
    extern "C" SANITIZER_INTERFACE_ATTRIBUTE void NAME(void* thr, void* addr,  \
                                                       void* shadow, __sanitizer::u32 cur) { \
      __tsan::MemoryAccessGivenTest(static_cast<__tsan::ThreadState*>(thr),    \
                                    (__sanitizer::uptr)__builtin_return_address(0), \
                                    (__sanitizer::uptr)addr, SIZE, __tsan::TYP,  \
                                    static_cast<__tsan::RawShadow*>(shadow),   \
                                    cur);                                      \
    }
TSAN_MISS2(__tsan_read1_miss2, 1, kAccessRead)
TSAN_MISS2(__tsan_read2_miss2, 2, kAccessRead)
TSAN_MISS2(__tsan_read4_miss2, 4, kAccessRead)
TSAN_MISS2(__tsan_read8_miss2, 8, kAccessRead)
TSAN_MISS2(__tsan_write1_miss2, 1, kAccessWrite)
TSAN_MISS2(__tsan_write2_miss2, 2, kAccessWrite)
TSAN_MISS2(__tsan_write4_miss2, 4, kAccessWrite)
TSAN_MISS2(__tsan_write8_miss2, 8, kAccessWrite)
#  undef TSAN_MISS2

// The miss entries of an inline test that may come first on its path under
// -tsan-fe-sink, where the function's frame may not be pushed yet. With a null
// entry_pc they are the plain miss entries. Otherwise they push the frame and
// then take the full MemoryAccess, keeping only the test's verdict: the
// frame's trace event may switch trace parts, and a part switch may re-attach
// the thread to a new slot (SlotLock), so the access word and fast state the
// test computed can be stale by then.
#  define TSAN_MISS2_FE(NAME, SIZE, TYP)                                       \
    extern "C" SANITIZER_INTERFACE_ATTRIBUTE void NAME(                        \
        void* thr, void* addr, void* shadow, __sanitizer::u32 cur,            \
        void* entry_pc) {                                                      \
      __tsan::ThreadState* t = static_cast<__tsan::ThreadState*>(thr);         \
      const __sanitizer::uptr pc =                                             \
          (__sanitizer::uptr)__builtin_return_address(0);                      \
      if (UNLIKELY(entry_pc)) {                                                \
        __tsan::FuncEntry(t, (__sanitizer::uptr)ptrauth_strip(entry_pc, 0));   \
        __tsan::MemoryAccess(t, pc, (__sanitizer::uptr)addr, SIZE,             \
                             __tsan::TYP);                                     \
        return;                                                                \
      }                                                                        \
      __tsan::MemoryAccessGivenTest(t, pc, (__sanitizer::uptr)addr, SIZE,      \
                                    __tsan::TYP,                               \
                                    static_cast<__tsan::RawShadow*>(shadow),   \
                                    cur);                                      \
    }
TSAN_MISS2_FE(__tsan_read1_miss2_fe, 1, kAccessRead)
TSAN_MISS2_FE(__tsan_read2_miss2_fe, 2, kAccessRead)
TSAN_MISS2_FE(__tsan_read4_miss2_fe, 4, kAccessRead)
TSAN_MISS2_FE(__tsan_read8_miss2_fe, 8, kAccessRead)
TSAN_MISS2_FE(__tsan_write1_miss2_fe, 1, kAccessWrite)
TSAN_MISS2_FE(__tsan_write2_miss2_fe, 2, kAccessWrite)
TSAN_MISS2_FE(__tsan_write4_miss2_fe, 4, kAccessWrite)
TSAN_MISS2_FE(__tsan_write8_miss2_fe, 8, kAccessWrite)
#  undef TSAN_MISS2_FE
#endif  // !SANITIZER_GO

#if !SANITIZER_GO
// Must be included in this file to make sure everything is inlined.
#  include "tsan_interface.inc"
#endif
