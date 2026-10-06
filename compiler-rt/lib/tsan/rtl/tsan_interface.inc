//===-- tsan_interface.inc --------------------------------------*- C++ -*-===//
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

#include "sanitizer_common/sanitizer_ptrauth.h"
#include "tsan_interface.h"
#include "tsan_rtl.h"

#define CALLERPC ((uptr)__builtin_return_address(0))

using namespace __tsan;

void __tsan_read1(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 1, kAccessRead);
}

void __tsan_read2(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 2, kAccessRead);
}

void __tsan_read4(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 4, kAccessRead);
}

void __tsan_read8(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 8, kAccessRead);
}

#if !SANITIZER_GO
// R3: the plain entries for accesses the inline =fs test would skip; the
// compiler calls them in a module the phase guard is active in, built without
// the inline hit test. Sizes 1-8, as the inline test (no 16-byte entry).
void __tsan_phase_read1(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 1,
               kAccessRead | kAccessPhaseSkip);
}

void __tsan_phase_read2(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 2,
               kAccessRead | kAccessPhaseSkip);
}

void __tsan_phase_read4(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 4,
               kAccessRead | kAccessPhaseSkip);
}

void __tsan_phase_read8(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 8,
               kAccessRead | kAccessPhaseSkip);
}

void __tsan_phase_write1(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 1,
               kAccessWrite | kAccessPhaseSkip);
}

void __tsan_phase_write2(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 2,
               kAccessWrite | kAccessPhaseSkip);
}

void __tsan_phase_write4(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 4,
               kAccessWrite | kAccessPhaseSkip);
}

void __tsan_phase_write8(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 8,
               kAccessWrite | kAccessPhaseSkip);
}
#endif

void __tsan_read16(void *addr) {
  MemoryAccess16(cur_thread(), CALLERPC, (uptr)addr, kAccessRead);
}

void __tsan_write1(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 1, kAccessWrite);
}

void __tsan_write2(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 2, kAccessWrite);
}

void __tsan_write4(void *addr) {
  // int val = atomic_load(&__tsan_active_thread_count, memory_order_seq_cst);
  // Printf("TSan RTL: __tsan_write4 addr=%p active_threads=%d\n", addr, val);
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 4, kAccessWrite);
}

void __tsan_write8(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 8, kAccessWrite);
}

void __tsan_write16(void *addr) {
  MemoryAccess16(cur_thread(), CALLERPC, (uptr)addr, kAccessWrite);
}

void __tsan_read1_pc(void *addr, void *pc) {
  MemoryAccess(cur_thread(), STRIP_PAC_PC(pc), (uptr)addr, 1, kAccessRead | kAccessExternalPC);
}

void __tsan_read2_pc(void *addr, void *pc) {
  MemoryAccess(cur_thread(), STRIP_PAC_PC(pc), (uptr)addr, 2, kAccessRead | kAccessExternalPC);
}

void __tsan_read4_pc(void *addr, void *pc) {
  MemoryAccess(cur_thread(), STRIP_PAC_PC(pc), (uptr)addr, 4, kAccessRead | kAccessExternalPC);
}

void __tsan_read8_pc(void *addr, void *pc) {
  MemoryAccess(cur_thread(), STRIP_PAC_PC(pc), (uptr)addr, 8, kAccessRead | kAccessExternalPC);
}

void __tsan_write1_pc(void *addr, void *pc) {
  MemoryAccess(cur_thread(), STRIP_PAC_PC(pc), (uptr)addr, 1, kAccessWrite | kAccessExternalPC);
}

void __tsan_write2_pc(void *addr, void *pc) {
  MemoryAccess(cur_thread(), STRIP_PAC_PC(pc), (uptr)addr, 2, kAccessWrite | kAccessExternalPC);
}

void __tsan_write4_pc(void *addr, void *pc) {
  MemoryAccess(cur_thread(), STRIP_PAC_PC(pc), (uptr)addr, 4, kAccessWrite | kAccessExternalPC);
}

void __tsan_write8_pc(void *addr, void *pc) {
  MemoryAccess(cur_thread(), STRIP_PAC_PC(pc), (uptr)addr, 8, kAccessWrite | kAccessExternalPC);
}

