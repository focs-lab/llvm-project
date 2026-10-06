//===-- tsan_phase.cpp ----------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Quiet mode (flag phase_guard; design: the handoff notes' redis-phase-guard.md,
// audit A43's question 8). A non-main thread T is quiet from one of its
// releases until its next recorded access. The main thread M skips its plain
// checks (SetPhaseSkip: the fast state's single bit, read by the =fs front
// test) while every other live thread is quiet, not woken, and acknowledged:
// M has acquired the release that began T's quiet period, or a global reset has
// happened since (stock holds no record from before it either).
//
// The trap. At T's release the runtime sets T's ignore bit. Every recording
// path tests that bit before anything else, so T's first recorded access after
// a release lands here (PhaseTrap); the access is then recorded as usual. Every
// recorded access ends quiet, except an atomic or interceptor access to an
// object the spec registered (park-atomic, park-mutex, park-cond), which the
// compiler keeps checked in M: anywhere else such an access, recorded or not,
// could race with a plain access M skipped. Modules whose inline words keep the
// bit (it doubles as the shadow word's is_atomic) cannot be trapped exactly, so
// the mode needs every module to report through __tsan_phase_init with
// features bit 0; a module that calls __tsan_init turns the mode off.
//
// The quiet-end check. When T's quiet period ends, M's bit must not be set, and
// if a skip interval began during the period, T must have acquired M's release
// that ended it. Otherwise: a phase-guard violation (a warning; exit code 66),
// and the mode is off for the rest of the run.
//
// Wakes. A release by any thread on the object a quiet thread last waited on
// (its last acquire load, a mutex it locks, a cond it waits on), a signal on its
// cond, or a blocking call that can return without acquiring, makes the thread
// unready until a newer acknowledged quiet period.
//
//===----------------------------------------------------------------------===//

#include "sanitizer_common/sanitizer_common.h"
#if SANITIZER_LINUX
#  include "sanitizer_common/sanitizer_linux.h"
#endif
#include "sanitizer_common/sanitizer_placement_new.h"
#include "sanitizer_common/sanitizer_stacktrace.h"
#include "tsan_fd.h"
#include "tsan_interface.h"
#include "tsan_rtl.h"