ALWAYS_INLINE USED void __tsan_unaligned_read2(const void *addr) {
  UnalignedMemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 2, kAccessRead);
}

ALWAYS_INLINE USED void __tsan_unaligned_read4(const void *addr) {
  UnalignedMemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 4, kAccessRead);
}

ALWAYS_INLINE USED void __tsan_unaligned_read8(const void *addr) {
  UnalignedMemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 8, kAccessRead);
}

ALWAYS_INLINE USED void __tsan_unaligned_write2(void *addr) {
  UnalignedMemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 2, kAccessWrite);
}

ALWAYS_INLINE USED void __tsan_unaligned_write4(void *addr) {
  UnalignedMemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 4, kAccessWrite);
}

ALWAYS_INLINE USED void __tsan_unaligned_write8(void *addr) {
  UnalignedMemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 8, kAccessWrite);
}

// The same checks under the preserve_most convention, for code built with
// -tsan-preserve-most-entries: an entry keeps every general-purpose register
// but R11, so the caller need not spill or reload its values around a check.
// The plain entries above stay as they are, so one runtime serves code built
// either way; code built for these names cannot link against a runtime
// without them. The aligned entries of sizes 1-8 are tsan_rtl_amd64.S's (x86-64
// Linux); the 16-byte and unaligned ones are here.
#if SANITIZER_LINUX && defined(__x86_64__)
// Sizes 1-8 are tsan_rtl_amd64.S's hand-written hit test; on a miss it calls
// these with the shadow cell and access word it computed and the check's
// return address, and the check continues after the hit test.
#  define TSAN_PM_MISS(NAME, SIZE, TYP)                                       \
    extern "C" void NAME(void *addr, void *pc, void *shadow, u32 cur) {       \
      MemoryAccessGivenTest(cur_thread(), (uptr)pc, (uptr)addr, SIZE, TYP,     \
                            static_cast<RawShadow *>(shadow), cur);            \
    }
TSAN_PM_MISS(__tsan_pm_miss_read1, 1, kAccessRead)
TSAN_PM_MISS(__tsan_pm_miss_read2, 2, kAccessRead)
TSAN_PM_MISS(__tsan_pm_miss_read4, 4, kAccessRead)
TSAN_PM_MISS(__tsan_pm_miss_read8, 8, kAccessRead)
TSAN_PM_MISS(__tsan_pm_miss_write1, 1, kAccessWrite)
TSAN_PM_MISS(__tsan_pm_miss_write2, 2, kAccessWrite)
TSAN_PM_MISS(__tsan_pm_miss_write4, 4, kAccessWrite)
TSAN_PM_MISS(__tsan_pm_miss_write8, 8, kAccessWrite)
#  undef TSAN_PM_MISS
#endif
#define TSAN_PM_ENTRY16(NAME, TYP)                                        \
  extern "C" SANITIZER_INTERFACE_ATTRIBUTE __attribute__((preserve_most)) \
  void NAME(void *addr) {                                                \
    MemoryAccess16(cur_thread(), CALLERPC, (uptr)addr, TYP);              \
  }
TSAN_PM_ENTRY16(__tsan_read16_pm, kAccessRead)
TSAN_PM_ENTRY16(__tsan_write16_pm, kAccessWrite)
#undef TSAN_PM_ENTRY16
#define TSAN_PM_UNALIGNED(NAME, SIZE, TYP)                                \
  extern "C" SANITIZER_INTERFACE_ATTRIBUTE __attribute__((preserve_most)) \
  void NAME(void *addr) {                                                \
    UnalignedMemoryAccess(cur_thread(), CALLERPC, (uptr)addr, SIZE, TYP); \
  }
TSAN_PM_UNALIGNED(__tsan_unaligned_read2_pm, 2, kAccessRead)
TSAN_PM_UNALIGNED(__tsan_unaligned_read4_pm, 4, kAccessRead)
TSAN_PM_UNALIGNED(__tsan_unaligned_read8_pm, 8, kAccessRead)
TSAN_PM_UNALIGNED(__tsan_unaligned_write2_pm, 2, kAccessWrite)
TSAN_PM_UNALIGNED(__tsan_unaligned_write4_pm, 4, kAccessWrite)
TSAN_PM_UNALIGNED(__tsan_unaligned_write8_pm, 8, kAccessWrite)
#undef TSAN_PM_UNALIGNED
#define TSAN_PM_UNALIGNED16(NAME, TYP)                                    \
  extern "C" SANITIZER_INTERFACE_ATTRIBUTE __attribute__((preserve_most)) \
  void NAME(void *addr) {                                                \
    uptr pc = CALLERPC;                                                   \
    ThreadState *thr = cur_thread();                                      \
    UnalignedMemoryAccess(thr, pc, (uptr)addr, 8, TYP);                   \
    UnalignedMemoryAccess(thr, pc, (uptr)addr + 8, 8, TYP);               \
  }
TSAN_PM_UNALIGNED16(__tsan_unaligned_read16_pm, kAccessRead)
TSAN_PM_UNALIGNED16(__tsan_unaligned_write16_pm, kAccessWrite)
#undef TSAN_PM_UNALIGNED16

extern "C" {
// __sanitizer_unaligned_load/store are for user instrumentation.
SANITIZER_INTERFACE_ATTRIBUTE
u16 __sanitizer_unaligned_load16(const uu16 *addr) {
  __tsan_unaligned_read2(addr);
  return *addr;
}

SANITIZER_INTERFACE_ATTRIBUTE
u32 __sanitizer_unaligned_load32(const uu32 *addr) {
  __tsan_unaligned_read4(addr);
  return *addr;
}

SANITIZER_INTERFACE_ATTRIBUTE
u64 __sanitizer_unaligned_load64(const uu64 *addr) {
  __tsan_unaligned_read8(addr);
  return *addr;
}

SANITIZER_INTERFACE_ATTRIBUTE
void __sanitizer_unaligned_store16(uu16 *addr, u16 v) {
  *addr = v;
  __tsan_unaligned_write2(addr);
}

SANITIZER_INTERFACE_ATTRIBUTE
void __sanitizer_unaligned_store32(uu32 *addr, u32 v) {
  *addr = v;
  __tsan_unaligned_write4(addr);
}

SANITIZER_INTERFACE_ATTRIBUTE
void __sanitizer_unaligned_store64(uu64 *addr, u64 v) {
  *addr = v;
  __tsan_unaligned_write8(addr);
}
}

void __tsan_vptr_update(void **vptr_p, void *new_val) {
  if (*vptr_p == new_val)
    return;
  MemoryAccess(cur_thread(), CALLERPC, (uptr)vptr_p, sizeof(*vptr_p),
               kAccessWrite | kAccessVptr);
}

void __tsan_vptr_read(void **vptr_p) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)vptr_p, sizeof(*vptr_p),
               kAccessRead | kAccessVptr);
}

void __tsan_func_entry(void *pc) { FuncEntry(cur_thread(), STRIP_PAC_PC(pc)); }

void __tsan_func_exit() { FuncExit(cur_thread()); }

void __tsan_ignore_thread_begin() { ThreadIgnoreBegin(cur_thread(), CALLERPC); }

void __tsan_ignore_thread_end() { ThreadIgnoreEnd(cur_thread()); }

void __tsan_read_range(void *addr, uptr size) {
  MemoryAccessRange(cur_thread(), CALLERPC, (uptr)addr, size, false);
}

void __tsan_write_range(void *addr, uptr size) {
  MemoryAccessRange(cur_thread(), CALLERPC, (uptr)addr, size, true);
}

void __tsan_read_range_all(void *addr, uptr size) {
  MemoryAccessRangeAllT<true>(cur_thread(), CALLERPC, (uptr)addr, size);
}

void __tsan_write_range_all(void *addr, uptr size) {
  MemoryAccessRangeAllT<false>(cur_thread(), CALLERPC, (uptr)addr, size);
}

// The checks of a write that dominance-based elimination, in removal mode, made
// the cover of other accesses and deleted their checks (audit A38, F1). Like
// __tsan_writeN, but the record is stored even when the check reports a race:
// the deleted checks, run after it, would have stored theirs.
void __tsan_write1_keep(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 1,
               kAccessWrite | kAccessKeepOnRace);
}