namespace __tsan {

namespace {

struct PhaseThread {
  bool live, ready, quiet, woken, ever_unquiet, attested_start;
  // The first wake since the quiet period began (a restart keeps it): the
  // cause a violation is counted under.
  u8 wake;
  ThreadState *thr;  // while the thread runs; null after it finishes
  uptr start_fn;
  // The release that began the quiet period.
  Sid q_sid;
  Epoch q_epoch;
  u64 q_reset;      // global epoch then
  uptr q_journal;   // the slot journal's length then (a take-over grows it)
  u64 q_skip_gen;   // skip intervals begun before
};

struct Attest {
  u32 kind;
  uptr fn;
  u64 hash;
};
constexpr uptr kMaxAttest = 256;

Mutex phase_mtx;  // leaf: nothing else is locked while it is held
InternalMmapVector<PhaseThread> *threads;
int unready;  // live non-main threads not ready
atomic_uint8_t latch_ok;
bool plain_init_seen;  // a module called __tsan_init (before or after Initialize)
u64 spec_hash;         // the hash every front-test module carries
bool zero_hash_seen;   // a module reported hash 0 (built without a spec)
Attest attests[kMaxAttest];
uptr nattests;
// Where M's last skip interval ended: M's slot and epoch then. A thread that
// leaves its quiet period after a skip began must have acquired a release of M
// made there or later (any later release of M publishes at least that epoch).
bool m_end_valid;
// M's clock where its last skip interval ended (A45a L1): a thread passes the
// check only if its clock dominates it. One entry was not enough after slot
// take-overs; the snapshot is exact in the honest case, where T acquired the
// release that ended the interval. Written and read under phase_mtx.
Epoch m_end_clk[kThreadSlotCount];
u64 m_end_reset;

bool AfterSkipEnd(ThreadState *thr) {
  for (uptr i = 0; i < kThreadSlotCount; i++)
    if (thr->clock.Get(static_cast<Sid>(i)) < m_end_clk[i])
      return false;
  return true;
}
atomic_uint32_t m_bit;  // a copy of M's phase_skip for the quiet-end check
u64 skip_gen;
u64 last_skip_begin;
// Statistics.
atomic_uint64_t stat_quiet_starts, stat_quiet_ends, stat_violations;
// Violations by cause (PhaseThread::wake at the quiet end): no wake event
// since the thread went quiet (a spurious wake, or one the runtime cannot
// see), a release on its wait object or a signal on its cond, a blocking
// call that can return without acquiring.
// The causes of a violation: how a quiet thread was woken, or (on M) a
// synchronous signal handler entered while M skips.
enum WakeCause : u8 {
  kWakeNone,
  kWakeObject,
  kWakeBlocking,
  kViolMainSyncHandler,
  kViolNoCreationEdge,
  kViolLateModule,
  kWakeCauses
};
atomic_uint64_t stat_viol_by_cause[kWakeCauses];
atomic_uint64_t stat_resets;
// A module initialized without features bit 2 (A47a M2), and whether the range
// skip has said that it is off.
atomic_uint8_t ranges_unregistered, ranges_warned;
// A module initialized, or an object registered, after the first
// pthread_create and outside dlopen (A48a L1): the range skip goes off for
// the run, as ranges M skipped before were never ordered with it.
atomic_uint8_t ranges_late, threads_started;
// Whether M has skipped a range since the first pthread_create, or was about
// to: M sets it before it reads the registration table (A51 L2). A module
// initialized, or an object registered, after that point, inside dlopen or not,
// may own bytes such a range covered before they were registered, and the
// start-up regions, attested handlers and lock-scoped accesses that reach them
// never consult the table: a violation (A49a L1). A dlopen run from a start-up
// constructor can initialize a pending DT_NEEDED library, which existed before,
// inside it, so the dlopen exemption gives no protection here (A49a L2).
atomic_uint8_t ranges_skipped_mt;
// Under phase_mtx: the late-module violation was reported (once per run).
bool late_module_reported;
// Modules whose __tsan_phase_init ran after the first pthread_create, in any
// context (stats: inits-after-thread, which reads 0 in every timed arm).
atomic_uint64_t stat_inits_after_thread;
static THREADLOCAL int in_dlopen;  // PhaseDlopen
bool Late() {
  return atomic_load_relaxed(&threads_started) && !in_dlopen;
}
u64 start_ns, first_reset_ns;
// M's eligibility to skip over wall time (phase_guard_stats only), from the
// first pthread_create to exit, as M last classified it at an acquire: able to
// skip; blocked only by threads that are quiet but not acknowledged; blocked
// by an active thread (not quiet, woken, or finished and not joined); latched
// off. A release of M's own ends its skip interval, not its eligibility, so
// the clock is read only when the classification changes. Under phase_mtx.
enum MState : u8 { kMSkip, kMUnack, kMActive, kMOff, kMStates };
bool m_acct;
MState m_state;
u64 m_state_ns, m_ns[kMStates], first_skip_ns;
atomic_uint64_t first_create_ns, first_reset_create_ns;
void NoteMState(MState s) {
  if (!m_acct || s == m_state || !atomic_load_relaxed(&first_create_ns))
    return;
  const u64 now = NanoTime();
  m_ns[m_state] += now - m_state_ns;
  m_state = s;
  m_state_ns = now;
}
enum Mutant {
  kMutantNone,
  kMutantNoAck,
  kMutantNoQuietEndCheck,
  kMutantRefuseMoveEpoch,
  kMutantNoEndWaiver,
  // R2 controls: never set phase_done; set it whatever the thread's quiet
  // state; let the main thread set it at a hook's entry, its bit set.
  kMutantNoDone,
  kMutantDoneIgnoresQuiet,
  kMutantDoneIgnoresMbit,
  // R2: the main thread's done check ignores its bit (A66b L1: the line
  // itself, which the test pause makes reachable).
  kMutantNoMbitCheck,
} mutant;

// Objects registered by __tsan_phase_register (park-atomic, park-mutex and
// park-cond spec lines): count objects of size bytes, stride apart. Written
// under phase_mtx, read without it (an entry is complete before nregs counts
// it).
struct Reg {
  uptr base, count, stride, size;
  u32 kind;  // 1 atomic, 2 mutex, 3 cond; 4 exclude-all, 5 exclude-writes
  // Registered after the first pthread_create and outside dlopen (Late): it
  // counts for M's range skip (OverlapsRegistered), never as an exemption for
  // a quiet thread (Registered), since M may have skipped a range over it
  // before it existed here (A48a L1).
  bool late;
  // The end of the last element (base + size when stride is 0; base when a
  // strided entry has count 0): M's range skip tests it before any division
  // (OverlapsRegistered).
  uptr end;
};
constexpr uptr kMaxRegs = 256;
Reg regs[kMaxRegs];
atomic_uintptr_t nregs;
// The lowest base and the highest end over every entry, written under
// phase_mtx before the entry's nregs release-store, so a reader that sees n
// entries sees bounds that cover them. M's range skip (OverlapsRegistered) runs
// on every range M touches while it skips, most of them heap and stack buffers
// far from the registered globals: one bounds test answers those.
atomic_uintptr_t regs_lo, regs_hi;

// Whether [addr, addr+size) lies in an object of kind 1-3, on which a quiet
// thread's atomic or interceptor access keeps it quiet. Kinds 4 and 5 (excluded
// objects, -tsan-phase-register-excluded) serve only M's range and interceptor
// skip and never exempt a quiet thread: its range write to an exclude-writes
// object must end its quiet period, or a race with M's skipped reads is lost.
bool Registered(uptr addr, uptr size) {
  uptr n = atomic_load(&nregs, memory_order_acquire);
  for (uptr k = 0; k < n; k++) {
    const Reg &r = regs[k];
    if (r.kind < 1 || r.kind > 3 || r.late)
      continue;
    if (addr < r.base)
      continue;
    uptr off = addr - r.base;
    uptr i = r.stride ? off / r.stride : 0;
    if (i >= r.count)
      continue;
    if (off - i * r.stride + size <= r.size)
      return true;
  }
  return false;
}

// Whether [addr, addr+size) overlaps an object M's range skip must leave
// checked: kinds 1-3 (wait objects a quiet thread may touch without ending
// its quiet period), 4 (exclude-all) and, for a write, 5 (exclude-writes).
bool OverlapsRegistered(uptr addr, uptr size, bool write) {
  const uptr end = addr + size;
  uptr n = atomic_load(&nregs, memory_order_acquire);
  if (!n || end <= atomic_load_relaxed(&regs_lo) ||
      addr >= atomic_load_relaxed(&regs_hi))
    return false;
  for (uptr k = 0; k < n; k++) {
    const Reg &r = regs[k];
    if (r.kind < 1 || r.kind > 5 || (r.kind == 5 && !write) || end <= r.base ||
        addr >= r.end)
      continue;
    if (!r.stride) {
      if (r.base + r.size > addr)
        return true;
      continue;
    }
    // the elements i with base + i*stride < end and base + i*stride + size > addr
    uptr i = addr >= r.base + r.size ? (addr - r.base - r.size) / r.stride : 0;
    for (; i < r.count; i++) {
      const uptr lo = r.base + i * r.stride;
      if (lo >= end)
        break;
      if (lo + r.size > addr)
        return true;
    }
  }
  return false;
}

atomic_uint64_t stat_range_skipped;

bool IsMain(ThreadState *thr) { return thr->tid == kMainTid; }

PhaseThread &ThreadOf(Tid tid) {
  if (!threads) {
    threads = (InternalMmapVector<PhaseThread> *)InternalAlloc(
        sizeof(InternalMmapVector<PhaseThread>));
    new (threads) InternalMmapVector<PhaseThread>();
  }
  if (tid >= threads->size())
    threads->resize(tid + 1);  // zero-initialized: not live
  return (*threads)[tid];
}

// Why the mode latched off: the first cause, for the stats line and the
// table-full warnings (a bare latch=off cannot be told apart from a refused
// spec or a violation).
enum LatchCause : u32 {
  kLatchNone,
  kLatchPlainInit,
  kLatchNoQuietWords,
  kLatchSpecHash,
  kLatchBadAttest,
  kLatchAttestTable,
  kLatchRegisterTable,
  kLatchCompiler,
  kLatchViolation,
  kLatchBadRegisterKind,
  kLatchSelfOff,
  kLatchSelfOffCost,
  kLatchFdUnseenFree,
};
const char *const kLatchCauseName[] = {
    "none",
    "plain-init",
    "no-quiet-words",
    "spec-hash",
    "bad-attest",
    "attest-table-full",
    "register-table-full",
    "compiler-latch-off",
    "violation",
    "bad-register-kind",
    "self-off",
    "self-off-cost",
    "fd-unseen-free",
};
atomic_uint32_t latch_cause;

void LatchOff(LatchCause cause) {
  u32 none = kLatchNone;
  atomic_compare_exchange_strong(&latch_cause, &none, cause,
                                 memory_order_relaxed);
  atomic_store_relaxed(&latch_ok, 0);
}

// Once per table and run, under phase_mtx: a full table is a capacity limit,
// not a property of the program, so it is said even without the stats flag.
bool attest_table_warned, register_table_warned;
// Under phase_mtx: whether this is the table's first overflow. The caller
// prints after unlocking (PrintTableFull): a print can raise SIGPIPE, and a
// handler on this thread would take phase_mtx again (PhaseHandlerEnter).
bool ClaimTableFullWarning(bool &warned) {
  if (warned)
    return false;
  warned = true;
  return true;
}
void PrintTableFull(const char *table, uptr entries) {
  Printf("ThreadSanitizer: phase guard: the %s table is full (%zu entries); "
         "the mode is off for this run\n",
         table, entries);
}

bool Attested(u32 kind, uptr fn) {
  if (!spec_hash)
    return false;
  for (uptr i = 0; i < nattests; i++)
    if (attests[i].kind == kind && attests[i].fn == fn &&
        attests[i].hash == spec_hash)
      return true;
  return false;
}

// The length of a slot's journal: one entry per thread attach since the last
// reset. Read without the slot's lock; a concurrent attach of another thread
// cannot have released anything yet, so either value is safe.
uptr JournalLen(Sid sid) {
  return ctx->slots[static_cast<uptr>(sid)].journal.Size();
}

void SetUnready(PhaseThread &t) {
  if (t.live && t.ready) {
    t.ready = false;
    unready++;
  }
}

// M's bit off (M only).
void ClearSkip(ThreadState *thr) {
  if (thr->phase_skip) {
    m_end_valid = true;
    for (uptr i = 0; i < kThreadSlotCount; i++)
      m_end_clk[i] = thr->clock.Get(static_cast<Sid>(i));
    m_end_reset = ctx->global_epoch;
    SetPhaseSkip(thr, false);
    atomic_store_relaxed(&m_bit, 0);
  }
}

// A latch reached on M clears M's bit at once (A45a R1), so M stops skipping
// with the latch, not at its next sync. A latch on another thread leaves M
// skipping until then; a quiet thread that wakes meanwhile meets the check's
// m_bit branch, which runs after a latch. Caller holds phase_mtx.
void LatchOffHere(LatchCause cause) {
  LatchOff(cause);
  ThreadState *thr = cur_thread();
  if (IsMain(thr)) {
    ClearSkip(thr);
    NoteMState(kMOff);
  }
}

bool Acknowledged(ThreadState *m, const PhaseThread &t) {
  if (mutant == kMutantNoAck)
    return true;
  // The compiler checked the thread's start-up, which covers its first quiet
  // period only: a period restarted after a wake (PhaseRelease's restart keeps
  // the wake) follows code run since the wake, and needs M's acknowledgment.
  if (t.attested_start && !t.ever_unquiet && t.wake == kWakeNone)
    return true;
  // The epoch first, then resetting (DoResetImpl sets resetting before it
  // moves the epoch): a new epoch with resetting clear means the wipe is done
  // (A47a L2).
  const uptr global_epoch = __atomic_load_n(&ctx->global_epoch, __ATOMIC_ACQUIRE);
  if (__atomic_load_n(&ctx->resetting, __ATOMIC_ACQUIRE))
    return false;  // a reset in progress: the old records may be there yet (A45a L2)
  if (t.q_reset != global_epoch)
    return true;  // a reset since: no record of T from before it is left
  if (JournalLen(t.q_sid) != t.q_journal)
    return false;  // the slot changed hands: its clock entry may not be T's
  return m->clock.Get(t.q_sid) >= t.q_epoch;
}

// M's evaluation at one of its acquires (M only): the unready threads, then
// the bit.
// Self-off (flag phase_guard_selfoff_ms): a run in which the main thread has
// begun no skip interval that long after its first thread creation pays the
// hooks for nothing, so the mode latches off (cause self-off) and phase_on is
// cleared, which turns every hook into its not-taken test. Sound as any
// latch: no interval has begun since the first creation, so M has skipped
// nothing since; a thread still quiet keeps its trap, which the access paths
// still take (phase_traps, never cleared) and which ends its period, with the
// check, at its next recorded access. Caller holds phase_mtx; the clock is
// read on one call in 256.
// Only intervals begun after the first thread creation count, and the time
// runs from it (A62 P1): an acquire by M while it is the only thread begins
// an interval that ends at M's next release or at the first creation
// (PhaseThreadCreated clears M's bit); what M skipped in it is ordered before
// every thread created with an edge, so turning off after it is as sound as
// before it. A thread created without one (under ignore_sync) is not ordered
// after it: ThreadCreate checks that creation whenever traps are on, with the
// hooks off too (PhaseCreateWithoutEdge, A62b M1).
// The same holds for a latch of any other cause through which M never
// skipped since the first creation: the hooks go off at the next one that
// runs. A program whose modules carry no phase guard latches at
// initialization (plain-init) and would otherwise pay the hooks for its whole
// run with phase_guard on. Not after a no-quiet-words latch: with the hooks
// on, a thread's first real release ends its start-up trap and a creation or
// handler ends its quiet period early; with them off its ignore bit would stay
// set until its next recorded access, longer for an inline word that keeps
// bit 31 to meet (the A47a L4 window, A62b L4). That latch comes only from a
// mixed build.
// Self-off by cost (flag phase_guard_selfoff_cost_ns): M skips, but what it
// saves is small against what the other threads pay to enter and leave their
// quiet periods (a worker pool that blocks at every request: PhaseRelease and
// the trap that ends the period, on every request). Over windows of
// phase_guard_selfoff_ms from the first thread creation, the benefit is M's CPU
// time while it may skip (M's thread CPU clock times the share of the window M
// spent able to skip, as NoteMState accounts it), the cost the quiet periods
// begun. kCostWindows consecutive windows, each with at least kCostMinRate
// periods per second and a benefit per period below the flag, latch off
// (cause self-off-cost); a window above it starts the count again, so one
// odd window (M blocked during a warm-up) does not decide the run (A62c L5).
// A window whose clock read fails gives no verdict (after a fork the child
// reads a thread that is not there; a seccomp filter may refuse the call).
// The benefit is a product of window averages, not M's CPU time inside its
// able-to-skip time: it underestimates where M's CPU falls mostly inside that
// time (by the share), and overestimates through the share itself, which a
// release by M does not end; the threshold sits two orders of magnitude below
// Redis's ratio. The checks M skips are not counted: compiled code obeys M's
// bit inline and never calls in, or calls a phase entry that returns at once
// (R3), which the estimate takes as free, so it overestimates the benefit
// there: precision only, since the cost inputs only set cost_due. The latch
// is taken only while M's bit is clear (read under phase_mtx, which M's
// Evaluate needs to set it), so no
// skipping follows it at all. Without that gate it would still be sound, as
// every latch on another thread is: the m_bit branch of the quiet-end check
// covers M's remaining skip (A62c L4). The hooks stay on (M skipped since the
// first creation), and take their latched exits (hooks_settled).
u64 selfoff_cost_ns;   // the threshold, ns of M's skipping CPU per period
u64 cost_ratio_ns = ~0ull;  // the last window's ratio (stats), ~0: none yet
u32 cost_low;          // consecutive windows below the threshold
bool cost_due;         // kCostWindows of them, waiting for M's bit
bool win_ok;           // the window's first clock read succeeded
u64 win_t0, win_cpu0, win_skip0, win_qs0;
constexpr u64 kCostMinRate = 1000;  // periods per second below which cost is noise
constexpr u32 kCostWindows = 2;
tid_t m_os_tid;
// M's thread CPU time, false if the clock cannot be read.
bool MThreadCpuNs(u64 *ns) {
#if SANITIZER_LINUX
  // CPUCLOCK_SCHED of a thread: MAKE_THREAD_CPUCLOCK(tid, 2) | CPUCLOCK_PERTHREAD.
  struct {
    s64 sec, nsec;
  } ts = {0, 0};
  const int clk =
      static_cast<int>(~static_cast<u32>(m_os_tid) << 3) | 6;
  if (internal_iserror(internal_clock_gettime(clk, &ts)))
    return false;
  *ns = static_cast<u64>(ts.sec) * 1000000000ull + static_cast<u64>(ts.nsec);
  return true;
#else
  return false;
#endif
}
u64 MSkipNs(u64 now) {
  return m_ns[kMSkip] + (m_state == kMSkip ? now - m_state_ns : 0);
}
void CostWindowBegin(u64 now) {
  win_t0 = now;
  win_ok = MThreadCpuNs(&win_cpu0);
  win_skip0 = MSkipNs(now);
  win_qs0 = atomic_load_relaxed(&stat_quiet_starts);
}

// Any latch (hooks_settled): set once a latch is known to keep the hooks on,
// after which a non-main thread's PhaseRelease and PhaseCondSignal return
// before taking phase_mtx (their remaining work after a latch: waking quiet
// threads, which only M's evaluations and new periods use, and neither
// follows a latch). Once settled, wakes go unrecorded, so a violation found
// after it may name its cause as "no wake" (spurious-or-unseen) where with the
// hooks on it would read wait-object (A62c L2).
atomic_uint8_t hooks_settled;
// Some module was initialized without quiet words (__tsan_phase_init, features
// bit 0): the hooks must stay on, whatever latched first (A62b L4, A62c L1).
atomic_uint8_t no_quiet_words_seen;

u64 selfoff_ns, selfoff_t0, selfoff_gen0;
u32 selfoff_tick;
void MaybeSelfOff() {
  if (!atomic_load_relaxed(&latch_ok)) {
    if ((skip_gen == 0 || (selfoff_t0 && skip_gen == selfoff_gen0)) &&
        !atomic_load_relaxed(&no_quiet_words_seen))
      __atomic_store_n(&phase_on, false, __ATOMIC_RELAXED);
    else
      atomic_store(&hooks_settled, 1, memory_order_release);
    return;
  }
  if (!selfoff_ns || !selfoff_t0)
    return;
  if (cost_due && !atomic_load_relaxed(&m_bit)) {
    LatchOff(kLatchSelfOffCost);
    atomic_store(&hooks_settled, 1, memory_order_release);
    return;
  }
  if (++selfoff_tick & 255)
    return;
  const u64 now = NanoTime();
  if (skip_gen == selfoff_gen0) {
    if (now - selfoff_t0 < selfoff_ns)
      return;
    LatchOff(kLatchSelfOff);
    __atomic_store_n(&phase_on, false, __ATOMIC_RELAXED);
    return;
  }
  if (!selfoff_cost_ns || !m_acct)
    return;
  if (!win_t0 || win_t0 < selfoff_t0) {
    CostWindowBegin(now);
    return;
  }
  const u64 wall = now - win_t0;
  if (wall < selfoff_ns)
    return;
  u64 cpu1;
  const bool ok = win_ok && MThreadCpuNs(&cpu1) && cpu1 >= win_cpu0;
  const u64 skip = MSkipNs(now) - win_skip0;
  const u64 qs = atomic_load_relaxed(&stat_quiet_starts) - win_qs0;
  const u64 cpu = ok ? cpu1 - win_cpu0 : 0;
  CostWindowBegin(now);
  if (!ok)
    return;  // no verdict
  // cpu * skip / wall without overflow: the share in 1/1024ths.
  const u64 benefit = cpu / 1024 * (skip * 1024 / wall);
  cost_ratio_ns = qs ? benefit / qs : ~0ull;
  if (qs * 1000000000ull / wall >= kCostMinRate &&
      cost_ratio_ns < selfoff_cost_ns) {
    if (++cost_low >= kCostWindows)
      cost_due = true;
  } else {
    cost_low = 0;
  }
}

void Evaluate(ThreadState *m) {
  MaybeSelfOff();
  if (!atomic_load_relaxed(&latch_ok)) {
    ClearSkip(m);
    NoteMState(kMOff);
    return;
  }
  bool active = false, unack = false;  // what keeps the unready threads so
  if (unready && threads) {
    for (uptr i = 0; i < threads->size(); i++) {
      PhaseThread &t = (*threads)[i];
      if (!t.live || t.ready)
        continue;
      if (t.quiet && !t.woken && Acknowledged(m, t)) {
        t.ready = true;
        unready--;
      } else if (t.quiet && !t.woken) {
        unack = true;
      } else {
        active = true;
      }
    }
  }
  if (unready) {
    ClearSkip(m);  // a thread woken while M skipped: stop at the next acquire
    NoteMState(unack && !active ? kMUnack : kMActive);
    return;
  }
  NoteMState(kMSkip);
  if (!m->phase_skip) {
    if (m_acct && !first_skip_ns && atomic_load_relaxed(&first_create_ns))
      first_skip_ns = NanoTime();
    skip_gen++;
    last_skip_begin = static_cast<u64>(m->fast_state.epoch());
    atomic_store_relaxed(&m_bit, 1);
    SetPhaseSkip(m, true);
  }
}

// A release by any thread on addr wakes the quiet threads that last waited on
// it (other than the releaser).
void WakeWaiters(uptr addr, Tid releaser) {
  if (!threads)
    return;
  for (uptr i = 0; i < threads->size(); i++) {
    PhaseThread &t = (*threads)[i];
    if (!t.live || !t.quiet || i == releaser || !t.thr)
      continue;
    if (atomic_load_relaxed(&t.thr->phase_wait_addr) == addr) {
      t.woken = true;
      if (t.wake == kWakeNone)
        t.wake = kWakeObject;
      SetUnready(t);
    }
  }
}

void Violation(ThreadState *thr, const char *why, int cause, uptr pc, uptr addr,
               uptr size) {
  static const char *const kCause[kWakeCauses] = {
      ("no wake since it went quiet: a spurious wake or one the runtime "
       "does not see (after a latch, wakes are no longer recorded)"),
      "woken by a release on its wait object or a signal on its cond",
      "woken by a blocking call that can return without acquiring",
      "a synchronous signal handler on the main thread while it skips",
      "a thread created without a creation edge",
      "a module initialized after the main thread skipped a range"};
  atomic_fetch_add(&stat_violations, 1, memory_order_relaxed);
  atomic_fetch_add(&stat_viol_by_cause[cause], 1, memory_order_relaxed);
  LatchOff(kLatchViolation);
  bool open = atomic_load_relaxed(&m_bit);
  ScopedErrorReportLock l;
  Printf("==================\nWARNING: ThreadSanitizer: phase-guard violation "
         "(pid=%d)\n  Thread T%d ends its quiet period (%s) %s; the main "
         "thread's last skip interval began at its epoch %llu%s.\n",
         (int)internal_getpid(), (int)thr->tid, why,
         open ? "while the main thread is skipping"
              : "without having acquired the main thread's release that "
                "ended the skip",
         last_skip_begin, open ? " and is still open" : "");
  Printf("  Cause: %s.\n", kCause[cause]);
  if (addr)
    Printf("  The access: %zu byte(s) at %p, at:\n", size, (void *)addr);
  PrintCurrentStack(thr, pc);
  Printf("  A race with an access the main thread skipped may have gone "
         "unreported in the current phase.\n"
         "  The phase guard is off for the rest of the run.\n"
         "==================\n");
  ctx->nreported++;
}

// T's quiet period ends (T only, non-main). Returns 0, or on a violation its
// cause + 1.
int EndQuietLocked(ThreadState *thr, PhaseThread &t) {
  if (thr->phase_quiet == 2)
    t.ever_unquiet = true;  // a recorded event after the start-up region: the waiver ends
  thr->phase_quiet = 0;
  if (thr->ignore_reads_and_writes == 0)
    thr->fast_state.ClearIgnoreBit();
  if (!t.quiet)
    return 0;
  atomic_fetch_add(&stat_quiet_ends, 1, memory_order_relaxed);
  bool violation = false;
  // The check runs after a latch too, unless the latch was itself a
  // violation (reported, and the guard is off): a latch stops new skips, but a
  // skip interval that began before it may still be open or uncovered, and T's
  // access now could race with an access M skipped there.
  if (mutant != kMutantNoQuietEndCheck &&
      atomic_load_relaxed(&latch_cause) != kLatchViolation) {
    if (atomic_load_relaxed(&m_bit))
      violation = true;  // M is skipping now
    else if (skip_gen != t.q_skip_gen &&
             !(m_end_valid &&
               ((m_end_reset != __atomic_load_n(&ctx->global_epoch,
                                                __ATOMIC_ACQUIRE) &&
                 !__atomic_load_n(&ctx->resetting, __ATOMIC_ACQUIRE)) ||
                AfterSkipEnd(thr))))
      violation = true;  // a skip began in T's period; T is not ordered after it
  }
  t.quiet = false;
  t.ever_unquiet = true;
  SetUnready(t);
  return violation ? t.wake + 1 : 0;
}

}  // namespace

bool phase_on;
bool phase_traps;

void PhaseInit() {
  phase_on = flags()->phase_guard;
  phase_traps = phase_on;
  selfoff_ns = flags()->phase_guard_selfoff_ms > 0
                   ? static_cast<u64>(flags()->phase_guard_selfoff_ms) * 1000000
                   : 0;
  const char *m = flags()->phase_guard_test_mutant;
  if (!m || !m[0])
    mutant = kMutantNone;
  else if (!internal_strcmp(m, "no-ack"))
    mutant = kMutantNoAck;
  else if (!internal_strcmp(m, "no-unpark-check"))
    mutant = kMutantNoQuietEndCheck;
  else if (!internal_strcmp(m, "refuse-move-epoch"))
    mutant = kMutantRefuseMoveEpoch;
  else if (!internal_strcmp(m, "no-end-waiver"))
    mutant = kMutantNoEndWaiver;
  else if (!internal_strcmp(m, "no-done"))
    mutant = kMutantNoDone;
  else if (!internal_strcmp(m, "done-ignores-quiet"))
    mutant = kMutantDoneIgnoresQuiet;
  else if (!internal_strcmp(m, "done-ignores-mbit"))
    mutant = kMutantDoneIgnoresMbit;
  else if (!internal_strcmp(m, "no-mbit-check"))
    mutant = kMutantNoMbitCheck;
  else {
    Printf("ThreadSanitizer: phase_guard_test_mutant=%s: expected no-ack, "
           "no-unpark-check, refuse-move-epoch, no-end-waiver, no-done, "
           "done-ignores-quiet, done-ignores-mbit or no-mbit-check\n", m);
    Die();
  }
  // A latch recorded before initialization (a registration or attest that
  // found its table full in an earlier constructor) stays latched.
  if (plain_init_seen)
    LatchOff(kLatchPlainInit);
  else if (atomic_load_relaxed(&latch_cause) == kLatchNone)
    atomic_store_relaxed(&latch_ok, 1);
  start_ns = NanoTime();
  selfoff_cost_ns = flags()->phase_guard_selfoff_cost_ns > 0
                        ? static_cast<u64>(flags()->phase_guard_selfoff_cost_ns)
                        : 0;
  m_os_tid = GetTid();  // Initialize runs on the main thread
  // M's eligibility is accounted for the stats line and for the cost test.
  m_acct = phase_on &&
           (flags()->phase_guard_stats || (selfoff_ns && selfoff_cost_ns));
}

// R2: called after the body of PhaseRelease or PhaseAcquire, so the call that
// sets phase_done still runs in full (a phase-2 thread's first release ends
// its start-up trap first, and the main thread's acquire has run Evaluate,
// which cleared its bit and noted kMOff). hooks_settled is stored with release,
// under phase_mtx, after latch_ok was read or stored 0, and read here with
// acquire: a thread that reads it set reads latch_ok clear, so it can arm
// nothing again (PhaseRelease and __tsan_phase_startup_end re-check latch_ok
// under phase_mtx). A violation latch stores latch_ok outside phase_mtx; there
// the argument rests on latch_ok's coherence (0, 1, then 0, never back).
// no_quiet_words_seen is defence in depth: the hazard it names (A62b L4) needs
// a quiet thread, which is never done.
static void PhaseMaybeDone(ThreadState *thr) {
  if (thr->phase_done || mutant == kMutantNoDone)
    return;
  if (!atomic_load(&hooks_settled, memory_order_acquire) ||
      atomic_load_relaxed(&no_quiet_words_seen))
    return;
  if (mutant != kMutantDoneIgnoresQuiet &&
      (thr->phase_quiet || thr->phase_attested_handler))
    return;
  if (IsMain(thr)) {
    // An acquire's Evaluate may have set the bit before another thread
    // latched and settled the hooks: not done, and M's next acquire clears
    // the bit (A66 condition 5).
    if (thr->phase_skip && mutant != kMutantNoMbitCheck)
      return;
    // M's eligibility split stops at done: record it off (A66 condition 7).
    Lock l(&phase_mtx);
    NoteMState(kMOff);
  }
  thr->phase_done = 1;
}

// The mutant done-ignores-mbit: M becomes done at a hook's entry, its bit
// still set, and skips that hook's body (which would clear the bit).
static bool PhaseDoneAtEntryMutant(ThreadState *thr) {
  if (mutant != kMutantDoneIgnoresMbit || !IsMain(thr) ||
      !atomic_load(&hooks_settled, memory_order_acquire))
    return false;
  thr->phase_done = 1;
  return true;
}

static void PhaseReleaseBody(ThreadState *thr, uptr addr);
static void PhaseAcquireBody(ThreadState *thr, uptr addr, bool learn_wait);

void PhaseRelease(ThreadState *thr, uptr addr) {
  thr->phase_hook_calls++;
  if (PhaseDoneAtEntryMutant(thr))
    return;
  PhaseReleaseBody(thr, addr);
  PhaseMaybeDone(thr);
}

// phase_guard_test_done_pause (tests only): the window between an acquire's
// Evaluate setting M's bit and M's done check, held open once so that another
// thread can latch and settle the hooks in it.
atomic_uint8_t done_paused, done_resume;
static void PhaseTestDonePause(ThreadState *thr) {
  static atomic_uint8_t once;
  if (!thr->phase_skip || atomic_exchange(&once, 1, memory_order_relaxed))
    return;
  atomic_store(&done_paused, 1, memory_order_release);
  for (int i = 0; i < 10000 && !atomic_load(&done_resume, memory_order_acquire);
       i++)
    internal_usleep(1000);
  atomic_store(&done_paused, 0, memory_order_relaxed);
}

void PhaseAcquire(ThreadState *thr, uptr addr, bool learn_wait) {
  thr->phase_hook_calls++;
  if (PhaseDoneAtEntryMutant(thr))
    return;
  PhaseAcquireBody(thr, addr, learn_wait);
  if (UNLIKELY(flags()->phase_guard_test_done_pause) && IsMain(thr))
    PhaseTestDonePause(thr);
  PhaseMaybeDone(thr);
}

static void PhaseReleaseBody(ThreadState *thr, uptr addr) {
  if (atomic_load_relaxed(&hooks_settled) && !IsMain(thr) &&
      thr->phase_quiet != 2)
    return;  // latched, the hooks kept on: nothing left to do (hooks_settled)
  Lock l(&phase_mtx);
  MaybeSelfOff();
  WakeWaiters(addr, thr->tid);
  if (IsMain(thr)) {
    ClearSkip(thr);  // before the release's increment: this epoch is published
    return;
  }
  // A real release ends the start-up trap; the first quiet period begins
  // under the waiver, as before __tsan_phase_startup_end existed.
  if (thr->phase_quiet == 2) {
    thr->phase_quiet = 0;
    if (!thr->ignore_reads_and_writes)
      thr->fast_state.ClearIgnoreBit();
  }
  // Latched off: no new trap (A45a R5). A trap armed before the latch still
  // fires and is checked.
  if (!atomic_load_relaxed(&latch_ok))
    return;
  PhaseThread &t = ThreadOf(thr->tid);
  if (!t.live || (t.quiet && !t.woken))
    return;  // a period already open keeps its first release
  // A woken thread that releases again before any recorded access begins a
  // newer period, which M can acknowledge; the quiet-end check stays owed for
  // every skip begun since the first period began (q_skip_gen is kept).
  bool restart = t.quiet;
  t.quiet = true;
  t.woken = false;
  if (!restart) {
    t.q_skip_gen = skip_gen;
    t.wake = kWakeNone;
  }
  t.q_sid = thr->fast_state.sid();
  t.q_epoch = thr->fast_state.epoch();
  t.q_reset = ctx->global_epoch;
  t.q_journal = JournalLen(t.q_sid);
  if (restart)
    return;
  thr->phase_quiet = 1;
  thr->fast_state.SetIgnoreBit();
  atomic_fetch_add(&stat_quiet_starts, 1, memory_order_relaxed);
}

static void PhaseAcquireBody(ThreadState *thr, uptr addr, bool learn_wait) {
  if (!IsMain(thr)) {
    if (learn_wait)
      atomic_store_relaxed(&thr->phase_wait_addr, addr);
    return;
  }
  Lock l(&phase_mtx);
  Evaluate(thr);
}

void PhaseWaitOn(ThreadState *thr, uptr addr) {
  thr->phase_hook_calls++;
  if (!IsMain(thr))
    atomic_store_relaxed(&thr->phase_wait_addr, addr);
}

void PhaseCondSignal(ThreadState *thr, uptr cond) {
  thr->phase_hook_calls++;
  if (thr->ignore_sync)
    return;  // a signal TSan does not see either: no wake (wakes are precision)
  if (atomic_load_relaxed(&hooks_settled) && !IsMain(thr))
    return;  // latched: no evaluation or new period uses a wake (hooks_settled)
  Lock l(&phase_mtx);
  WakeWaiters(cond, thr->tid);
  if (IsMain(thr))
    ClearSkip(thr);  // M's signal is no release, but M wakes someone
}

void PhaseBlocking(ThreadState *thr) {
  thr->phase_hook_calls++;
  if (!thr->phase_quiet || IsMain(thr))
    return;
  Lock l(&phase_mtx);
  PhaseThread &t = ThreadOf(thr->tid);
  if (t.quiet) {
    t.woken = true;  // it may return without acquiring
    if (t.wake == kWakeNone)
      t.wake = kWakeBlocking;
    SetUnready(t);
  }
}

// Moves the calling thread's epoch on, so that a trap armed after it meets no
// record the thread left at the epoch it arms in: MemoryAccess and compiled
// code run their hit test ahead of the trap's mask test, and a trapped access
// equal to such a record would never reach the trap (A47a M1). Defence in
// depth: the records an armed thread leaves at its epoch are of registered,
// lock-scoped or (in an attested handler) frozen objects, whose hit loses no
// check; where that premise fails, the move turns a repeat of the same access
// into a violation (A62b L2). A release arms
// with the epoch moving right after PhaseRelease; the arming sites that are no
// release (__tsan_phase_startup_end, PhaseHandlerExit) call this first, and
// so does a failed release CAS. False if the epoch cannot move here (the
// thread's ignore_sync, a blocking call, where the slot may not be locked, or
// an overflow): the caller then arms nothing and ends the waiver or the quiet
// period, with its check. (At a handler's exit neither ignore_sync nor
// in_blocking_func is the interrupted code's: the epoch moves, which is as
// sound as a sync operation inside the handler.) Mutants, tests only:
// refuse-move-epoch answers false, and so does no-end-waiver, which also keeps __tsan_phase_startup_end from
// ending the waiver where it arms nothing (the control for A62 L1).
bool PhaseMoveEpoch(ThreadState *thr) {
  if (UNLIKELY(mutant == kMutantRefuseMoveEpoch ||
               mutant == kMutantNoEndWaiver))
    return false;
  if (thr->ignore_sync ||
      atomic_load(&thr->in_blocking_func, memory_order_relaxed))
    return false;
  SlotLocker locker(thr, true);
  if (EpochOverflow(EpochInc(thr->fast_state.epoch())))
    return false;
  IncrementEpoch(thr);
  return true;
}

bool PhaseTrap(ThreadState *thr, uptr pc, uptr addr, uptr size, bool may_stay) {
  if (!thr->phase_quiet || thr->ignore_reads_and_writes)
    return false;  // a real ignore region: an ignored access, never checked
  // An atomic or interceptor access stays quiet only on a registered object,
  // whose every access by M the compiler keeps checked: anywhere else it
  // could race with an access M skipped, and it is checked as a plain one.
  // The start-up trap (phase_quiet 2) follows the same rule: any other
  // recorded access ends the waiver, but a release's own access to its
  // registered object (cond_wait's read of the cond, MutexUnlock's of the
  // mutex, an atomic store's) does not, as it comes before the release that
  // opens the first quiet period (A47a P1).
  if (!(may_stay && Registered(addr, size)) && !IsMain(thr)) {
    int violation;
    {
      Lock l(&phase_mtx);
      violation = EndQuietLocked(thr, ThreadOf(thr->tid));
    }
    if (violation)
      Violation(thr, "a recorded access", violation - 1, pc, addr, size);
  }
  // Recorded; an access that stays quiet leaves the ignore bit set.
  return true;
}

void PhaseQuietEnd(ThreadState *thr, const char *why) {
  if (!thr->phase_quiet || IsMain(thr))
    return;
  int violation;
  {
    Lock l(&phase_mtx);
    violation = EndQuietLocked(thr, ThreadOf(thr->tid));
  }
  if (violation)
    Violation(thr, why, violation - 1, StackTrace::GetCurrentPc(), 0, 0);
}

// A longjmp on a thread inside an attested handler: the handler's frames may be
// unwound without PhaseHandlerExit, which would leave T quiet with the ignore
// bit the handler entry cleared, so its accesses would be recorded without
// ending its quiet period. The period ends here, with the check.
void PhaseLongJmp(ThreadState *thr) {
  if (!thr->phase_attested_handler)
    return;
  thr->phase_attested_handler = 0;
  PhaseQuietEnd(thr, "a longjmp out of an attested signal handler");
}

// M while it skips: -tsan-phase-hoist-front reads M's skip bit at function
// entry and after each call or atomic, so the bit may change only inside the
// runtime calls M makes. A synchronous signal's handler runs at the faulting
// instruction; a release in it would clear the bit while M's code keeps the
// stale value until its next call. Loud, and the guard is off for the run.
static void LoudViolation(ThreadState *thr, WakeCause cause, const char *what) {
  atomic_fetch_add(&stat_violations, 1, memory_order_relaxed);
  atomic_fetch_add(&stat_viol_by_cause[cause], 1, memory_order_relaxed);
  {
    Lock l(&phase_mtx);
    LatchOff(kLatchViolation);
    if (IsMain(thr))
      ClearSkip(thr);
  }
  ScopedErrorReportLock l;
  Printf("==================\nWARNING: ThreadSanitizer: phase-guard violation "
         "(pid=%d)\n  Thread T%d %s, at:\n",
         (int)internal_getpid(), (int)thr->tid, what);
  PrintCurrentStack(thr, StackTrace::GetCurrentPc());
  Printf("  The phase guard is off for the rest of the run.\n"
         "==================\n");
  ctx->nreported++;
}

static void MainSyncHandler(ThreadState *thr) {
  atomic_fetch_add(&stat_violations, 1, memory_order_relaxed);
  atomic_fetch_add(&stat_viol_by_cause[kViolMainSyncHandler], 1,
                   memory_order_relaxed);
  {
    Lock l(&phase_mtx);
    LatchOff(kLatchViolation);
    ClearSkip(thr);
  }
  ScopedErrorReportLock l;
  Printf("==================\nWARNING: ThreadSanitizer: phase-guard violation "
         "(pid=%d)\n  The main thread enters a synchronous signal handler "
         "while it skips its checks; a release in the handler would end the "
         "skip while the code it interrupted still skips, at:\n",
         (int)internal_getpid());
  PrintCurrentStack(thr, StackTrace::GetCurrentPc());
  Printf("  The phase guard is off for the rest of the run.\n"
         "==================\n");
  ctx->nreported++;
}

// M's range checks while it skips (phase_guard_ranges): a range access in a
// skip interval is ordered with every quiet thread's recorded access exactly
// as an inline check there is; objects quiet threads may touch without ending
// their quiet period (kinds 1-3), and excluded ones, stay checked.
// Set around a lock-scoped access (PhaseLockScoped): its range goes through
// the ordinary range path, which must not skip it (A47b H4).
static THREADLOCAL bool in_lock_scoped;

bool PhaseRangeSkips(ThreadState *thr, uptr addr, uptr size, bool write) {
  if (!flags()->phase_guard_ranges || in_lock_scoped)
    return false;
  // A range overlapping nothing registered is skippable only if every module
  // registered what M must keep checked; otherwise ranges stay checked, said
  // once (A47a M2).
  if (atomic_load_relaxed(&ranges_unregistered)) {
    if (atomic_exchange(&ranges_warned, 1, memory_order_relaxed) == 0)
      Printf("ThreadSanitizer: phase guard: phase_guard_ranges ignored: a "
             "module was built without -tsan-phase-register-excluded\n");
    return false;
  }
  if (atomic_load_relaxed(&ranges_late)) {
    if (atomic_exchange(&ranges_warned, 1, memory_order_relaxed) == 0)
      Printf("ThreadSanitizer: phase guard: phase_guard_ranges off: a module "
             "was initialized after a thread was created, outside dlopen\n");
    return false;
  }
  // Announce the skip before reading the table, and a registration publishes
  // its entry before reading the flag, each with a full fence between (A51
  // L2): of a concurrent range and registration, at least one sees the other,
  // so the range is checked against the entry or the registration is loud.
  // A range the table then keeps checked leaves the flag set: a spurious
  // late-module report, never a lost one. The fence is needed once: every
  // later read of the table follows it in M's program order.
  if (atomic_load_relaxed(&threads_started) &&
      !atomic_load_relaxed(&ranges_skipped_mt)) {
    atomic_store_relaxed(&ranges_skipped_mt, 1);
    atomic_thread_fence(memory_order_seq_cst);
  }
  // A latch stops the range skip at once (A55 L2). A latch on another thread
  // leaves M's bit set until M's next acquire, release or thread creation, and
  // a module that registers nothing (a plain one, say) gives the table nothing
  // to keep checked, so a range skipped after the latch would be checked
  // against nothing. The fence above pairs with LateAfterRangeSkip's: either
  // the latching thread sees M's flag and reports, or M sees the latch here.
  if (!atomic_load_relaxed(&latch_ok))
    return false;
  if (OverlapsRegistered(addr, size, write))
    return false;
  // Only M gets here (the range skip runs while M skips): a plain increment,
  // not a locked one, on every range M skips.
  atomic_store_relaxed(&stat_range_skipped,
                       atomic_load_relaxed(&stat_range_skipped) + 1);
  return true;
}

// A module entry (init or registration) after the first pthread_create while
// M has skipped a range since then (A49a L1, L2). Whether the mode is still on
// does not matter (A51 L1): a latch that reports nothing (a compiler latch-off,
// a plain __tsan_init, a full table) stops new skips, not the ranges M skipped
// before it, which were never checked against this module. Reported once, and
// not after another violation (reported, and the guard is off). Caller holds
// phase_mtx, after publishing any entry it adds (A51 L2); it reports after
// unlocking (LoudViolation takes phase_mtx).
bool LateAfterRangeSkip() {
  atomic_thread_fence(memory_order_seq_cst);
  if (late_module_reported || !atomic_load_relaxed(&threads_started) ||
      !atomic_load_relaxed(&ranges_skipped_mt) ||
      atomic_load_relaxed(&latch_cause) == kLatchViolation)
    return false;
  late_module_reported = true;
  return true;
}
static void LateModuleViolation() {
  LoudViolation(cur_thread(), kViolLateModule,
                "initializes a module, or registers its objects, after the main "
                "thread skipped a range since the first thread was created; "
                "that range was never checked against them");
}

void PhaseHandlerEnter(ThreadState *thr, uptr handler, bool sync) {
  if (IsMain(thr)) {
    if (sync && thr->phase_skip)
      MainSyncHandler(thr);
    return;
  }
  int violation = 0;
  {
    Lock l(&phase_mtx);
    PhaseThread &t = ThreadOf(thr->tid);
    const bool attested = Attested(2, handler);
    // An unattested handler while the attested start has not ended: the
    // start region never checked it, so the waiver ends, whatever phase_quiet
    // is (A47b M3); its accesses are recorded as usual.
    if (!attested && t.attested_start && !t.ever_unquiet)
      t.ever_unquiet = true;
    if (!thr->phase_quiet)
      return;
    if (attested) {
      thr->phase_attested_handler++;  // stays quiet; its accesses are recorded
      return;
    }
    violation = EndQuietLocked(thr, t);
  }
  if (violation)
    Violation(thr, "an unattested signal handler", violation - 1, StackTrace::GetCurrentPc(), 0, 0);
}

void PhaseHandlerExit(ThreadState *thr) {
  if (thr->phase_attested_handler)
    thr->phase_attested_handler--;
  if (!thr->phase_quiet)
    return;
  // The handler's accesses were recorded at the thread's current epoch: the
  // re-armed trap must not meet them (PhaseMoveEpoch). Where the epoch cannot
  // move, the quiet period ends here instead, with its check.
  if (!PhaseMoveEpoch(thr)) {
    PhaseQuietEnd(thr, "an attested handler's exit where the epoch cannot move");
    return;
  }
  thr->fast_state.SetIgnoreBit();  // the handler entry cleared it
}

// Under ignore_sync the creation releases nothing (ThreadCreate), so the new
// thread is ordered after none of the creator's history: once a skip interval
// has begun, nothing orders it after the accesses M skipped, and it would never
// meet a check (A45a M1). ThreadCreate calls this whenever traps are on, not
// only with the hooks: they can go off after M skipped (self-off after an
// interval begun before the first creation, or any latch with none since), and
// what M skipped then is still ordered before no thread created without an
// edge (A62b M1). After a violation latch the run has been reported already.
void PhaseCreateWithoutEdge(ThreadState *thr) {
  bool skipped;
  {
    Lock l(&phase_mtx);
    skipped = skip_gen != 0 &&
              atomic_load_relaxed(&latch_cause) != kLatchViolation;
  }
  if (skipped)
    LoudViolation(thr, kViolNoCreationEdge,
                  "creates a thread in an ignore_sync region: the new thread "
                  "has no creation edge to the accesses the main thread "
                  "skipped");
}

// A descriptor number reused after a free the runtime did not see (tsan_fd.cpp
// UnseenFree): the reuse edge is missing, so the mode latches off, as at
// __tsan_phase_latch_off.
// True if the mode was on.
bool PhaseLatchOffFdReuse(ThreadState *thr) {
  if (!phase_on)
    return false;
  Lock l(&phase_mtx);
  LatchOffHere(kLatchFdUnseenFree);
  return true;
}

void PhaseThreadCreated(ThreadState *thr, Tid tid) {
  if (thr && !IsMain(thr))
    PhaseQuietEnd(thr);  // creating a thread ends the creator's quiet period
  Lock l(&phase_mtx);
  atomic_store_relaxed(&threads_started, 1);
  if (!selfoff_t0) {
    selfoff_t0 = NanoTime();
    selfoff_gen0 = skip_gen;  // intervals begun before this one do not count
  }
  PhaseThread &t = ThreadOf(tid);
  internal_memset(&t, 0, sizeof(t));
  t.live = true;
  unready++;  // not ready until a quiet period M acknowledges
  if (m_acct && !atomic_load_relaxed(&first_create_ns)) {
    // M's eligibility is accounted from here: the new thread is active.
    m_state_ns = NanoTime();
    m_state = atomic_load_relaxed(&latch_ok) ? kMActive : kMOff;
    atomic_store_relaxed(&first_create_ns, m_state_ns);
  }
  if (thr && IsMain(thr)) {
    ClearSkip(thr);
    NoteMState(atomic_load_relaxed(&latch_ok) ? kMActive : kMOff);
  }
}

void PhaseThreadStartFn(Tid tid, uptr fn) {
  Lock l(&phase_mtx);
  PhaseThread &t = ThreadOf(tid);
  t.start_fn = fn;
  t.attested_start = Attested(1, fn);
}

void PhaseThreadStarted(ThreadState *thr) {
  Lock l(&phase_mtx);
  PhaseThread &t = ThreadOf(thr->tid);
  if (t.live)
    t.thr = thr;
}

void PhaseThreadFinished(ThreadState *thr) {
  Lock l(&phase_mtx);
  PhaseThread &t = ThreadOf(thr->tid);
  t.thr = nullptr;  // live and unready until joined
  t.quiet = false;
  SetUnready(t);
}

void PhaseThreadJoined(ThreadState *thr, Tid tid) {
  Lock l(&phase_mtx);
  PhaseThread &t = ThreadOf(tid);
  if (!t.live)
    return;
  t.live = false;
  t.thr = nullptr;
  if (!t.ready)
    unready--;
  t.ready = false;
}

// Around the real dlopen (COMMON_INTERCEPTOR_DLOPEN): a module loaded there,
// and the objects it registers, did not exist before, so they are not late.
void PhaseDlopen(bool begin) { in_dlopen += begin ? 1 : -1; }

void PhaseNoteReset() {
  if (atomic_fetch_add(&stat_resets, 1, memory_order_relaxed) == 0)
    first_reset_ns = NanoTime();
  // Resets are serialized (DoReset holds the slot mutex).
  if (atomic_load_relaxed(&first_create_ns) &&
      !atomic_load_relaxed(&first_reset_create_ns))
    atomic_store_relaxed(&first_reset_create_ns, NanoTime());
}

// part / total as a percentage with two decimals (Printf has no floats).
static void Percent(char *buf, uptr size, u64 part, u64 total) {
  const u64 bp = total ? part * 10000 / total : 0;
  internal_snprintf(buf, size, "%llu.%02llu%%", bp / 100, bp % 100);
}

// Milliseconds from the first pthread_create to t, or "none".
static void SinceCreate(char *buf, uptr size, u64 t) {
  const u64 t0 = atomic_load_relaxed(&first_create_ns);
  if (t0 && t >= t0)
    internal_snprintf(buf, size, "%llu", (t - t0) / 1000000);
  else
    internal_snprintf(buf, size, "none");
}

void PhasePrintStats() {
  if (!phase_traps || !flags()->phase_guard_stats)
    return;
  u64 resets = atomic_load_relaxed(&stat_resets);
  // M's eligibility, closed at exit; first-reset and first-skip are measured
  // from the first pthread_create (first-reset-ms from initialization).
  char reset_ms[24], skip_ms[24], unack[16], able[16], act[16], off[16],
      cost[24];
  {
    Lock l(&phase_mtx);
    const u64 t0 = atomic_load_relaxed(&first_create_ns);
    u64 total = 0;
    if (t0) {
      const u64 now = NanoTime();
      m_ns[m_state] += now - m_state_ns;
      m_state_ns = now;
      total = now - t0;
    }
    SinceCreate(reset_ms, sizeof(reset_ms),
                atomic_load_relaxed(&first_reset_create_ns));
    SinceCreate(skip_ms, sizeof(skip_ms), first_skip_ns);
    Percent(unack, sizeof(unack), m_ns[kMUnack], total);
    Percent(able, sizeof(able), m_ns[kMSkip], total);
    Percent(act, sizeof(act), m_ns[kMActive], total);
    Percent(off, sizeof(off), m_ns[kMOff], total);
    if (!t0)
      internal_snprintf(unack, sizeof(unack), "none");
    // The last cost window's benefit per quiet period begun, or none.
    if (cost_ratio_ns == ~0ull)
      internal_snprintf(cost, sizeof(cost), "none");
    else
      internal_snprintf(cost, sizeof(cost), "%llu", cost_ratio_ns);
  }
  Printf("ThreadSanitizer: phase guard: skip-intervals=%llu quiet-starts=%llu "
         "quiet-ends=%llu resets=%llu first-reset-ms=%lld latch=%s "
         "violations=%llu (spurious-or-unseen %llu, wait-object %llu, "
         "blocking %llu) latch-cause=%s registrations=%zu/%zu "
         "attests=%zu/%zu main-sync-handler=%llu range-skipped=%llu "
         "no-creation-edge=%llu first-reset=%s unack=%s m-able=%s "
         "m-active=%s m-off=%s first-skip=%s inits-after-thread=%llu "
         "late-module=%llu cost-ns=%s/%llu fd-reuse-model=%s fd-unseen-free=%llu "
         "hooks=%s\n",
         skip_gen, atomic_load_relaxed(&stat_quiet_starts),
         atomic_load_relaxed(&stat_quiet_ends), resets,
         resets ? (long long)((first_reset_ns - start_ns) / 1000000) : -1ll,
         atomic_load_relaxed(&latch_ok) ? "on" : "off",
         atomic_load_relaxed(&stat_violations),
         atomic_load_relaxed(&stat_viol_by_cause[kWakeNone]),
         atomic_load_relaxed(&stat_viol_by_cause[kWakeObject]),
         atomic_load_relaxed(&stat_viol_by_cause[kWakeBlocking]),
         kLatchCauseName[atomic_load_relaxed(&latch_cause)],
         (uptr)atomic_load_relaxed(&nregs), kMaxRegs, nattests, kMaxAttest,
         atomic_load_relaxed(&stat_viol_by_cause[kViolMainSyncHandler]),
         atomic_load_relaxed(&stat_range_skipped),
         atomic_load_relaxed(&stat_viol_by_cause[kViolNoCreationEdge]),
         reset_ms, unack, able, act, off, skip_ms,
         atomic_load_relaxed(&stat_inits_after_thread),
         atomic_load_relaxed(&stat_viol_by_cause[kViolLateModule]), cost,
         selfoff_cost_ns, FdReuseModelState(), FdUnseenFrees(),
         __atomic_load_n(&phase_on, __ATOMIC_RELAXED) ? "on" : "off");
}

}  // namespace __tsan