void __tsan_write2_keep(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 2,
               kAccessWrite | kAccessKeepOnRace);
}

void __tsan_write4_keep(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 4,
               kAccessWrite | kAccessKeepOnRace);
}

void __tsan_write8_keep(void *addr) {
  MemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 8,
               kAccessWrite | kAccessKeepOnRace);
}

void __tsan_write16_keep(void *addr) {
  MemoryAccess16(cur_thread(), CALLERPC, (uptr)addr,
                 kAccessWrite | kAccessKeepOnRace);
}

void __tsan_unaligned_write2_keep(void *addr) {
  UnalignedMemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 2,
                        kAccessWrite | kAccessKeepOnRace);
}

void __tsan_unaligned_write4_keep(void *addr) {
  UnalignedMemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 4,
                        kAccessWrite | kAccessKeepOnRace);
}

void __tsan_unaligned_write8_keep(void *addr) {
  UnalignedMemoryAccess(cur_thread(), CALLERPC, (uptr)addr, 8,
                        kAccessWrite | kAccessKeepOnRace);
}

void __tsan_unaligned_write16_keep(void *addr) {
  uptr pc = CALLERPC;
  ThreadState *thr = cur_thread();
  UnalignedMemoryAccess(thr, pc, (uptr)addr, 8,
                        kAccessWrite | kAccessKeepOnRace);
  UnalignedMemoryAccess(thr, pc, (uptr)addr + 8, 8,
                        kAccessWrite | kAccessKeepOnRace);
}

// The merged checks (-tsan-de-merge): one aligned check for the run of a
// group of adjacent accesses. Unlike __tsan_readN/__tsan_writeN they keep
// their record when they report a race, as the separate checks they replace
// keep theirs after the one that raced (audit A26, H2). The run is aligned as
// the IR says; a pointer that is in fact misaligned (a struct pointer cast
// from a byte buffer) puts it across two granules, where MemoryAccess would
// check the first only and the separate checks covered both (audit A38, F7).
static ALWAYS_INLINE void MergedAccess(uptr pc, uptr addr, uptr size,
                                       AccessType typ) {
  ThreadState *thr = cur_thread();
  if (UNLIKELY((addr & (kShadowCell - 1)) + size > kShadowCell))
    UnalignedMemoryAccess(thr, pc, addr, size, typ | kAccessKeepOnRace);
  else
    MemoryAccess(thr, pc, addr, size, typ | kAccessKeepOnRace);
}

void __tsan_read2_merged(void *addr) {
  MergedAccess(CALLERPC, (uptr)addr, 2, kAccessRead);
}

void __tsan_read4_merged(void *addr) {
  MergedAccess(CALLERPC, (uptr)addr, 4, kAccessRead);
}

void __tsan_read8_merged(void *addr) {
  MergedAccess(CALLERPC, (uptr)addr, 8, kAccessRead);
}

void __tsan_write2_merged(void *addr) {
  MergedAccess(CALLERPC, (uptr)addr, 2, kAccessWrite);
}

void __tsan_write4_merged(void *addr) {
  MergedAccess(CALLERPC, (uptr)addr, 4, kAccessWrite);
}

void __tsan_write8_merged(void *addr) {
  MergedAccess(CALLERPC, (uptr)addr, 8, kAccessWrite);
}

void __tsan_read_range_pc(void *addr, uptr size, void *pc) {
  MemoryAccessRange(cur_thread(), STRIP_PAC_PC(pc), (uptr)addr, size, false);
}

void __tsan_write_range_pc(void *addr, uptr size, void *pc) {
  MemoryAccessRange(cur_thread(), STRIP_PAC_PC(pc), (uptr)addr, size, true);
}

///////////////////////////////////////////////////////////////////////////////
// This is for disabling/enabling TSan instrumentation
// The instrumentation pass erases the calls it sees; these exist for code
// that names them directly and do nothing.
SANITIZER_INTERFACE_ATTRIBUTE void __tsan_disable() {}
SANITIZER_INTERFACE_ATTRIBUTE void __tsan_enable() {}