using namespace __tsan;

extern "C" {

// The runtime's own early initialization (tsan_preinit.cpp): not a module's.
void __tsan_preinit_init() { Initialize(cur_thread_init()); }

// A module that calls __tsan_init was built without quiet words or a phase
// spec: the mode stays off for the process (before or after Initialize).
// A plain module is a module for the late-module rule too (A53: A52 L2 open):
// one initialized after M skipped a range since the first pthread_create may
// own bytes that range covered (a pending DT_NEEDED library initialized inside
// a start-up dlopen, say), and its latch does not undo the skip.
void __tsan_note_plain_init() {
  plain_init_seen = true;
  if (!phase_on)
    return;
  // On M (a dlopen'd plain module, say): M's bit goes off now, not at its next
  // acquire, so M's own skipping code stops skipping with the latch.
  ThreadState *thr = cur_thread();
  bool loud;
  {
    Lock l(&phase_mtx);
    if (atomic_load_relaxed(&threads_started))
      atomic_fetch_add(&stat_inits_after_thread, 1, memory_order_relaxed);
    LatchOff(kLatchPlainInit);
    if (IsMain(thr))
      ClearSkip(thr);
    loud = LateAfterRangeSkip();
  }
  if (loud)
    LateModuleViolation();
}

// The initialization of a module built with -tsan-phase-quiet-words or a spec
// (features: bit 0, its inline words drop the ignore bit; bit 1, it skips on
// the front test, so it must carry the spec everybody carries; bit 2, it
// registered its excluded objects, -tsan-phase-register-excluded, which the
// range skip needs: A47a M2).
SANITIZER_INTERFACE_ATTRIBUTE
void __tsan_phase_init(unsigned long hash, unsigned features) {
  Initialize(cur_thread_init());
  // A module without quiet words needs the hooks whatever latched first (A62c
  // L1): the flag is sticky, and if the hooks are off already they come back
  // on, latched, where every hook takes its latched exit (hooks_settled).
  if (!(features & 1) && phase_traps) {
    Lock l(&phase_mtx);
    atomic_store_relaxed(&no_quiet_words_seen, 1);
    if (!__atomic_load_n(&phase_on, __ATOMIC_RELAXED)) {
      LatchOff(kLatchNoQuietWords);  // latched already: keeps its first cause
      atomic_store(&hooks_settled, 1, memory_order_release);
      __atomic_store_n(&phase_on, true, __ATOMIC_RELAXED);
    }
  }
  if (!phase_on)
    return;
  bool loud = false;
  {
    Lock l(&phase_mtx);
    if (atomic_load_relaxed(&threads_started))
      atomic_fetch_add(&stat_inits_after_thread, 1, memory_order_relaxed);
    loud = LateAfterRangeSkip();
    if (!(features & 1))
      LatchOffHere(kLatchNoQuietWords);
    if (!(features & 4))
      atomic_store_relaxed(&ranges_unregistered, 1);
    if (Late())
      atomic_store_relaxed(&ranges_late, 1);
    // Once a spec is in use (a module reports a nonzero hash), every module
    // must report that same hash, front test or not: a module built without the
    // spec (hash 0) or with another one cannot keep the spec's promises. In
    // either order of initialization.
    if (hash == 0) {
      if ((features & 2) || spec_hash != 0)
        LatchOffHere(kLatchSpecHash);
      zero_hash_seen = true;
    } else if ((spec_hash != 0 && spec_hash != hash) || zero_hash_seen) {
      LatchOffHere(kLatchSpecHash);
    } else {
      spec_hash = hash;
    }
  }
  if (loud)
    LateModuleViolation();
}

// A function the compiler checked for the spec with this hash: kind 1, a start
// routine whose start-up is safe; kind 2, a returning signal handler that
// touches only excluded objects, frozen pointees and its stack.
SANITIZER_INTERFACE_ATTRIBUTE
void __tsan_phase_attest(unsigned kind, void *fn, unsigned long hash) {
  if (!phase_on)
    return;
  bool full = false;
  {
    Lock l(&phase_mtx);
    if (kind != 1 && kind != 2) {
      LatchOffHere(kLatchBadAttest);
      return;
    }
    if (nattests == kMaxAttest) {
      full = ClaimTableFullWarning(attest_table_warned);
      LatchOffHere(kLatchAttestTable);
    } else {
      attests[nattests++] = {kind, (uptr)fn, hash};
    }
  }
  if (full)
    PrintTableFull("attest", kMaxAttest);
}

// The end of an attested start routine's start-up region, as the pass found
// it (A45a R4): the waiver lasts only to the thread's first real release. A
// recorded access before it, or a release that releases nothing at run time
// and so never reaches PhaseRelease, would otherwise stretch the region; the
// start-up trap (phase_quiet 2) makes the next recorded access end the waiver.
SANITIZER_INTERFACE_ATTRIBUTE void __tsan_phase_startup_end(void) {
  if (!phase_on)
    return;
  ThreadState *thr = cur_thread();
  if (IsMain(thr) || thr->phase_quiet)
    return;
  // The waiver is granted by Acknowledged (attested_start && !ever_unquiet),
  // and the start-up trap is what ends it at the first recorded access past
  // the region. Wherever this call arms no trap for a thread whose waiver
  // stands, it ends the waiver instead (A62 L1): otherwise code the start-up
  // check never saw would run under it.
  auto end_waiver = [thr] {
    if (UNLIKELY(mutant == kMutantNoEndWaiver))
      return;  // tests only: the refused move without A62 L1's fix
    Lock l(&phase_mtx);
    PhaseThread &t = ThreadOf(thr->tid);
    if (t.attested_start)
      t.ever_unquiet = true;
  };
  if (thr->ignore_reads_and_writes) {
    end_waiver();
    return;
  }
  {
    Lock l(&phase_mtx);
    PhaseThread &t = ThreadOf(thr->tid);
    if (!t.attested_start || t.ever_unquiet)
      return;  // no waiver: nothing to arm, and no epoch to move (A62 L4)
    // No new trap while latched off, as in PhaseRelease (A45a R5): after a
    // no-quiet-words latch the ignore bit would meet inline words that keep
    // bit 31, and a plain access could hit the thread's own atomic record of
    // the same epoch and bypass the runtime (A47b).
    if (!atomic_load_relaxed(&latch_ok)) {
      t.ever_unquiet = true;
      return;
    }
  }
  // The trap below must not meet a record the thread left at this epoch
  // (PhaseMoveEpoch); moved outside phase_mtx, which nests inside the slot
  // lock.
  if (!PhaseMoveEpoch(thr)) {
    end_waiver();
    return;
  }
  Lock l(&phase_mtx);
  // Both conditions only ever turn false, so a re-check suffices.
  PhaseThread &t = ThreadOf(thr->tid);
  if (!t.attested_start || t.ever_unquiet)
    return;
  if (!atomic_load_relaxed(&latch_ok)) {
    t.ever_unquiet = true;
    return;
  }
  thr->phase_quiet = 2;
  thr->fast_state.SetIgnoreBit();
}

// The calling thread's quiet period ends here, with the quiet-end check (loud
// if M skips): the compiler emits it on each edge from an attested handler's
// returning part into code that cannot return (an exit path).
SANITIZER_INTERFACE_ATTRIBUTE void __tsan_phase_quiet_end(void) {
  if (!phase_on)
    return;
  PhaseQuietEnd(cur_thread(), "an attested handler's path that does not return");
}

SANITIZER_INTERFACE_ATTRIBUTE void __tsan_phase_latch_off(void) {
  if (!phase_on)
    return;
  ThreadState *thr = cur_thread();
  Lock l(&phase_mtx);
  LatchOff(kLatchCompiler);
  if (IsMain(thr))
    ClearSkip(thr);  // immediate on M
}

// An object whose atomic, mutex or cond accesses keep a quiet thread quiet
// (kind 1 atomic, 2 mutex, 3 cond); kinds 4 and 5 (excluded objects) serve
// only M's range skip and never exempt (Registered). A full
// table turns the mode off: an unregistered object would end quiet periods
// the spec meant to keep.
SANITIZER_INTERFACE_ATTRIBUTE
void __tsan_phase_register(void *base, unsigned long count,
                           unsigned long stride, unsigned long size,
                           unsigned kind) {
  bool full = false, loud = false;
  {
    Lock l(&phase_mtx);
    if (kind < 1 || kind > 5) {  // a kind this runtime does not know
      LatchOffHere(kLatchBadRegisterKind);
    } else {
      uptr n = atomic_load_relaxed(&nregs);
      if (n == kMaxRegs) {
        full = ClaimTableFullWarning(register_table_warned);
        LatchOffHere(kLatchRegisterTable);
      } else {
        const bool late = Late();
        if (late)
          atomic_store_relaxed(&ranges_late, 1);
        // The entry's end as OverlapsRegistered reads it: one object of size
        // bytes when stride is 0 (whatever the count), else count elements
        // stride apart; saturating.
        uptr b = (uptr)base, e = b, span = 0;
        if (!stride) {
          if (__builtin_add_overflow(b, (uptr)size, &e))
            e = ~(uptr)0;
        } else if (count) {
          if (__builtin_mul_overflow((uptr)(count - 1), (uptr)stride, &span) ||
              __builtin_add_overflow(span, (uptr)size, &span) ||
              __builtin_add_overflow(b, span, &e))
            e = ~(uptr)0;
        }
        regs[n] = {b, count, stride, size, kind, late, e};
        if (!n || b < atomic_load_relaxed(&regs_lo))
          atomic_store_relaxed(&regs_lo, b);
        if (!n || e > atomic_load_relaxed(&regs_hi))
          atomic_store_relaxed(&regs_hi, e);
        atomic_store(&nregs, n + 1, memory_order_release);
      }
    }
    // After the entry is published (A51 L2), and on every path, the unknown
    // kind's latch included (A51 L6).
    loud = LateAfterRangeSkip();
  }
  if (full)
    PrintTableFull("register", kMaxRegs);
  if (loud)
    LateModuleViolation();
}

// The park-region design's entries, still emitted by code built with a spec;
// quiet mode needs neither, so they do nothing.
SANITIZER_INTERFACE_ATTRIBUTE void __tsan_phase_park(void) {}
SANITIZER_INTERFACE_ATTRIBUTE void __tsan_phase_unpark(void) {}

// A lock-scoped access: the compiler emits these only where its must-held
// lockset proves the object's mutex is held, and every access to the object
// is under that mutex, so it is ordered with any access M skipped, both ways.
// It is recorded as usual and never ends a quiet period, and on M it is never
// skipped: neither the object nor a header's heap pointee is registered, so
// the range skip would take it (A47b H4); in_lock_scoped keeps it checked. A
// quiet thread's trap bit is lifted around it: the access then never reaches
// the trap, and it is recorded as the plain access it is (the bit doubles as
// the shadow word's is_atomic).
static void PhaseLockScoped(uptr pc, uptr addr, uptr size, bool write) {
  ThreadState *thr = cur_thread();
  bool lift = thr->phase_quiet == 1 && !thr->ignore_reads_and_writes;
  if (lift)
    thr->fast_state.ClearIgnoreBit();
  in_lock_scoped = true;
  MemoryAccessRange(thr, pc, addr, size, write);
  in_lock_scoped = false;
  if (lift)
    thr->fast_state.SetIgnoreBit();
}
SANITIZER_INTERFACE_ATTRIBUTE
void __tsan_phase_ls_read(void *addr, unsigned long size) {
  PhaseLockScoped(GET_CALLER_PC(), (uptr)addr, size, false);
}
SANITIZER_INTERFACE_ATTRIBUTE
void __tsan_phase_ls_write(void *addr, unsigned long size) {
  PhaseLockScoped(GET_CALLER_PC(), (uptr)addr, size, true);
}

// Tests only: whether the mode's hooks are on now.
SANITIZER_INTERFACE_ATTRIBUTE int __tsan_phase_hooks_on(void) {
  return __atomic_load_n(&phase_on, __ATOMIC_RELAXED);
}

// R2, tests only: whether the calling thread is done, and how many calls it
// made into the hot sync hooks.
SANITIZER_INTERFACE_ATTRIBUTE int __tsan_phase_thread_done(void) {
  return cur_thread()->phase_done;
}

SANITIZER_INTERFACE_ATTRIBUTE unsigned long long __tsan_phase_hook_calls(void) {
  return cur_thread()->phase_hook_calls;
}

// phase_guard_test_done_pause: whether M waits in the window, and its resume.
SANITIZER_INTERFACE_ATTRIBUTE int __tsan_phase_testonly_done_paused(void) {
  return atomic_load(&done_paused, memory_order_acquire);
}

SANITIZER_INTERFACE_ATTRIBUTE void __tsan_phase_testonly_done_resume(void) {
  atomic_store(&done_resume, 1, memory_order_release);
}

// Tests only: whether the calling thread skips its plain checks now.
SANITIZER_INTERFACE_ATTRIBUTE int __tsan_phase_skipping(void) {
  if (!phase_on)
    return 0;
  ThreadState *thr = cur_thread();
  return IsMain(thr) && thr->phase_skip;
}

}  // extern "C"
