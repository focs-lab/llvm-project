//===-- ThreadSanitizer.cpp - race detector -------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file is a part of ThreadSanitizer, a race detector.
//
// The tool is under development, for the details about previous versions see
// http://code.google.com/p/data-race-test
//
// The instrumentation phase is quite simple:
//   - Insert calls to run-time library before every memory access.
//      - Optimizations may apply to avoid instrumenting some of the accesses.
//   - Insert calls at function entry/exit.
// The rest is handled by the run-time library.
//===----------------------------------------------------------------------===//

#include "llvm/Transforms/Instrumentation/ThreadSanitizer.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Analysis/AssumptionCache.h"
#include "llvm/Analysis/CaptureTracking.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/EscapeAnalysis.h"
#include "llvm/Analysis/LockOwnership.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/MemoryLocation.h"
#include "llvm/Analysis/PostDominators.h"
#include "llvm/IR/CFG.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/SingleThreaded.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Analysis/TsanLibFacts.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Type.h"
#include "llvm/IR/ValueHandle.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/ProfileData/InstrProf.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Instrumentation.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/ValueMapper.h"
#include "llvm/Transforms/Utils/EscapeEnumerator.h"
#include "llvm/Transforms/Utils/Local.h"
#include "llvm/Transforms/Utils/LoopPeel.h"
#include "llvm/Transforms/Utils/LoopSimplify.h"
#include "llvm/Transforms/Utils/LoopUtils.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include "llvm/Transforms/Utils/PromoteMemToReg.h"
#include "llvm/Transforms/Utils/ScalarEvolutionExpander.h"

#include <llvm/ADT/SCCIterator.h>
#include <llvm/Analysis/AliasAnalysis.h>

#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include "llvm/Analysis/CFG.h"
#include "llvm/Support/xxhash.h"
#include <fstream>
#include <array>
#include <bitset>
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/Analysis/BlockFrequencyInfo.h"
#include "llvm/Analysis/BranchProbabilityInfo.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/Support/Format.h"
#include "llvm/IR/CycleInfo.h"

using namespace llvm;

#define DEBUG_TYPE "tsan"

static cl::opt<bool> ClInstrumentMemoryAccesses(
    "tsan-instrument-memory-accesses", cl::init(true),
    cl::desc("Instrument memory accesses"), cl::Hidden);
static cl::opt<bool>
    ClInstrumentFuncEntryExit("tsan-instrument-func-entry-exit", cl::init(true),
                              cl::desc("Instrument function entry and exit"),
                              cl::Hidden);
static cl::opt<bool> ClHandleCxxExceptions(
    "tsan-handle-cxx-exceptions", cl::init(true),
    cl::desc("Handle C++ exceptions (insert cleanup blocks for unwinding)"),
    cl::Hidden);
static cl::opt<bool> ClInstrumentAtomics("tsan-instrument-atomics", cl::init(true), cl::desc("Instrument atomics"), cl::Hidden);
static cl::opt<bool> ClInstrumentMemIntrinsics(
    "tsan-instrument-memintrinsics", cl::init(true),
    cl::desc("Instrument memintrinsics (memset/memcpy/memmove)"), cl::Hidden);
static cl::opt<bool> ClDistinguishVolatile(
    "tsan-distinguish-volatile", cl::init(false),
    cl::desc("Emit special instrumentation for accesses to volatiles"),
    cl::Hidden);
static cl::opt<bool> ClInstrumentReadBeforeWrite(
    "tsan-instrument-read-before-write", cl::init(false),
    cl::desc("Do not eliminate read instrumentation for read-before-writes"),
    cl::Hidden);
static cl::opt<bool> ClCompoundReadBeforeWrite(
    "tsan-compound-read-before-write", cl::init(false),
    cl::desc("Emit special compound instrumentation for reads-before-writes"),
    cl::Hidden);
static cl::opt<bool> ClUseEscapeAnalysis(
    "tsan-use-escape-analysis", cl::init(false),
    cl::desc("Use better escape analysis to eliminate extra instrumentation"),
    cl::Hidden);
// What this preserves, precisely. The analysis is flow-sensitive at basic-block
// granularity: an access in a block from which the object has not escaped on
// any path to that block is elided, even if a later block publishes the
// address. (Within one block the block's escape state is used, so a write in
// the same block as the publication is conservatively kept; the elision shows
// up across blocks.) So for
//
//   entry: x.a = 1;          <- elided: x has not escaped on the way into entry
//   later: shared = &x;      <- x escapes here
//   T2:    p = shared; r = p->a;
//
// stock TSan reports two races (on `shared` and on `x.a`); this build reports
// only the first. The guarantee is therefore "at least one race per racy
// execution", not "the same races": if the publication of &x is ordered before
// the remote load of &x by any happens-before edge, the elided write, earlier
// in program order than the publication, is ordered before the remote read of x
// by transitivity and there was no race on x to lose; if it is not ordered, the
// publication store and the remote load are both to escaped memory, both
// instrumented, and concurrent, and TSan reports that. The argument covers
// cross-thread publication through memory; it does not cover a signal handler
// reaching the object on the same thread.
// Statistics only. For each access the per-point escape check elides and the
// per-object check would keep, classify the escape sites of its object that
// are reachable after the access. That is the split needed to decide between
// the two notions: thread-creation arguments (release-like, elided only under
// -tsan-ea-trust-first-receiver) versus plain publication (never).
// The per-point escape check elides an access to an object that has not
// escaped on any path to it. That is sound only if no later escape can hand
// the object to a thread that then races with the elided access, so any
// escape site reachable after the access keeps it. A release-like escape -- a
// thread creation, a store to a global that lock ownership finds consistently
// protected, an atomic release store to a global read only by acquire loads --
// orders the access before its receiver's accesses, but not before those of a
// thread the receiver hands the object on to unordered (E1); only
// -tsan-ea-trust-first-receiver elides before those.
// Off selects the bare per-point elision, which loses the report on the object
// when it is published by a plain store after the access.
// Upstream's name for the switch on the capture-tracking elision.
static cl::opt<bool> ClOmitNonCaptured(
    "tsan-omit-by-pointer-capturing", cl::init(true), cl::Hidden,
    cl::desc("Omit accesses to a local variable whose address is never "
             "captured"));

static cl::opt<bool> ClEASoundFlowSensitive(
    "tsan-ea-sound-flow-sensitive", cl::init(true), cl::Hidden,
    cl::desc("Elide an access to a not-yet-escaped object only if no escape "
             "is reachable after it"));

static cl::opt<bool> ClEATrustFirstReceiver(
    "tsan-ea-trust-first-receiver", cl::init(false), cl::Hidden,
    cl::desc("With -tsan-ea-sound-flow-sensitive, also elide an access whose "
             "later escapes are all release-like publications: a thread "
             "creation, a store to a lock-protected global, a release store "
             "to a global read only by acquire loads. UNSOUND: the receiver "
             "may hand the object on to a third thread unordered"));

static cl::opt<bool> ClAttributeFlowSensitivity(
    "tsan-attribute-flow-sensitivity", cl::init(false), cl::Hidden,
    cl::desc("Count, by the kind of escape site reachable after them, the "
             "accesses that per-point escape analysis elides and per-object "
             "would keep (statistics only)"));

static cl::opt<bool> ClUseEscapeAnalysisGlobal(
    "tsan-use-escape-analysis-global", cl::init(false),
    cl::desc("Use global (IPA) escape analysis to eliminate extra "
             "instrumentation. Preserves at least one race per racy execution, "
             "not the identical set: an access made before the object's "
             "address is published is elided"),
    cl::Hidden);
static cl::opt<bool> ClUseLockOwnershipAnalysis(
    "tsan-use-lock-ownership", cl::init(false),
    cl::desc(
        "Use lock ownership analysis to eliminate extra instrumentation"),
    cl::Hidden);
static cl::opt<bool> ClUseLockOwnershipAnalysisUpperbound(
    "tsan-use-lock-ownership-upperbound", cl::init(false),
    cl::desc("UNSOUND, for estimating an upper bound only: skip every access "
             "to a global made inside any critical section, whether or not "
             "the lock is the one that protects it. Never use for race "
             "detection"),
    cl::Hidden);
// Note what this trades away. The analysis reasons about data races, and an
// access that runs before any thread exists cannot be in one -- but TSan's
// use-after-free detection rides on the same instrumentation, and it does not
// need a second thread. In a program that never creates one, every access is
// elided and heap-use-after-free is no longer reported at all
// (compiler-rt/test/tsan/free_race2.c). Races are preserved; that capability
// is not.
static cl::opt<bool> ClUseSingleThreadedAnalysis(
    "tsan-use-single-threaded", cl::init(false),
    cl::desc("Use single-threaded/multiple-threaded analysis to eliminate "
             "extra instrumentation. Note: also disables use-after-free "
             "detection for accesses proven single-threaded; see "
             "-tsan-stc-preserve-uaf"),
    cl::Hidden);

// Buys back the use-after-free detection the note above gives up, by keeping
// the instrumentation on any single-threaded access that might be to the heap.
// An alloca or a global is never freed, so those can still be dropped; a
// pointer we cannot resolve might be a malloc'd block, and dropping its check
// is what makes the free invisible.
//
// Off by default: the analysis is there to remove instrumentation, and this
// keeps a good deal of it. Turn it on when use-after-free reporting in the
// single-threaded phase matters more than the accesses saved.
// Note it cannot help against -tsan-use-active-thread-count, which elides the
// same calls at run time: while one thread is live the guard is false and the
// call does not happen, whatever was emitted. The dynamic variant forfeits
// use-after-free reporting for as long as the program is single-threaded, and
// that is not confined to startup.
// Restores the behaviour the paper's STC figures were measured with: a
// function the analysis marks wholly single-threaded gets no
// __tsan_func_entry/__tsan_func_exit either. The shadow stack then lacks that
// frame, so any report whose stack passes through such a function -- including
// reports the interceptors raise, which have nothing to do with the analysis
// -- comes out truncated. That is why it is off; it exists so the cost of
// correct stacks can be measured rather than guessed.
static cl::opt<bool> ClStcSkipFuncEntryExit(
    "tsan-stc-skip-func-entry-exit", cl::init(false),
    cl::desc("With -tsan-use-single-threaded, also omit __tsan_func_entry/exit "
             "in wholly single-threaded functions. Truncates report stacks"),
    cl::Hidden);

static cl::opt<bool> ClStcPreserveUaf(
    "tsan-stc-preserve-uaf", cl::init(false),
    cl::desc("With -tsan-use-single-threaded, keep instrumenting accesses that "
             "may be to heap memory so use-after-free is still reported. Has "
             "no effect against -tsan-use-active-thread-count, which elides "
             "them at run time"),
    cl::Hidden);
static cl::opt<bool> ClUseSWMRAnalysis(
    "tsan-use-swmr", cl::init(false),
    cl::desc("Use single-writer/multiple-reader analysis to eliminate "
             "extra instrumentation"),
    cl::Hidden);
static cl::opt<bool>
    ClUseDominanceAnalysis("tsan-use-dominance-analysis", cl::init(false),
                           cl::desc("Eliminate duplicating instructions which "
                                    "(post)dominates given instruction"),
                           cl::Hidden);
static cl::opt<bool> ClUseDominanceAnalysisDom(
    "tsan-use-dominance-analysis-dom", cl::init(false),
    cl::desc(
        "Eliminate duplicating instructions which dominates given instruction"),
    cl::Hidden);
static cl::opt<bool> ClUseDominanceAnalysisPostDom(
    "tsan-use-dominance-analysis-postdom", cl::init(false),
    cl::desc("Eliminate duplicating instructions which "
             "post-dominates given instruction"),
    cl::Hidden);
static cl::opt<bool> ClDECycleCut(
    "tsan-de-cycle-cut", cl::init(false),
    cl::desc("Dominance-based elimination: when the removed access lies on a "
             "cycle, scan only the cycles that avoid its cover's block"),
    cl::Hidden);
static cl::opt<bool> ClSFIJudgeCalls(
    "tsan-sfi-judge-calls", cl::init(false),
    cl::desc("Sync-free summaries: judge a call to a function without a body "
             "as the scan between two accesses does (library table, "
             "intrinsic properties, attributes), and a call as returning when "
             "it or its callee is willreturn"),
    cl::Hidden);
static cl::opt<bool> ClSFIDirectional(
    "tsan-sfi-directional", cl::init(false),
    cl::desc("Sync-free summaries record which way a callee may synchronize, "
             "so that dominance crosses a call that may only acquire and "
             "post-dominance one that may only release; with "
             "-tsan-sfi-judge-calls, as the summary sees lock calls only then"),
    cl::Hidden);
static cl::opt<bool> ClDEFenceNoSync(
    "tsan-de-fence-nosync", cl::init(false),
    cl::desc("Dominance-based elimination: take a fence as not "
             "synchronizing, as the runtime does nothing for one"),
    cl::Hidden);
static cl::opt<bool> ClDEPureAsmNoSync(
    "tsan-de-pure-asm-nosync", cl::init(false),
    cl::desc("Dominance-based elimination: inline assembly without side "
             "effects that touches no memory does not synchronize"),
    cl::Hidden);
static cl::opt<bool> ClDERelaxedAtomicNoSync(
    "tsan-de-relaxed-atomic-nosync", cl::init(false),
    cl::desc("Dominance and post-dominance elimination, the loop guard and "
             "the sync-free summaries: a relaxed (monotonic) atomic load, "
             "store, read-modify-write or compare-exchange that the pass "
             "lowers to the runtime does not synchronize, as the runtime moves "
             "no clock for one (with its default force_seq_cst_atomics=0)"),
    cl::Hidden);
static cl::opt<bool> ClLoopGuard(
    "tsan-loop-guard", cl::init(false),
    cl::desc("Check an access whose address is the same in every iteration "
             "of its loop only until it has been checked, and again after "
             "anything in the loop that may synchronize has run"),
    cl::Hidden);
static cl::opt<unsigned> ClLoopGuardMaxLoop(
    "tsan-loop-guard-max-loop", cl::init(20),
    cl::desc("Guard only loops with at most this many checked accesses, inner "
             "loops included (0: no limit): in a large loop body the guards' "
             "state costs more registers than the skipped checks save"),
    cl::Hidden);
static cl::opt<bool> ClLoopGuardSkipSyncEveryIteration(
    "tsan-loop-guard-skip-sync-every-iteration", cl::init(true),
    cl::desc("Do not guard a loop in which something that may synchronize "
             "runs in every iteration: its guards would never skip a check"),
    cl::Hidden);
enum class LoopGuardControl { None, NoGen, NoSync };
static cl::opt<LoopGuardControl> ClLoopGuardUnsoundControl(
    "tsan-loop-guard-unsound-control", cl::init(LoopGuardControl::None),
    cl::desc("Negative-test controls only, UNSOUND"),
    cl::values(clEnumValN(LoopGuardControl::None, "none", "sound (default)"),
               clEnumValN(LoopGuardControl::NoGen, "nogen",
                          "ignore the runtime's shadow generation"),
               clEnumValN(LoopGuardControl::NoSync, "nosync",
                          "ignore the loop's synchronizing instructions")),
    cl::Hidden);
static cl::opt<bool> ClConstantDataUnderlying(
    "tsan-constant-data-underlying", cl::init(false),
    cl::desc("Skip a read whose address is based only on constant globals, "
             "however it is computed from them (not just one GEP deep)"),
    cl::Hidden);
static cl::opt<bool> ClDEMerge(
    "tsan-de-merge", cl::init(false),
    cl::desc("After dominance-based elimination, check adjacent accesses of "
             "one kind in the same block with one wider call"),
    cl::Hidden);
static cl::opt<bool> ClDEVerified(
    "tsan-de-verified", cl::init(false),
    cl::desc("Dominance-based elimination keeps a covered access's check as "
             "the runtime's own fast-path hit test, inline, calling the "
             "runtime only on a miss; post-dominance, merging and loop "
             "ranges, whose covered accesses could not be verified so, are "
             "off (x86-64 Linux)"),
    cl::Hidden);
static cl::opt<bool> ClDEVerifiedWide(
    "tsan-de-verified-wide", cl::init(false),
    cl::desc("With -tsan-de-verified: also give the inline hit test to an "
             "access dominance does not cover, where its location was likely "
             "checked earlier in the same epoch (on some paths, after an "
             "access it post-dominates, or around a loop)"),
    cl::Hidden);
static cl::opt<bool> ClDEVerifiedWideCensus(
    "tsan-de-verified-wide-census", cl::init(false),
    cl::desc("With -tsan-de-verified: print for every access the inline hit "
             "test could take its class and its estimated probability of a "
             "hit (TSAN-WIDE lines on stderr); changes nothing"),
    cl::Hidden);
static cl::opt<double> ClDEVerifiedWideThreshold(
    "tsan-de-verified-wide-threshold", cl::init(0.5),
    cl::desc("-tsan-de-verified-wide: the least estimated probability of a "
             "hit at which an access gets the inline test"),
    cl::Hidden);
static cl::opt<bool> ClDEVerifiedWideLoopsOnly(
    "tsan-de-verified-wide-loops-only", cl::init(false),
    cl::desc("-tsan-de-verified-wide: place the inline test only in blocks "
             "inside a loop. A loop body is the one static sign of repetition "
             "that needs no comparison across functions; elsewhere the test's "
             "code costs more than the calls it saves"),
    cl::Hidden);
static cl::opt<double> ClDEVerifiedWideMinFreq(
    "tsan-de-verified-wide-min-freq", cl::init(0.0),
    cl::desc("-tsan-de-verified-wide: the least static frequency of an "
             "access's block, relative to its function's entry, at which the "
             "access gets the inline test (0: no floor). A test where the "
             "block seldom runs saves little and still costs its code"),
    cl::Hidden);
static cl::opt<bool> ClDELoopRanges(
    "tsan-de-loop-ranges", cl::init(false),
    cl::desc("After dominance-based elimination, check the accesses of a "
             "sync-free counted innermost loop that sweep one contiguous "
             "extent with one range call per exit edge"),
    cl::Hidden);
static cl::opt<bool> ClDELoopRangesRequireNuw(
    "tsan-de-loop-ranges-require-nuw", cl::init(false),
    cl::desc("With -tsan-de-loop-ranges: only address recurrences scalar "
             "evolution marks <nuw>"),
    cl::Hidden);
static cl::opt<bool> ClPeelSelective(
    "tsan-peel-selective", cl::init(false),
    cl::desc("With -tsan-use-loop-peeling: peel only a loop whose peeled "
             "iteration can cover something -- sync-free under the dominance "
             "mask, with an access at a loop-invariant address that runs in "
             "every iteration"),
    cl::Hidden);
static cl::opt<bool> ClPostDomAggressive(
    "tsan-postdom-aggressive", cl::init(false),
    cl::desc("Allow post-dominance elimination across loops (unsafe)"),
    cl::Hidden);
static cl::opt<bool> ClUseLoopPeeling(
    "tsan-use-loop-peeling", cl::init(false),
    cl::desc(
        "Try to peel first iteration to help dominance-based optimization"),
    cl::Hidden);
static cl::opt<bool> ClPreserveMostEntries(
    "tsan-preserve-most-entries", cl::init(false),
    cl::desc("Call the plain and unaligned read/write checks through their "
             "__tsan_*_pm entries, which use the preserve_most convention, so "
             "the caller keeps its values in registers across each check"),
    cl::Hidden);
// Enable/disable the load/store fast-path that skips calling into TSan runtime
// when the runtime reports only one active thread.
static cl::opt<bool> ClInlineFuncEntryExit(
    "tsan-inline-func-entry-exit", cl::init(false),
    cl::desc("Emit the fast path of __tsan_func_entry/__tsan_func_exit inline "
             "(x86-64 Linux): the trace event, the trace position and the "
             "shadow stack, with the call only where a trace part ends"),
    cl::Hidden);
static cl::opt<unsigned> ClInlineFuncExitMax(
    "tsan-inline-func-exit-max", cl::init(8),
    cl::desc("With -tsan-inline-func-entry-exit, a function with more exits "
             "than this keeps the call at its exits (its entry is inlined)"),
    cl::Hidden);
static cl::opt<bool> ClInlineHitTest(
    "tsan-inline-hit-test", cl::init(false),
    cl::desc("Emit the runtime's fast-path hit test inline for plain aligned "
             "1-8 byte accesses and call the runtime only on a miss "
             "(x86-64 Linux)"),
    cl::Hidden);
static cl::opt<unsigned> ClInlineHitTestMaxLoop(
    "tsan-inline-hit-test-max-loop", cl::init(0),
    cl::desc("With -tsan-inline-hit-test, inline the hit test only for "
             "accesses in a loop with at most this many checked accesses "
             "(inner loops included), and keep the call elsewhere; 0 inlines "
             "it everywhere"),
    cl::Hidden);
static cl::opt<bool> ClTsanUseActiveThreadCountFastPath(
    "tsan-use-active-thread-count", cl::init(false),
    cl::desc("TSan: guard load/store instrumentation with a runtime check of "
             "__tsan_active_thread_count > 1"),
    cl::Hidden);
static cl::opt<std::string> ClEvConfSpec(
    "tsan-evconf-spec", cl::init(""),
    cl::desc("Event-loop confinement: a spec naming an owner-buffer field of a "
             "connection struct (by TBAA base name and byte offset), the "
             "run-time guard's terms and the lend functions. A plain access "
             "whose address comes only from such a field is checked only while "
             "the guard fails; see the spec format at parseEvConfSpec"),
    cl::Hidden);
static cl::opt<bool> ClBatchChecks(
    "tsan-batch-checks", cl::init(false),
    cl::desc("Check a call-free run of plain accesses in one basic block with "
             "one runtime call placed before the run's first access"),
    cl::Hidden);
static cl::opt<unsigned> ClBatchChecksMax(
    "tsan-batch-checks-max", cl::init(4),
    cl::desc("Most accesses checked by one batch call (2 to 4)"), cl::Hidden);
enum class BatchControl { None, SpanCalls };
static cl::opt<BatchControl> ClBatchChecksUnsoundControl(
    "tsan-batch-checks-unsound-control", cl::init(BatchControl::None),
    cl::desc("Negative-test controls only, UNSOUND"),
    cl::values(clEnumValN(BatchControl::None, "none", "sound (default)"),
               clEnumValN(BatchControl::SpanCalls, "span-calls",
                          "let a run span calls")),
    cl::Hidden);

STATISTIC(NumInlineFuncEntryExit, "Function entries and exits emitted inline");
static cl::opt<bool> ClInlineFuncExitUnified(
    "tsan-inline-func-exit-unified", cl::init(false),
    cl::desc("With -tsan-inline-func-entry-exit, merge a function's returns "
             "into one return block first, so that it carries one inline "
             "exit whatever its number of returns"),
    cl::Hidden);
static cl::opt<unsigned> ClInlineFuncEntryExitMaxInsts(
    "tsan-inline-func-entry-exit-max-insts", cl::init(0),
    cl::desc("With -tsan-inline-func-entry-exit, a function of more than "
             "this many IR instructions before instrumentation keeps the "
             "entry and exit calls (0: no limit)"),
    cl::Hidden);
static cl::opt<bool> ClInlineFuncExitColdUnwind(
    "tsan-inline-func-exit-cold-unwind", cl::init(false),
    cl::desc("With -tsan-inline-func-entry-exit, keep the call at the exits "
             "on unwinding paths (cleanup pads, resumes) and emit only the "
             "exit before a normal return inline"),
    cl::Hidden);
STATISTIC(NumUnifiedReturns,
          "Returns merged into one for -tsan-inline-func-exit-unified");
STATISTIC(NumInstrumentedReads, "Number of instrumented reads");
STATISTIC(NumInstrumentedWrites, "Number of instrumented writes");
STATISTIC(NumOmittedReadsBeforeWrite,
          "Number of reads ignored due to following writes");
STATISTIC(NumAccessesWithBadSize, "Number of accesses with bad size");
STATISTIC(NumInstrumentedVtableWrites, "Number of vtable ptr writes");
STATISTIC(NumInstrumentedVtableReads, "Number of vtable ptr reads");
STATISTIC(NumOmittedReadsFromConstantGlobals,
          "Number of reads from constant globals");
STATISTIC(NumOmittedReadsFromVtable, "Number of vtable reads");
STATISTIC(NumOmittedNonCaptured, "Number of accesses ignored due to capturing");
STATISTIC(NumEAKeptByLaterEscape,
          "Accesses to a not-yet-escaped object kept because a later escape "
          "is not release-like");
STATISTIC(NumEAElidedReleaseLike,
          "Accesses to a not-yet-escaped object elided: every later escape "
          "is release-like");
STATISTIC(NumEAElidedNoReachableEscape,
          "Accesses to a not-yet-escaped object elided: no escape site is "
          "reachable from the access");
STATISTIC(NumFSOnlyElided, "Accesses per-point escape analysis elides that the "
                           "per-object notion would keep");
STATISTIC(NumFSOnlyThreadCreate, "  ...every reachable escape: thread-creation "
                                 "argument");
STATISTIC(NumFSOnlyStoreToProtectedGlobal,
          "  ...every reachable escape: store to a lock-protected global");
STATISTIC(NumFSOnlyAtomicPublishAcquired,
          "  ...every reachable escape: atomic release store to a global read "
          "only by acquire loads");
STATISTIC(NumFSOnlyStoreUnderLockOther,
          "  ...every reachable escape: store under a lock, destination not "
          "consistently protected");
STATISTIC(NumFSOnlyAtomicReleaseOther,
          "  ...every reachable escape: atomic release store with an "
          "unordered reader possible");
STATISTIC(NumFSOnlyPlainStore, "  ...every reachable escape: plain store to "
                               "global or heap memory");
STATISTIC(NumFSOnlyUnknownCall, "  ...every reachable escape: argument to a "
                                "function without a body");
STATISTIC(NumFSOnlyInternalCall, "  ...every reachable escape: argument to a "
                                 "function with a body");
STATISTIC(NumFSOnlyReturn, "  ...every reachable escape: return of the pointer");
STATISTIC(NumFSOnlyOtherUse, "  ...every reachable escape: a use the walk does "
                             "not follow (stored into a local, ptrtoint, ...)");
STATISTIC(NumFSOnlyMixed, "  ...reachable escapes of more than one kind");
STATISTIC(NumFSOnlyNoReachableSite, "  ...no escape site reachable from the "
                                    "access");
STATISTIC(NumFSOnlyArgObject, "  ...the object is a function argument (its "
                              "escape is in a caller)");
STATISTIC(NumOmittedNonEscaped,
          "Number of accesses ignored due to non-escaping");

// Statistics for object escape reasons
STATISTIC(NumEscGPTRAliasing, "Number of escapes due to GPTR aliasing");
STATISTIC(NumEscPTRArgAliasing,
          "Number of escapes due to pointer argument aliasing");
STATISTIC(NumEscPassingToCall, "Number of escapes due to passing to a call");
STATISTIC(NumEscRetPtr, "Number of escapes due to returning a pointer");
STATISTIC(NumEscVolatile, "Number of escapes due to volatile");
STATISTIC(NumEscOther, "Number of escapes due to other reasons");
STATISTIC(NumEscInvalid, "Number of escapes due to invalid reasons");
STATISTIC(NumEscCall, "Number of escapes due to escaped calls");
STATISTIC(NumOmittedByLockOwnership,
          "Number of accesses omitted: global consistently lock-protected");
STATISTIC(NumOmittedByLockOwnershipUpperbound,
          "Number of accesses omitted: inside any critical section (UNSOUND)");
STATISTIC(NumOmittedBySingleThreaded,
          "Number of accesses omitted: single-threaded context");
STATISTIC(NumOmittedBySWMR,
          "Number of accesses omitted: global never written in MT context");
STATISTIC(NumDEVerified,
          "Covered accesses checked by the inline hit test (-tsan-de-verified)");
STATISTIC(NumDEVerifiedWide,
          "Accesses dominance does not cover that get the inline hit test "
          "(-tsan-de-verified-wide)");
STATISTIC(NumDEVerifiedHoisted,
          "Verified tests whose shadow address and mask are computed in "
          "front of their loop");
STATISTIC(NumLoopGuarded,
          "Number of accesses checked only until checked in their loop");
STATISTIC(NumInlineHitTests,
          "Number of accesses whose hit test is emitted inline");
STATISTIC(NumMergedNotInlined,
          "Number of merged 1-8 byte checks at sites the inline hit test "
          "would take, kept as calls");
STATISTIC(NumGuardedByThreadCount,
          "Number of accesses guarded by the active-thread-count check");
STATISTIC(NumEvConfGuarded,
          "Number of accesses checked only while the event-loop confinement "
          "guard fails (-tsan-evconf-spec)");
STATISTIC(NumEvConfHoisted,
          "Number of those whose guard is read in a call-free loop's preheader");
STATISTIC(NumEvConfLatches, "Number of lend-function entries that set the "
                            "event-loop confinement latch");
STATISTIC(NumBatches, "Number of batch calls (-tsan-batch-checks)");
STATISTIC(NumBatchedChecks, "Number of accesses checked by a batch call");
STATISTIC(NumBatchExcludedMerged,
          "Batch candidates left out: a merged check (-tsan-de-merge)");
STATISTIC(NumBatchExcludedInlineHitTest,
          "Batch candidates left out: N1's inline hit test takes them");
STATISTIC(NumMemIntrinsicsInterceptorSkipped,
          "Number of memory intrinsics / string calls whose interceptor is "
          "disabled because their operands are local");
STATISTIC(NumOmittedByDominance, "Number of accesses ignored due to dominance");
STATISTIC(NumDELoopRangeSites,
          "Accesses checked by a range call on their loop's exit edges");
STATISTIC(NumDELoopRangeGroups, "Contiguous streams checked as ranges");
STATISTIC(NumDEMergedAway, "Accesses checked by a neighbour's wider call");
STATISTIC(NumDEWidened, "Accesses whose call was widened to cover neighbours");
STATISTIC(NumOmittedByPostDominance,
          "Number of accesses ignored due to post-dominance");

const char kTsanModuleCtorName[] = "tsan.module_ctor";
const char kTsanInitName[] = "__tsan_init";

namespace {

GlobalVariable *InterceptorEnabled;

/// ThreadSanitizer: instrument the code in module to find races.
///
/// Instantiating ThreadSanitizer inserts the tsan runtime library API function
/// declarations into the module if they don't exist already. Instantiating
/// ensures the __tsan_init function is in the list of global constructors for
/// the module.
struct ThreadSanitizer {
private:
  Module *M = nullptr;
  Function *Func = nullptr;

public:
  ThreadSanitizer() {
    // Check options and warn user.
    if (ClInstrumentReadBeforeWrite && ClCompoundReadBeforeWrite) {
      errs()
          << "warning: Option -tsan-compound-read-before-write has no effect "
             "when -tsan-instrument-read-before-write is set.\n";
    }

    if (ClUseEscapeAnalysisGlobal && ClUseEscapeAnalysis) {
      errs() << "error: Must be chosen only one option from "
                "-tsan-escape-analysis or -tsan-escape-analysis-global\n";
      llvm_shutdown();
    }
  }

//#define INSTR_STAT_ENABLED 1
#ifdef INSTR_STAT_ENABLED
  ~ThreadSanitizer() {
    std::string FullPath;
    const unsigned PathLength = 2048;
    if (M) {
      // Most reliable way: use debug information
      auto *CompileUnits = M->getNamedMetadata("llvm.dbg.cu");
      if (CompileUnits)
        for (const auto *Node : CompileUnits->operands())
          if (const auto *CU = llvm::dyn_cast<llvm::DICompileUnit>(Node)) {
            DIFile *File = CU->getFile();
            if (File) {
              SmallString<PathLength> path(File->getDirectory());
              sys::path::append(path, File->getFilename());
              FullPath = std::string(path.str());
              break; // Take path from first found compilation unit
            }
          }

      // Fallback option if no debug information is available
      if (FullPath.empty())
        FullPath = M->getSourceFileName();
    }

    // --- Step 2: Create directory /tmp/__tsan__ ---
    const char *DirName = "/tmp/__tsan__";
    std::error_code EC = sys::fs::create_directory(DirName);
    if (EC) {
      errs() << "TSan: Failed to create directory " << DirName << ": "
             << EC.message() << "\n";
      return;
    }

    // --- Step 3: Create filename and write result ---
    // Convert path to safe filename by replacing separators
    std::string OutputFileName = FullPath;
    std::replace(OutputFileName.begin(), OutputFileName.end(), '/', '_');
    std::replace(OutputFileName.begin(), OutputFileName.end(), '\\', '_');

    SmallString<PathLength> FinalFilePath(DirName);
    sys::path::append(FinalFilePath, OutputFileName);

    const auto NumInstrumentedInstructions =
        NumInstrumentedReads + NumInstrumentedWrites;

    // --- Step 3: Read file and check condition ---
    bool ShouldWrite = true;
    if (sys::fs::exists(FinalFilePath)) {
      // Try to read file contents
      auto FileOrErr = MemoryBuffer::getFile(FinalFilePath);
      if (std::error_code ec = FileOrErr.getError()) {
        errs() << "TSan: Failed to read existing file " << FinalFilePath << ": "
               << ec.message() << "\n";
        ShouldWrite = false; // Can't read, so don't overwrite
      } else {
        StringRef Content = (*FileOrErr)->getBuffer().trim();
        if (!Content.empty()) {
          unsigned existingValue;
          if (Content.getAsInteger(10, existingValue)) {
            // If failed to convert string to number, consider it an error
            errs() << "TSan: Failed to parse number in file " << FinalFilePath
                   << ". Content: \"" << Content << "\"\n";
            ShouldWrite = false;
          } else {
            // Check condition
            if (existingValue > NumInstrumentedInstructions) {
              errs() << "TSan: Check failed! Existing value (" << existingValue
                     << ") is greater than new value ("
                     << NumInstrumentedInstructions << ") for file "
                     << FinalFilePath << "\n";
              ShouldWrite = false;
            }
          }
        }
      }
    }

    // --- Step 4: Write statistics
    if (ShouldWrite) {
      std::error_code FileEC;
      raw_fd_ostream OutStream(FinalFilePath, FileEC, llvm::sys::fs::OF_None);
      if (FileEC) {
        errs() << "TSan: Error opening file " << FinalFilePath << ": "
               << FileEC.message() << "\n";
        return;
      }

      // Write the sum of instrumented instructions
      OutStream << NumInstrumentedInstructions << "\n";
      // errs() << "TSan: Wrote " << NumInstrumentedInstructions
      //        << " instructions to file " << FinalFilePath << "\n";
    }
  }
#endif

  bool sanitizeFunction(
      Function &F, const TargetLibraryInfo &TLI,
      const EscapeAnalysisInfo *EAI,
      EscapeAnalysisGlobalInfo *EAIGlobal = nullptr,
      LockOwnershipInfo *LOI = nullptr,
      SingleThreadedInfo *STI = nullptr,
      DominatorTree *DT = nullptr, PostDominatorTree *PDT = nullptr,
      AAResults *AA = nullptr, LoopInfo *LI = nullptr,
      AssumptionCache *AC = nullptr, ScalarEvolution *SE = nullptr,
      const SyncFreeInfo *SyncFree = nullptr);

  /// Interprocedural sync-freedom for the module being instrumented, or
  /// null when the module pass did not run: then every call into the
  /// program is treated as synchronizing.
  const SyncFreeInfo *SFI = nullptr;
  /// Lock ownership for the function being instrumented (may be null); the
  /// interceptor toggles need it to classify later escapes.
  LockOwnershipInfo *CurLOI = nullptr;

  /// Checks if an instruction could potentially change ThreadSanitizer's
  /// synchronization state. This includes atomic operations, memory barriers,
  /// certain intrinsics and external calls.
  /// @param Inst The instruction to check
  /// @param TLI Target library info to identify standard library functions
  /// @return true if instruction could affect synchronization state, false if
  /// proven safe
  /// Synchronization effects an instruction may have, as a bitmask. The two
  /// lock bits are directional, and that direction is what lets us cross a
  /// lock at all:
  ///
  ///   - Dominance removes the *later* access and relies on the earlier one.
  ///     An acquire between them can only order some remote event *before* the
  ///     later access, which cannot create a race the earlier one misses; a
  ///     release can, so it blocks.
  ///   - Post-dominance removes the *earlier* access and relies on the later
  ///     one, so the two roles are exactly reversed.
  ///
  /// Termination is a separate axis: post-dominance additionally needs the
  /// covering access to actually be reached.
  enum SyncEffect : unsigned {
    SYNC_NONE = 0,
    SYNC_ACQUIRE = 1u << 0,
    SYNC_RELEASE = 1u << 1,
    SYNC_UNKNOWN = 1u << 2,
    SYNC_MAY_NOT_RETURN = 1u << 3,

    /// Bits that make a path unusable for dominance elimination ...
    SYNC_BLOCKS_DOM = SYNC_RELEASE | SYNC_UNKNOWN,
    /// ... and for post-dominance elimination.
    SYNC_BLOCKS_POSTDOM = SYNC_ACQUIRE | SYNC_UNKNOWN | SYNC_MAY_NOT_RETURN,
  };

  /// Classify what \p Inst may do to ThreadSanitizer's happens-before state.
  static unsigned classifySyncEffect(const Instruction *Inst,
                                     const TargetLibraryInfo &TLI,
                                     const SyncFreeInfo *SFI);

  /// True if \p Inst may affect synchronization state at all. Used by the
  /// interprocedural sync-free analysis, which has no notion of direction.
  static bool isInstrDangerous(const Instruction *Inst,
                               const TargetLibraryInfo &TLI,
                               const SyncFreeInfo *SFI);

private:
  // Internal Instruction wrapper that contains more information about the
  // Instruction from prior analysis.
  struct InstructionInfo {
    // Instrumentation emitted for this instruction is for a compounded set of
    // read and write operations in the same basic block.
    static constexpr unsigned kCompoundRW = (1U << 0);
    // -tsan-de-verified: dominance covers this access; its check is the
    // inline hit test, with the call only on a miss.
    static constexpr unsigned kDEVerified = (1U << 1);

    explicit InstructionInfo(Instruction *Inst) : Inst(Inst) {}

    /// A compound read-modify-write is instrumented as a write, and a write
    /// races with both remote reads and remote writes.
    bool isWriteOperation() const {
      return isa<StoreInst>(Inst) || (Flags & kCompoundRW);
    }

    Instruction *Inst;
    unsigned Flags = 0;

    /// Set by mergeAdjacentAccesses: the call checks MergedSize bytes at
    /// MergedBase + MergedLo instead of this access's own bytes.
    Value *MergedBase = nullptr;
    int64_t MergedLo = 0;
    unsigned MergedSize = 0;

    /// kDEVerified: where the test's shadow address and access mask are
    /// computed when that is in front of a loop the access runs in and its
    /// cover does not (verifiedHoistPoint); null to compute them at the
    /// access.
    Instruction *VerifiedHoist = nullptr;
  };

  void initialize(Module &M, const TargetLibraryInfo &TLI);
  Value *checkActiveThreadCount(IRBuilderBase &IRB, Module &M);
  bool instrumentLoadOrStore(const InstructionInfo &II, const DataLayout &DL);
  bool instrumentAtomic(Instruction *I, const DataLayout &DL);
  void disableInterceptorForInstr(Instruction *I, InstrumentationIRBuilder &IRB);
  bool instrumentInterceptedCalls(
      CallInst *CI, const TargetLibraryInfo &TLI,
      EscapeAnalysisGlobalInfo *EAIGlobal);
  bool
  instrumentMemIntrinsic(Instruction *I, const TargetLibraryInfo &TLI,
                         EscapeAnalysisGlobalInfo *EAIGlobal);
  void chooseInstructionsToInstrument(
      SmallVectorImpl<Instruction *> &Local,
      SmallVectorImpl<InstructionInfo> &All, const TargetLibraryInfo &TLI,
      const DataLayout &DL, const EscapeAnalysisInfo *EAI,
      EscapeAnalysisGlobalInfo *EAIGlobal = nullptr,
      LockOwnershipInfo *LOI = nullptr,
      SingleThreadedInfo *STI = nullptr);

  DenseMap<Instruction *, size_t> createInstrIndexMap(
      SmallVectorImpl<InstructionInfo> &AllInstr);
  template <bool IsPostDom>
  void eliminateInstrByPrePostDominance(
      SmallVectorImpl<InstructionInfo> &AllInstr,
      const DominatorTreeBase<BasicBlock, IsPostDom> *DTBase, AAResults *AA,
      const TargetLibraryInfo &TLI, const LoopInfo *LI, ScalarEvolution *SE,
      const DominatorTree *DT);

  /// True if DomInst's instrumentation call covers everything CurrInst's
  /// would: the same address, and at least as many bytes.
  static bool locationCovers(Instruction *DomInst, Instruction *CurrInst,
                             AAResults *AA);

  /// Widen one access's call to check its neighbours' bytes too, and drop
  /// theirs. See the definition for the conditions.
  void placeWideTests(SmallVectorImpl<InstructionInfo> &AllInstr,
                      const TargetLibraryInfo &TLI, LoopInfo &LI);
  void mergeAdjacentAccesses(SmallVectorImpl<InstructionInfo> &AllInstr,
                             const TargetLibraryInfo &TLI);

  /// Replace the per-iteration checks of contiguous access streams in
  /// sync-free counted innermost loops by one range call per exit edge. See
  /// the definition for the conditions.
  /// Returns true if it emitted a range call.
  bool rangeCheckLoops(SmallVectorImpl<InstructionInfo> &AllInstr,
                       const TargetLibraryInfo &TLI, DominatorTree &DT,
                       LoopInfo &LI, ScalarEvolution &SE);

  /// Accesses that some removed access relies on as its cover.
  SmallPtrSet<const Instruction *, 16> DECoverUsed;

  /// Post-dominance only: true if \p Cover, at its first execution after
  /// \p Removed, accesses the address \p Removed accessed.
  bool sameInstanceAtCover(Instruction *Removed, Instruction *Cover,
                           const DominatorTree &DT);

  /// Union of the synchronization effects over every path from \p FirstInst to
  /// \p SecondInst in program order, plus the cycle through \p RemovedInst
  /// when it lies on one.
  unsigned scanPaths(Instruction *FirstInst, Instruction *SecondInst,
                     Instruction *RemovedInst, const TargetLibraryInfo &TLI,
                     const LoopInfo *LI, ScalarEvolution *SE,
                     bool NeedTermination);

  /// Blocks from which \p BB is reachable, memoized for the current function.
  const SmallPtrSetImpl<const BasicBlock *> *
  getReverseReachable(const BasicBlock *BB);

  DenseMap<const BasicBlock *, SmallPtrSet<const BasicBlock *, 32>>
      RevReachCache;

  /// Whether the current function has a cycle LoopInfo does not describe (a
  /// cycle with more than one entry), computed once per function.
  std::optional<bool> IrreducibleCache;
  bool functionIsIrreducible(const Function &F, const LoopInfo &LI) {
    if (!IrreducibleCache) {
      ReversePostOrderTraversal<const Function *> RPOT(&F);
      IrreducibleCache = containsIrreducibleCFG<const BasicBlock *>(RPOT, LI);
    }
    return *IrreducibleCache;
  }

  /// Whether the current function calls a returns_twice function, or
  /// llvm.eh.sjlj.setjmp (__builtin_setjmp, which carries no such attribute),
  /// whose second return enters a block in its middle; computed once per
  /// function.
  std::optional<bool> ReturnsTwiceCache;
  bool functionCallsReturnsTwice(const Function &F) {
    if (!ReturnsTwiceCache)
      ReturnsTwiceCache =
          F.callsFunctionThatReturnsTwice() ||
          any_of(instructions(F), [](const Instruction &I) {
            const auto *II = dyn_cast<IntrinsicInst>(&I);
            return II && II->getIntrinsicID() == Intrinsic::eh_sjlj_setjmp;
          });
    return *ReturnsTwiceCache;
  }

  /// The cycles of the current function, including those with more than one
  /// entry, computed only for a function that has one.
  std::unique_ptr<CycleInfo> Cycles;
  /// Whether \p BB lies on a cycle with more than one entry, or on one nested
  /// in such a cycle.
  bool inIrreducibleCycle(const BasicBlock *BB) {
    if (!Cycles) {
      Cycles = std::make_unique<CycleInfo>();
      Cycles->compute(*const_cast<Function *>(BB->getParent()));
    }
    for (const Cycle *C = Cycles->getCycle(BB); C; C = C->getParentCycle())
      if (!C->isReducible())
        return true;
    return false;
  }

  /// For the dynamic single-threaded check: the access that computes the
  /// "more than one thread" condition on behalf of each instrumented access,
  /// and the condition once computed.
  DenseMap<const Instruction *, Instruction *> MTCondLeader;
  DenseMap<const Instruction *, Value *> MTCondValue;
  /// -tsan-use-active-thread-count, for the current function: off in a module
  /// that opens an ignore-sync region. A thread created there is not ordered
  /// after the accesses skipped while it was the only one, and stock reports
  /// those races (A10). A region opened in another unit is a stated premise.
  bool ThreadCountGuard = false;

  /// -tsan-evconf-spec, for the current function: per covered access, the
  /// instruction before which its guard is computed (the access itself, or
  /// the terminator of a call-free loop's preheader), and the guard's value
  /// once computed there ("check now").
  DenseMap<const Instruction *, Instruction *> EvConfPoint;
  DenseMap<const Instruction *, Value *> EvConfValue;
  Value *evconfCheckNow(IRBuilderBase &IRB, Module &M);

  /// -tsan-loop-guard: per guarded access, the token of its last check (0:
  /// none yet in this run of the loop) and its loop's count of instructions
  /// that may synchronize; the slots to promote to registers once the
  /// function is instrumented.
  struct LoopGuard {
    AllocaInst *SeenSyncs; // the loop's sync count + 1 at the last check
    AllocaInst *SeenGen;   // __tsan_shadow_generation at the last check
    AllocaInst *Syncs;     // the loop's count of possibly synchronizing insts
  };
  DenseMap<const Instruction *, LoopGuard> LoopGuardFlag;
  SmallVector<AllocaInst *, 8> LoopGuardAllocas;

  /// -tsan-batch-checks: the batches of the current function, each a run of
  /// accesses in one block with nothing between them that can move the
  /// thread's clock, checked by one call placed before the first of them.
  static constexpr unsigned kMaxBatch = 4;
  struct Batch {
    SmallVector<Instruction *, 4> Members;
    /// Instructions after the first member that compute a member's address,
    /// operands first; they are cloned in front of the batch call.
    SmallVector<Instruction *, 4> Rebuild;
  };
  SmallVector<Batch, 8> Batches;
  DenseMap<const Instruction *, unsigned> BatchOf;
  FunctionCallee TsanCheckBatch[kMaxBatch + 1];
  void planBatches(Function &F, ArrayRef<InstructionInfo> AllInstr,
                   const DataLayout &DL);
  void emitBatch(const Batch &B, const DataLayout &DL);
  void planLoopGuards(Function &F, ArrayRef<InstructionInfo> AllInstr,
                      const TargetLibraryInfo &TLI, LoopInfo &LI,
                      ScalarEvolution &SE);

  bool addrPointsToConstantData(Value *Addr);
  int getMemoryAccessFuncIndex(Type *OrigTy, Value *Addr, const DataLayout &DL);
  void InsertRuntimeIgnores(Function &F);

  Type *IntptrTy;
  FunctionCallee TsanFuncEntry;
  FunctionCallee TsanFuncExit;
  FunctionCallee TsanIgnoreBegin;
  FunctionCallee TsanIgnoreEnd;
  // Accesses sizes are powers of two: 1, 2, 4, 8, 16.
  static const size_t kNumberOfAccessSizes = 5;
  FunctionCallee TsanRead[kNumberOfAccessSizes];
  FunctionCallee TsanWrite[kNumberOfAccessSizes];
  // -tsan-inline-hit-test: the entries that continue after the inline hit test
  // (sizes 1-8), the runtime's thread-pointer placeholder, and whether the
  // target's shadow mapping is the one the test hard-codes.
  FunctionCallee TsanReadMiss2[kNumberOfAccessSizes - 1];
  FunctionCallee TsanWriteMiss2[kNumberOfAccessSizes - 1];
  GlobalVariable *TsanThreadPlaceholder = nullptr;
  bool InlineHitTestTarget = false;
  // -tsan-inline-func-entry-exit on a target whose runtime layout the inline
  // form hard-codes.
  bool InlineFuncEntryExitTarget = false;
  void inlineFuncEntryExit(CallInst *Call, Value *PC);
  // With -tsan-inline-hit-test-max-loop, the accesses of the current function
  // that get the inline test; the others keep their call.
  SmallPtrSet<const Instruction *, 16> InlineHitTestSites;
  void chooseInlineHitTestSites(Function &F, ArrayRef<InstructionInfo> Accesses,
                                LoopInfo *LI);
  void emitCheck(IRBuilder<> &IRB, Instruction *Access, bool Verified,
                 FunctionCallee OnAccessFunc, Value *Addr, int Idx,
                 bool IsWrite, bool Plain, Instruction *HoistAt = nullptr);
  // -tsan-de-verified, the current function: the shadow addresses computed in
  // front of a loop, by insertion point and pointer, and the access bits, by
  // insertion point, pointer and (size index, kind).
  DenseMap<std::pair<Instruction *, Value *>, Value *> VerifiedHoistedShadow;
  DenseMap<std::tuple<Instruction *, Value *, unsigned>, Value *>
      VerifiedHoistedBits;
  FunctionCallee TsanUnalignedRead[kNumberOfAccessSizes];
  FunctionCallee TsanUnalignedWrite[kNumberOfAccessSizes];
  FunctionCallee TsanVolatileRead[kNumberOfAccessSizes];
  FunctionCallee TsanVolatileWrite[kNumberOfAccessSizes];
  FunctionCallee TsanUnalignedVolatileRead[kNumberOfAccessSizes];
  FunctionCallee TsanUnalignedVolatileWrite[kNumberOfAccessSizes];
  FunctionCallee TsanCompoundRW[kNumberOfAccessSizes];
  FunctionCallee TsanUnalignedCompoundRW[kNumberOfAccessSizes];
  FunctionCallee TsanAtomicLoad[kNumberOfAccessSizes];
  FunctionCallee TsanAtomicStore[kNumberOfAccessSizes];
  FunctionCallee TsanAtomicRMW[AtomicRMWInst::LAST_BINOP + 1]
                              [kNumberOfAccessSizes];
  FunctionCallee TsanAtomicCAS[kNumberOfAccessSizes];
  FunctionCallee TsanAtomicThreadFence;
  FunctionCallee TsanAtomicSignalFence;
  FunctionCallee TsanVptrUpdate;
  FunctionCallee TsanVptrLoad;
  FunctionCallee MemmoveFn, MemcpyFn, MemsetFn;
  FunctionCallee TsanReadRangeAll, TsanWriteRangeAll;

  // Instrinsics for disabling/enabling instrumentation
  // for specific code section
  FunctionCallee TsanDisableFn, TsanEnableFn;
};

void insertModuleCtor(Module &M) {
  getOrCreateSanitizerCtorAndInitFunctions(
      M, kTsanModuleCtorName, kTsanInitName, /*InitArgTypes=*/{},
      /*InitArgs=*/{},
      // This callback is invoked when the functions are created the first
      // time. Hook them into the global ctors list in that case:
      [&](Function *Ctor, FunctionCallee) { appendToGlobalCtors(M, Ctor, 0); });
}
}  // namespace

static bool tryPeelLoops(Function &F, LoopInfo *LI, ScalarEvolution *SE,
                         DominatorTree *DT, AssumptionCache *AC,
                         const TargetLibraryInfo *TLI,
                         const SyncFreeInfo *SFI) {
  if (!LI || !SE || !DT || F.isDeclaration())
    return false;
  LLVM_DEBUG(dbgs() << "Trying to peel loops in function " << F.getName()
                    << "\n");
  bool Changed = false;

  // Peeling exists here for one reason: to expose an access in the first
  // iteration that dominates the same access in the rest of the loop. That can
  // only happen when some access in the loop is to a fixed address, so peeling
  // a loop without one duplicates code for nothing -- paying compile time and
  // size, and splitting what used to be a single stack into two, which changes
  // how TSan groups the reports raised from it (thread_leak5.c and
  // suppress_same_stacks.cpp both count reports and noticed).
  //
  // Volatile accesses do not count: they are instrumented whatever dominates
  // them.
  auto mayGainFromPeeling = [](const Loop *L) {
    for (const BasicBlock *BB : L->blocks()) {
      for (const Instruction &I : *BB) {
        const Value *Ptr = getLoadStorePointerOperand(&I);
        if (!Ptr)
          continue;
        if (const auto *LI = dyn_cast<LoadInst>(&I); LI && LI->isVolatile())
          continue;
        if (const auto *SI = dyn_cast<StoreInst>(&I); SI && SI->isVolatile())
          continue;
        if (L->isLoopInvariant(Ptr))
          return true;
      }
    }
    return false;
  };

  // -tsan-peel-selective: the peeled iteration covers an access of the rest
  // of the loop only if the two are the same bytes and nothing on the way
  // releases -- the dominance mask -- so ask for exactly that: the loop has
  // no release or unknown synchronization, and some access at a
  // loop-invariant address (a base defined outside the loop, at a constant
  // offset) runs in every iteration. On the measured applications this keeps
  // all the executions peeling can remove and a fraction of its static cost;
  // any stricter count loses executions.
  auto peelCanCover = [&](const Loop *L) {
    const BasicBlock *Latch = L->getLoopLatch();
    if (!Latch || !TLI)
      return false;
    for (const BasicBlock *BB : L->blocks())
      for (const Instruction &I : *BB)
        if (ThreadSanitizer::classifySyncEffect(&I, *TLI, SFI) &
            ThreadSanitizer::SYNC_BLOCKS_DOM)
          return false;
    const DataLayout &DL = F.getParent()->getDataLayout();
    for (const BasicBlock *BB : L->blocks()) {
      if (!DT->dominates(BB, Latch))
        continue;
      for (const Instruction &I : *BB) {
        const Value *Ptr = getLoadStorePointerOperand(&I);
        if (!Ptr)
          continue;
        if (const auto *LD = dyn_cast<LoadInst>(&I); LD && LD->isVolatile())
          continue;
        if (const auto *ST = dyn_cast<StoreInst>(&I); ST && ST->isVolatile())
          continue;
        APInt Off(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
        const Value *Base = Ptr->stripAndAccumulateConstantOffsets(
            DL, Off, /*AllowNonInbounds=*/true);
        if (L->isLoopInvariant(Base))
          return true;
      }
    }
    return false;
  };

  // Collect the innermost loops worth peeling
  SmallVector<Loop *, 8> Worklist;
  for (Loop *L : LI->getLoopsInPreorder()) {
    if (L->isInnermost() &&
        (ClPeelSelective ? peelCanCover(L) : mayGainFromPeeling(L)))
      Worklist.push_back(L);
  }

  for (Loop *L : Worklist) {
    // Put the loop into LoopSimplify form if needed.
    if (!L->isLoopSimplifyForm()) {
      // `simplifyLoop` returns true if it changed the CFG.
      // Pass DT/LI/SE/AC so the analyses stay up to date.
      if (!simplifyLoop(L, DT, LI, SE, AC, nullptr, false)) {
        LLVM_DEBUG(dbgs() << "Skipping peeling: cannot simplify loop " << *L
                          << "\n");
        continue;
      }
      Changed = true;
    }

    // Now that the loop is simplified, check if it can be peeled.
    if (!canPeel(L)) {
      LLVM_DEBUG(dbgs() << "Cannot peel loop " << *L << "\n");
      continue;
    }

    if (!L->isRecursivelyLCSSAForm(*DT, *LI))
      formLCSSARecursively(*L, *DT, LI, SE);

    // Peel one iteration.
    ValueToValueMapTy LVMap;
    if (peelLoop(L, /*PeelCount=*/1, LI, SE, *DT, AC, false, LVMap)) {
      LLVM_DEBUG(dbgs() << "Loop peeled: " << *L);
      Changed = true;
    }
  }
  return Changed;
}

PreservedAnalyses ThreadSanitizerPass::run(Function &F,
                                           FunctionAnalysisManager &FAM) {
  ThreadSanitizer TSan;
  // The per-function (local) escape analysis, when asked for, joins the
  // module-level analyses in the one call below. A separate first call that
  // returned early only when it instrumented something ran the function
  // through the pass a second time otherwise.
  const EscapeAnalysisInfo *LocalEA =
      ClUseEscapeAnalysis ? &FAM.getResult<EscapeAnalysis>(F) : nullptr;

  EscapeAnalysisGlobalInfo *EAGI = nullptr;
  LockOwnershipInfo *LOI = nullptr;
  SingleThreadedInfo *STI = nullptr;

  const auto &MAMProxy = FAM.getResult<ModuleAnalysisManagerFunctionProxy>(F);

  if (ClUseEscapeAnalysisGlobal)
    EAGI = MAMProxy.getCachedResult<EscapeAnalysisGlobal>(*F.getParent());
  if (ClUseSingleThreadedAnalysis || ClUseSWMRAnalysis)
    STI = MAMProxy.getCachedResult<SingleThreaded>(*F.getParent());
  if (ClUseLockOwnershipAnalysis || ClUseLockOwnershipAnalysisUpperbound)
    LOI = MAMProxy.getCachedResult<LockOwnership>(*F.getParent());
  const SyncFreeInfo *SFI = nullptr;
  if (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
      ClUseDominanceAnalysisPostDom)
    SFI = MAMProxy.getCachedResult<SyncFreeAnalysis>(*F.getParent());

  DominatorTree *DT = nullptr;
  PostDominatorTree *PDT = nullptr;
  AAResults *AA = nullptr;
  LoopInfo *LI = nullptr;
  AssumptionCache *AC = nullptr;
  ScalarEvolution *SE = nullptr;
  if (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
      ClUseDominanceAnalysisPostDom) {
    DT = &FAM.getResult<DominatorTreeAnalysis>(F);
    PDT = &FAM.getResult<PostDominatorTreeAnalysis>(F);
    AA = &FAM.getResult<AAManager>(F);
    LI = &FAM.getResult<LoopAnalysis>(F);
    AC = &FAM.getResult<AssumptionAnalysis>(F);
    // Post-dominance needs to know whether a loop between two accesses can
    // spin forever; a computable backedge-taken count settles it.
    SE = &FAM.getResult<ScalarEvolutionAnalysis>(F);
  }
  // The loop guard needs the loops and the addresses' evolution on its own.
  if (ClLoopGuard && !LI) {
    LI = &FAM.getResult<LoopAnalysis>(F);
    SE = &FAM.getResult<ScalarEvolutionAnalysis>(F);
  }

  const bool Instrumented =
      TSan.sanitizeFunction(F, FAM.getResult<TargetLibraryAnalysis>(F),
                            LocalEA, EAGI, LOI, STI, DT, PDT, AA, LI, AC,
                            SE, SFI);
  if (Instrumented)
    return PreservedAnalyses::none();

  return PreservedAnalyses::all();
}

AnalysisKey SyncFreeAnalysis::Key;

SyncFreeInfo SyncFreeAnalysis::run(Module &M, ModuleAnalysisManager &MAM) {
  return SyncFreeInfo(
      M, MAM.getResult<CallGraphAnalysis>(M),
      MAM.getResult<FunctionAnalysisManagerModuleProxy>(M).getManager());
}

PreservedAnalyses ModuleThreadSanitizerPass::run(Module &M,
                                                 ModuleAnalysisManager &MAM) {
  ////
  // First try to peel loops (before any analysis)
  // Try to peel loops to allow domination-based optimization
  if (ClUseLoopPeeling &&
      (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom)) {
    FunctionAnalysisManager &FAM =
        MAM.getResult<FunctionAnalysisManagerModuleProxy>(M).getManager();
    DominatorTree *DT = nullptr;
    LoopInfo *LI = nullptr;
    AssumptionCache *AC = nullptr;
    ScalarEvolution *SE = nullptr;
    bool ModuleCodeChange = false;
    // Sync-freedom of the callees, for the selective policy. Peeling adds no
    // functions and no calls to new callees, so it stays true across it; the
    // result is dropped below with everything else once anything is peeled.
    const SyncFreeInfo *PeelSFI =
        ClPeelSelective ? &MAM.getResult<SyncFreeAnalysis>(M) : nullptr;

    for (auto &F: M) {
      if (F.isDeclaration())
        continue;
      DT = &FAM.getResult<DominatorTreeAnalysis>(F);
      LI = &FAM.getResult<LoopAnalysis>(F);
      SE = &FAM.getResult<ScalarEvolutionAnalysis>(F);
      AC = &FAM.getResult<AssumptionAnalysis>(F);

      bool CodeChange =
          tryPeelLoops(F, LI, SE, DT, AC, &FAM.getResult<TargetLibraryAnalysis>(F),
                       PeelSFI);
      if (CodeChange)
        FAM.invalidate(F, PreservedAnalyses::none());
      ModuleCodeChange |= CodeChange;
    }
    if (ModuleCodeChange)
      MAM.invalidate(M, PreservedAnalyses::none());
  }
  ////

  LLVM_DEBUG({
    dbgs() << "-- Module " << M.getName() << ": ";
    if (ClUseEscapeAnalysis)
      dbgs() << "escape analysis; ";
    else if (ClUseEscapeAnalysisGlobal)
      dbgs() << "global escape analysis; ";
    else
      dbgs() << "capture tracker; ";
    if (ClUseLockOwnershipAnalysis)
      dbgs() << "lock ownership; ";
    if (ClUseSingleThreadedAnalysis)
      dbgs() << "single/multi-threaded; ";
    if (ClUseSWMRAnalysis)
      dbgs() << "SWMR; ";
    if (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
        ClUseDominanceAnalysisPostDom)
      dbgs() << "dominance; ";
    dbgs() << "--\n";
  });

  if (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
      ClUseDominanceAnalysisPostDom) {
    MAM.getResult<SyncFreeAnalysis>(M);
  }

  if (ClUseLockOwnershipAnalysis && ClUseLockOwnershipAnalysisUpperbound)
    errs() << "warning: -tsan-use-lock-ownership and "
              "-tsan-use-lock-ownership-upperbound are mutually exclusive\n";

  if (ClUseEscapeAnalysisGlobal)
    MAM.getResult<EscapeAnalysisGlobal>(M);

  if (ClUseLockOwnershipAnalysis || ClUseLockOwnershipAnalysisUpperbound)
    MAM.getResult<LockOwnership>(M);

  if (ClUseSingleThreadedAnalysis || ClUseSWMRAnalysis)
    MAM.getResult<SingleThreaded>(M);

  insertModuleCtor(M);

  // Declare an external global variable InterceptorEnabled in the module
  // Thread-local: the runtime defines it as THREADLOCAL, and a process-wide
  // flag would let one thread's window suppress interceptors in all others.
  InterceptorEnabled = new GlobalVariable(
      M, Type::getInt1Ty(M.getContext()), /*isConstant=*/false,
      GlobalValue::ExternalLinkage, nullptr, "InterceptorEnabled", nullptr,
      GlobalValue::GeneralDynamicTLSModel);

  return PreservedAnalyses::none();
}

void ThreadSanitizer::initialize(Module &M, const TargetLibraryInfo &TLI) {
  const DataLayout &DL = M.getDataLayout();
  LLVMContext &Ctx = M.getContext();
  IntptrTy = DL.getIntPtrType(Ctx);

  // The inline hit test hard-codes x86-64 Linux's shadow mapping; the runtime
  // checks it at start-up and aborts on a mismatch.
  const Triple TT(M.getTargetTriple());
  InlineHitTestTarget = (ClInlineHitTest || ClDEVerified) &&
                        TT.getArch() == Triple::x86_64 &&
                        TT.isOSLinux();
  InlineFuncEntryExitTarget = ClInlineFuncEntryExit &&
                              TT.getArch() == Triple::x86_64 && TT.isOSLinux();
  if (InlineHitTestTarget || InlineFuncEntryExitTarget) {
    Type *PlaceholderTy = ArrayType::get(Type::getInt8Ty(Ctx), 0);
    TsanThreadPlaceholder = cast<GlobalVariable>(
        M.getOrInsertGlobal("__tsan_thread_placeholder", PlaceholderTy, [&] {
          return new GlobalVariable(M, PlaceholderTy, /*isConstant=*/false,
                                    GlobalValue::ExternalLinkage, nullptr,
                                    "__tsan_thread_placeholder", nullptr,
                                    GlobalValue::InitialExecTLSModel);
        }));
  }

  IRBuilder<> IRB(Ctx);
  AttributeList Attr;
  Attr = Attr.addFnAttribute(Ctx, Attribute::NoUnwind);
  // Initialize the callbacks.
  TsanFuncEntry = M.getOrInsertFunction("__tsan_func_entry", Attr,
                                        IRB.getVoidTy(), IRB.getPtrTy());
  TsanFuncExit =
      M.getOrInsertFunction("__tsan_func_exit", Attr, IRB.getVoidTy());
  TsanIgnoreBegin = M.getOrInsertFunction("__tsan_ignore_thread_begin", Attr,
                                          IRB.getVoidTy());
  TsanIgnoreEnd =
      M.getOrInsertFunction("__tsan_ignore_thread_end", Attr, IRB.getVoidTy());
  IntegerType *OrdTy = IRB.getInt32Ty();
  // With -tsan-preserve-most-entries the plain and unaligned read/write
  // checks go to separate preserve_most entries, so a module built without
  // the flag calls exactly the stock entries, and a module built with it
  // cannot link against a runtime that lacks them.
  const char *PMSuffix = ClPreserveMostEntries ? "_pm" : "";
  auto GetAccessEntry = [&](const Twine &Name) {
    SmallString<64> N;
    (Name + PMSuffix).toVector(N);
    FunctionCallee FC =
        M.getOrInsertFunction(N, Attr, IRB.getVoidTy(), IRB.getPtrTy());
    if (auto *F = dyn_cast<Function>(FC.getCallee());
        F && ClPreserveMostEntries) {
      F->setCallingConv(CallingConv::PreserveMost);
      // A lazily bound PLT slot runs the dynamic linker's resolver on the
      // first call, and glibc's saves only the argument registers and RAX:
      // it clobbers R10, which a preserve_most caller keeps live. Bind
      // through the GOT at load time instead; in an executable the linker
      // relaxes that to a direct call.
      F->addFnAttr(Attribute::NonLazyBind);
    }
    return FC;
  };
  for (size_t i = 0; i < kNumberOfAccessSizes; ++i) {
    const unsigned ByteSize = 1U << i;
    const unsigned BitSize = ByteSize * 8;
    std::string ByteSizeStr = utostr(ByteSize);
    std::string BitSizeStr = utostr(BitSize);
    TsanRead[i] = GetAccessEntry("__tsan_read" + ByteSizeStr);
    TsanWrite[i] = GetAccessEntry("__tsan_write" + ByteSizeStr);

    if ((ClInlineHitTest || ClDEVerified) && i + 1 < kNumberOfAccessSizes) {
      // (thread, address, shadow cell, access word): the runtime continues
      // where MemoryAccess continues after its own hit test.
      TsanReadMiss2[i] = M.getOrInsertFunction(
          "__tsan_read" + ByteSizeStr + "_miss2", Attr, IRB.getVoidTy(),
          IRB.getPtrTy(), IRB.getPtrTy(), IRB.getPtrTy(), IRB.getInt32Ty());
      TsanWriteMiss2[i] = M.getOrInsertFunction(
          "__tsan_write" + ByteSizeStr + "_miss2", Attr, IRB.getVoidTy(),
          IRB.getPtrTy(), IRB.getPtrTy(), IRB.getPtrTy(), IRB.getInt32Ty());
    }

    TsanUnalignedRead[i] = GetAccessEntry("__tsan_unaligned_read" + ByteSizeStr);
    TsanUnalignedWrite[i] =
        GetAccessEntry("__tsan_unaligned_write" + ByteSizeStr);

    SmallString<64> VolatileReadName("__tsan_volatile_read" + ByteSizeStr);
    TsanVolatileRead[i] = M.getOrInsertFunction(
        VolatileReadName, Attr, IRB.getVoidTy(), IRB.getPtrTy());

    SmallString<64> VolatileWriteName("__tsan_volatile_write" + ByteSizeStr);
    TsanVolatileWrite[i] = M.getOrInsertFunction(
        VolatileWriteName, Attr, IRB.getVoidTy(), IRB.getPtrTy());

    SmallString<64> UnalignedVolatileReadName("__tsan_unaligned_volatile_read" +
                                              ByteSizeStr);
    TsanUnalignedVolatileRead[i] = M.getOrInsertFunction(
        UnalignedVolatileReadName, Attr, IRB.getVoidTy(), IRB.getPtrTy());

    SmallString<64> UnalignedVolatileWriteName(
        "__tsan_unaligned_volatile_write" + ByteSizeStr);
    TsanUnalignedVolatileWrite[i] = M.getOrInsertFunction(
        UnalignedVolatileWriteName, Attr, IRB.getVoidTy(), IRB.getPtrTy());

    SmallString<64> CompoundRWName("__tsan_read_write" + ByteSizeStr);
    TsanCompoundRW[i] = M.getOrInsertFunction(
        CompoundRWName, Attr, IRB.getVoidTy(), IRB.getPtrTy());

    SmallString<64> UnalignedCompoundRWName("__tsan_unaligned_read_write" +
                                            ByteSizeStr);
    TsanUnalignedCompoundRW[i] = M.getOrInsertFunction(
        UnalignedCompoundRWName, Attr, IRB.getVoidTy(), IRB.getPtrTy());

    Type *Ty = Type::getIntNTy(Ctx, BitSize);
    Type *PtrTy = PointerType::get(Ctx, 0);
    SmallString<32> AtomicLoadName("__tsan_atomic" + BitSizeStr + "_load");
    TsanAtomicLoad[i] =
        M.getOrInsertFunction(AtomicLoadName,
                              TLI.getAttrList(&Ctx, {1}, /*Signed=*/true,
                                              /*Ret=*/BitSize <= 32, Attr),
                              Ty, PtrTy, OrdTy);

    // Args of type Ty need extension only when BitSize is 32 or less.
    using Idxs = std::vector<unsigned>;
    Idxs Idxs2Or12   ((BitSize <= 32) ? Idxs({1, 2})       : Idxs({2}));
    Idxs Idxs34Or1234((BitSize <= 32) ? Idxs({1, 2, 3, 4}) : Idxs({3, 4}));
    SmallString<32> AtomicStoreName("__tsan_atomic" + BitSizeStr + "_store");
    TsanAtomicStore[i] = M.getOrInsertFunction(
        AtomicStoreName,
        TLI.getAttrList(&Ctx, Idxs2Or12, /*Signed=*/true, /*Ret=*/false, Attr),
        IRB.getVoidTy(), PtrTy, Ty, OrdTy);

    for (unsigned Op = AtomicRMWInst::FIRST_BINOP;
         Op <= AtomicRMWInst::LAST_BINOP; ++Op) {
      TsanAtomicRMW[Op][i] = nullptr;
      const char *NamePart = nullptr;
      if (Op == AtomicRMWInst::Xchg)
        NamePart = "_exchange";
      else if (Op == AtomicRMWInst::Add)
        NamePart = "_fetch_add";
      else if (Op == AtomicRMWInst::Sub)
        NamePart = "_fetch_sub";
      else if (Op == AtomicRMWInst::And)
        NamePart = "_fetch_and";
      else if (Op == AtomicRMWInst::Or)
        NamePart = "_fetch_or";
      else if (Op == AtomicRMWInst::Xor)
        NamePart = "_fetch_xor";
      else if (Op == AtomicRMWInst::Nand)
        NamePart = "_fetch_nand";
      else
        continue;
      SmallString<32> RMWName("__tsan_atomic" + itostr(BitSize) + NamePart);
      TsanAtomicRMW[Op][i] = M.getOrInsertFunction(
          RMWName,
          TLI.getAttrList(&Ctx, Idxs2Or12, /*Signed=*/true,
                          /*Ret=*/BitSize <= 32, Attr),
          Ty, PtrTy, Ty, OrdTy);
    }

    SmallString<32> AtomicCASName("__tsan_atomic" + BitSizeStr +
                                  "_compare_exchange_val");
    TsanAtomicCAS[i] = M.getOrInsertFunction(
        AtomicCASName,
        TLI.getAttrList(&Ctx, Idxs34Or1234, /*Signed=*/true,
                        /*Ret=*/BitSize <= 32, Attr),
        Ty, PtrTy, Ty, Ty, OrdTy, OrdTy);
  }
  TsanVptrUpdate =
      M.getOrInsertFunction("__tsan_vptr_update", Attr, IRB.getVoidTy(),
                            IRB.getPtrTy(), IRB.getPtrTy());
  TsanVptrLoad = M.getOrInsertFunction("__tsan_vptr_read", Attr,
                                       IRB.getVoidTy(), IRB.getPtrTy());
  if (ClBatchChecks) {
    // u32 __tsan_check_batch<k>(u64 kinds, ptr a0, ..., ptr a<k-1>): a leaf in
    // the runtime that runs the fast-path hit test on each member in order
    // and returns the first that missed, or k. preserve_most keeps the
    // caller's registers; nonlazybind keeps a lazy PLT stub from clobbering
    // registers that preserve_most promises to keep.
    for (unsigned K = 2; K <= kMaxBatch; ++K) {
      SmallVector<Type *, kMaxBatch + 1> Params = {IRB.getInt64Ty()};
      Params.append(K, IRB.getPtrTy());
      FunctionCallee FC = M.getOrInsertFunction(
          ("__tsan_check_batch" + Twine(K)).str(),
          FunctionType::get(IRB.getInt32Ty(), Params, /*isVarArg=*/false),
          Attr);
      if (auto *Fn = dyn_cast<Function>(FC.getCallee())) {
        Fn->setCallingConv(CallingConv::PreserveMost);
        Fn->addFnAttr(Attribute::NonLazyBind);
      }
      TsanCheckBatch[K] = FC;
    }
  }
  TsanAtomicThreadFence = M.getOrInsertFunction(
      "__tsan_atomic_thread_fence",
      TLI.getAttrList(&Ctx, {0}, /*Signed=*/true, /*Ret=*/false, Attr),
      IRB.getVoidTy(), OrdTy);

  TsanAtomicSignalFence = M.getOrInsertFunction(
      "__tsan_atomic_signal_fence",
      TLI.getAttrList(&Ctx, {0}, /*Signed=*/true, /*Ret=*/false, Attr),
      IRB.getVoidTy(), OrdTy);

  MemmoveFn =
      M.getOrInsertFunction("__tsan_memmove", Attr, IRB.getPtrTy(),
                            IRB.getPtrTy(), IRB.getPtrTy(), IntptrTy);
  MemcpyFn =
      M.getOrInsertFunction("__tsan_memcpy", Attr, IRB.getPtrTy(),
                            IRB.getPtrTy(), IRB.getPtrTy(), IntptrTy);
  // Declared only when they can be used, so that without the flag, or
  // without dominance-based elimination, every module stays as it was.
  if (ClDELoopRanges &&
      (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
       ClUseDominanceAnalysisPostDom)) {
    TsanReadRangeAll = M.getOrInsertFunction("__tsan_read_range_all", Attr,
                                             IRB.getVoidTy(), IRB.getPtrTy(),
                                             IntptrTy);
    TsanWriteRangeAll = M.getOrInsertFunction("__tsan_write_range_all", Attr,
                                              IRB.getVoidTy(), IRB.getPtrTy(),
                                              IntptrTy);
  }
  MemsetFn = M.getOrInsertFunction(
      "__tsan_memset",
      TLI.getAttrList(&Ctx, {1}, /*Signed=*/true, /*Ret=*/false, Attr),
      IRB.getPtrTy(), IRB.getPtrTy(), IRB.getInt32Ty(), IntptrTy);

  /////////////////////////////////////////////////////////////////////////////
  // This code is for disabling/enabling instrumentation
  // for specific code section
  TsanEnableFn = M.getOrInsertFunction("__tsan_enable", Attr, IRB.getVoidTy());
  TsanDisableFn = M.getOrInsertFunction("__tsan_disable", Attr, IRB.getVoidTy());
}

static bool isVtableAccess(Instruction *I) {
  if (MDNode *Tag = I->getMetadata(LLVMContext::MD_tbaa))
    return Tag->isTBAAVtableAccess();
  return false;
}

// Do not instrument known races/"benign races" that come from compiler
// instrumentatin. The user has no way of suppressing them.
static bool shouldInstrumentReadWriteFromAddress(const Module *M, Value *Addr) {
  // Peel off GEPs and BitCasts.
  Addr = Addr->stripInBoundsOffsets();

  if (GlobalVariable *GV = dyn_cast<GlobalVariable>(Addr)) {
    if (GV->hasSection()) {
      StringRef SectionName = GV->getSection();
      // Check if the global is in the PGO counters section.
      auto OF = Triple(M->getTargetTriple()).getObjectFormat();
      if (SectionName.ends_with(
              getInstrProfSectionName(IPSK_cnts, OF, /*AddSegmentInfo=*/false)))
        return false;
    }
  }

  // Do not instrument accesses from different address spaces; we cannot deal
  // with them.
  if (Addr) {
    Type *PtrTy = cast<PointerType>(Addr->getType()->getScalarType());
    if (PtrTy->getPointerAddressSpace() != 0)
      return false;
  }

  return true;
}

bool ThreadSanitizer::addrPointsToConstantData(Value *Addr) {
  // An address points into the objects it is based on, however it is
  // computed from them: GEPs of any depth, constant expressions, casts,
  // selects and phis. If every such object is a constant global, the read
  // cannot race -- nothing may write it. A pointer loaded from a constant
  // global is an object of its own, and points wherever it points. A
  // constant the linker may replace (weak, common) need not be the one that
  // is read.
  if (ClConstantDataUnderlying) {
    SmallVector<const Value *, 4> Objects;
    getUnderlyingObjects(Addr, Objects, /*LI=*/nullptr, /*MaxLookup=*/0);
    if (!Objects.empty() && all_of(Objects, [](const Value *O) {
          const auto *GV = dyn_cast<GlobalVariable>(O);
          return GV && GV->isConstant() && !GV->isInterposable();
        })) {
      NumOmittedReadsFromConstantGlobals++;
      return true;
    }
  }

  // If this is a GEP, just analyze its pointer operand.
  if (GetElementPtrInst *GEP = dyn_cast<GetElementPtrInst>(Addr))
    Addr = GEP->getPointerOperand();

  if (GlobalVariable *GV = dyn_cast<GlobalVariable>(Addr)) {
    if (GV->isConstant()) {
      // Reads from constant globals can not race with any writes.
      NumOmittedReadsFromConstantGlobals++;
      return true;
    }
  } else if (LoadInst *L = dyn_cast<LoadInst>(Addr)) {
    if (isVtableAccess(L)) {
      // Reads from a vtable pointer can not race with any writes.
      NumOmittedReadsFromVtable++;
      return true;
    }
  }
  return false;
}

using EscReasonTy = EscapeAnalysisInfo::EscReasonTy;

static void updateEscapeStatistics(EscReasonTy Reason) {
  if ((Reason & EscReasonTy(EscapeAnalysisInfo::GPTR_ALIASING)).any())
    ++NumEscGPTRAliasing;
  if ((Reason & EscReasonTy(EscapeAnalysisInfo::PTR_ARG_ALIASING)).any())
    ++NumEscPTRArgAliasing;
  if ((Reason & EscReasonTy(EscapeAnalysisInfo::PASSING_TO_CALL)).any())
    ++NumEscPassingToCall;
  if ((Reason & EscReasonTy(EscapeAnalysisInfo::RET_PTR)).any())
    ++NumEscRetPtr;
  if ((Reason & EscReasonTy(EscapeAnalysisInfo::VOLATILE)).any())
    ++NumEscVolatile;
  if ((Reason & EscReasonTy(EscapeAnalysisInfo::OTHER)).any())
    ++NumEscOther;
  if ((Reason & EscReasonTy(EscapeAnalysisInfo::INVALID)).any())
    ++NumEscInvalid;
  if ((Reason & EscReasonTy(EscapeAnalysisInfo::ESCAPED_CALL)).any())
    ++NumEscCall;
}

// Instrumenting some of the accesses may be proven redundant.
// Currently handled:
//  - read-before-write (within same BB, no calls between)
//  - not captured variables
//
// We do not handle some of the patterns that should not survive
// after the classic compiler optimizations.
// E.g. two reads from the same temp should be eliminated by CSE,
// two writes should be eliminated by DSE, etc.
//
// 'Local' is a vector of insns within the same BB (no calls between).
// 'All' is a vector of insns that will be instrumented.

// Every load of \p G is an atomic acquire or stronger and G's address goes
// nowhere else. A pointer published into G by a release store is then
// received under acquire, and TSan orders the publisher's earlier accesses
// before the reader's. Only for a G no other unit can load: the loads of an
// external G in another unit, or of one reached through its section or
// assembler text, are not among its users here (E2).
static bool allLoadsAcquire(const GlobalVariable *G) {
  if (!G->hasLocalLinkage())
    return false;
  for (const User *U : G->users()) {
    if (const auto *LI = dyn_cast<LoadInst>(U)) {
      if (!LI->isAtomic() ||
          !isAtLeastOrStrongerThan(LI->getOrdering(), AtomicOrdering::Acquire))
        return false;
      continue;
    }
    if (const auto *SI = dyn_cast<StoreInst>(U); SI && SI->getPointerOperand() == G)
      continue;
    return false; // address taken, GEP, call: readers we cannot see
  }
  // Last: it reads all of the module's assembler text.
  return !isReachableOutsideIR(*G, collectModuleAsm(*G->getParent()));
}

// The escape sites of an access's object that lie on paths after the access,
// by kind. Walks the object's uses the way capture tracking does. Only sites
// reachable from the access count: an escape on a path the access is not on
// cannot hand the object to another thread in an execution containing the
// access. A pointer stored into another local is not followed (that is
// points-to analysis), and any use the walk does not recognise is recorded as
// one it cannot vouch for; both keep the access.
namespace {
enum LaterEscapeKind {
  ThreadCreate,
  StoreToProtectedGlobal,
  AtomicPublishAcquired,
  StoreUnderLockOther,
  AtomicReleaseOther,
  PlainStore,
  UnknownCall,
  InternalCall,
  Return,
  OtherUse,
  NumLaterEscapeKinds
};
struct LaterEscapes {
  std::bitset<NumLaterEscapeKinds> Seen;
  bool ArgObject = false;
  /// True when nothing reachable is a publication another thread could
  /// receive unordered -- including when nothing is reachable at all. A
  /// release-like publication orders the access before its receiver's
  /// accesses, but not before those of a thread the receiver hands the
  /// object on to by a relaxed store or any other unordered channel: that
  /// thread's access races with the elided one, and stock reports it (E1).
  /// So only -tsan-ea-trust-first-receiver counts them.
  bool noUnorderedPublication() const {
    auto Rest = Seen;
    if (ClEATrustFirstReceiver) {
      Rest.reset(ThreadCreate);
      Rest.reset(StoreToProtectedGlobal);
      Rest.reset(AtomicPublishAcquired);
    }
    return Rest.none();
  }
};
} // namespace

static LaterEscapes
collectLaterEscapes(Instruction *Access, Value *Addr,
                    const TargetLibraryInfo &TLI, LockOwnershipInfo *LOI) {
  LaterEscapes LE;
  auto &Seen = LE.Seen;
  // Reason about the objects the escape analysis reasoned about, not the SSA
  // value the address happens to be. When the address is a pointer loaded
  // from memory, getUnderlyingObject stops at the load and its uses are just
  // this access, so no later escape is ever seen and the access is elided
  // although the object is published elsewhere. getUnderlyingMayEscObjs looks
  // through the load to the object; if it cannot -- an incomplete walk, a
  // pointer that came out of memory (Loaded), an argument, or anything that
  // is not a local whose uses we can enumerate -- we cannot vouch for what
  // happens to it later, so the access is kept.
  bool IsComplete = true;
  const auto Objs = EscapeAnalysisInfo::getUnderlyingMayEscObjs(
      Addr, TLI, /*MaxLookup default*/ 20, nullptr, &IsComplete);
  if (!IsComplete || Objs.empty()) {
    Seen.set(OtherUse);
    return LE;
  }
  SmallVector<const Value *, 16> Roots;
  for (const auto &UO : Objs) {
    if (UO.Loaded) {
      Seen.set(OtherUse);
      return LE;
    }
    if (isa<Argument>(UO.Obj)) {
      LE.ArgObject = true;
      return LE;
    }
    if (!isa<AllocaInst>(UO.Obj) && !isNoAliasCall(UO.Obj)) {
      Seen.set(OtherUse);
      return LE;
    }
    Roots.push_back(UO.Obj);
  }
  const auto Reachable = [&](const Instruction *Site) {
    return Site->getFunction() == Access->getFunction() &&
           isPotentiallyReachable(Access, Site);
  };
  const auto ClassifyStoreTo = [&](const Value *Dest, const Instruction *Site,
                                   bool Atomic, AtomicOrdering Ord) {
    const Value *DObj = getUnderlyingObject(Dest);
    // Into a container other than a global -- a local, a heap block, the
    // caller's memory behind an argument: what becomes of the container is
    // not followed. A store on the access's path counts whichever side of it
    // it is on: it may come before the access and the container be published
    // after it, with the access unordered with the receiver (EA-P2b; only
    // locals were counted, and a store into anything else before the access
    // was dropped). A store on a path the access is not on cannot put the
    // address there in an execution containing the access.
    if (!isa<GlobalVariable>(DObj)) {
      if (Reachable(Site) || (Site->getFunction() == Access->getFunction() &&
                              isPotentiallyReachable(Site, Access)))
        Seen.set(OtherUse);
      return;
    }
    if (!Reachable(Site))
      return;
    const auto *G = dyn_cast<GlobalVariable>(DObj);
    if (Atomic && isAtLeastOrStrongerThan(Ord, AtomicOrdering::Release)) {
      Seen.set(G && allLoadsAcquire(G) ? AtomicPublishAcquired
                                       : AtomicReleaseOther);
      return;
    }
    if (LOI && LOI->isUnderAnyLock(Site)) {
      Seen.set(G && LOI->isProtectedGV(G) ? StoreToProtectedGlobal
                                              : StoreUnderLockOther);
      return;
    }
    Seen.set(PlainStore);
  };
  SmallVector<const Value *, 16> Work(Roots.begin(), Roots.end());
  SmallPtrSet<const Value *, 32> Visited;
  while (!Work.empty()) {
    const Value *V = Work.pop_back_val();
    if (!Visited.insert(V).second)
      continue;
    for (const Use &U : V->uses()) {
      const auto *User = dyn_cast<Instruction>(U.getUser());
      if (!User) {
        Seen.set(OtherUse);
        continue;
      }
      if (isa<GetElementPtrInst>(User) || isa<BitCastInst>(User) ||
          isa<AddrSpaceCastInst>(User) || isa<PHINode>(User) ||
          isa<SelectInst>(User)) {
        Work.push_back(User);
        continue;
      }
      if (const auto *SI = dyn_cast<StoreInst>(User)) {
        if (SI->getValueOperand() == V) // the pointer itself is stored
          ClassifyStoreTo(SI->getPointerOperand(), SI, SI->isAtomic(),
                          SI->getOrdering());
        continue; // a store into the object is not an escape
      }
      if (isa<LoadInst>(User) || isa<ICmpInst>(User) || isa<MemIntrinsic>(User))
        continue; // reading, writing or copying the object's bytes
      if (const auto *CB = dyn_cast<CallBase>(User)) {
        if (!CB->isArgOperand(&U)) {
          Seen.set(OtherUse);
          continue;
        }
        const unsigned ArgNo = CB->getArgOperandNo(&U);
        // A call that returns a pointer into this argument -- a `returned`
        // parameter, an aliasing intrinsic, strchr, strcpy, fgets, realloc
        // (TargetLibraryInfo::returnsPointerIntoArg) -- hands the object
        // back under another name: what is later done with the result is
        // done with the object, so the result's uses are walked as well.
        // They were not, so `%r = strchr(%b); store %r, @g` after the
        // access was no later escape of %b (shape 21).
        if (getArgumentAliasingToReturnedPointer(CB, false) == U.get() ||
            EscapeAnalysisInfo::getLibCallArgReturnedInto(CB, TLI) == U.get())
          Work.push_back(CB);
        // A library call that stores a pointer into this argument through
        // another argument (strtol's end pointer) is a store of the address
        // into that slot, and is classified as one: a local slot is not
        // followed (kept), a global slot is a plain publication (shape 22).
        if (const Function *LibCallee = CB->getCalledFunction()) {
          LibFunc LF;
          unsigned Src, Dst;
          if (TLI.getLibFunc(*LibCallee, LF) && TLI.has(LF) &&
              TargetLibraryInfo::storesArgThroughArg(LF, Src, Dst) &&
              ArgNo == Src && Dst < CB->arg_size() &&
              !isa<ConstantPointerNull>(
                  CB->getArgOperand(Dst)->stripPointerCasts()))
            ClassifyStoreTo(CB->getArgOperand(Dst), CB, /*Atomic=*/false,
                            AtomicOrdering::NotAtomic);
        }
        if (CB->doesNotCapture(ArgNo) || !Reachable(CB))
          continue;
        const Function *Callee = CB->getCalledFunction();
        if (Callee && isKnownThreadCreator(*Callee))
          Seen.set(ThreadCreate);
        else if (!Callee || Callee->isDeclaration())
          Seen.set(UnknownCall);
        else
          Seen.set(InternalCall);
        continue;
      }
      if (isa<ReturnInst>(User)) {
        if (Reachable(User))
          Seen.set(Return);
        continue;
      }
      Seen.set(OtherUse); // ptrtoint, insertvalue, ...
    }
  }
  return LE;
}

static void attributeFlowSensitiveElision(const LaterEscapes &LE) {
  NumFSOnlyElided++;
  if (LE.ArgObject) {
    NumFSOnlyArgObject++;
    return;
  }
  const auto &Seen = LE.Seen;
  if (Seen.none()) {
    NumFSOnlyNoReachableSite++;
    return;
  }
  if (Seen.count() > 1) {
    NumFSOnlyMixed++;
    return;
  }
  if (Seen[ThreadCreate])
    NumFSOnlyThreadCreate++;
  else if (Seen[StoreToProtectedGlobal])
    NumFSOnlyStoreToProtectedGlobal++;
  else if (Seen[AtomicPublishAcquired])
    NumFSOnlyAtomicPublishAcquired++;
  else if (Seen[StoreUnderLockOther])
    NumFSOnlyStoreUnderLockOther++;
  else if (Seen[AtomicReleaseOther])
    NumFSOnlyAtomicReleaseOther++;
  else if (Seen[PlainStore])
    NumFSOnlyPlainStore++;
  else if (Seen[UnknownCall])
    NumFSOnlyUnknownCall++;
  else if (Seen[InternalCall])
    NumFSOnlyInternalCall++;
  else if (Seen[Return])
    NumFSOnlyReturn++;
  else
    NumFSOnlyOtherUse++;
}

void ThreadSanitizer::chooseInstructionsToInstrument(
    SmallVectorImpl<Instruction *> &Local,
    SmallVectorImpl<InstructionInfo> &All, const TargetLibraryInfo &TLI,
    const DataLayout &DL, const EscapeAnalysisInfo *EAI,
    EscapeAnalysisGlobalInfo *EAIGlobal,
    LockOwnershipInfo *LOI,
    SingleThreadedInfo *STI) {
  DenseMap<Value *, size_t> WriteTargets; // Map of addresses to index in All
  // Iterate from the end.
  for (Instruction *I : reverse(Local)) {
    LLVM_DEBUG(dbgs() << "\nchooseI: " << *I << "\n");

    const bool IsWrite = isa<StoreInst>(*I);
    Value *Addr = IsWrite ? cast<StoreInst>(I)->getPointerOperand()
                          : cast<LoadInst>(I)->getPointerOperand();

    if (!shouldInstrumentReadWriteFromAddress(I->getModule(), Addr))
      continue;

    if (!IsWrite) {
      const auto WriteEntry = WriteTargets.find(Addr);
      if (!ClInstrumentReadBeforeWrite && WriteEntry != WriteTargets.end()) {
        auto &WI = All[WriteEntry->second];
        // If we distinguish volatile accesses and if either the read or write
        // is volatile, do not omit any instrumentation.
        const bool AnyVolatile =
            ClDistinguishVolatile && (cast<LoadInst>(I)->isVolatile() ||
                                      cast<StoreInst>(WI.Inst)->isVolatile());
        if (!AnyVolatile) {
          // We will write to this temp, so no reason to analyze the read.
          // Mark the write instruction as compound.
          WI.Flags |= InstructionInfo::kCompoundRW;
          NumOmittedReadsBeforeWrite++;
          continue;
        }
      }

      if (addrPointsToConstantData(Addr)) {
        // Addr points to some constant data -- it can not race with any writes.
        continue;
      }
    }

    // 1. Default (capture tracking). The question is whether the VARIABLE --
    // the alloca -- may be captured, not whether this particular address
    // value may be. Upstream asks about Addr, which for a field or element of
    // a local aggregate is a GEP whose only use is the access itself: never
    // captured, however thoroughly the object was published by foo(&s) or by
    // storing &s to a global. Every field write after such a publication was
    // elided, in stock TSan as much as here. Asking about the object is what
    // the comment always meant.
    // Upstream fixed the same defect in bf6986f9f09f (April 2025) with
    // findAllocaForValue, which also resolves an address built through phis
    // and selects to its single alloca; this baseline predates that commit,
    // so the form is taken from there.
    const AllocaInst *AI = findAllocaForValue(Addr);
    if (AI && ClOmitNonCaptured && !PointerMayBeCaptured(AI, true, true)) {
      LLVM_DEBUG(dbgs() << "PointerMayBeCaptured -- Instruction omitted\n");
      NumOmittedNonCaptured++;
      continue;
    }

    // 2. If escape analysis is enabled
    if (EAI) {
      bool InstrOmitted = false;
      for (const UnderlObjTy &UnderlObj :
           EscapeAnalysisInfo::getUnderlyingMayEscObjs(Addr, TLI)) {
        EscReasonTy EscReason;
        const bool IsEscaped = EAI->isEscapedForBB(
            I->getParent(), UnderlObj, &EscReason);
        if (IsEscaped) {
          InstrOmitted = false;
          break;
        }
        InstrOmitted = true;
      }
      if (InstrOmitted) {
        LLVM_DEBUG(dbgs() << "Instruction omitted\n");
        NumOmittedNonEscaped++;
        continue;
      }
    } else if ((EAIGlobal != nullptr)) {
      EscReasonTy EscReason;
      // Flow-sensitive: "escaped on some path from entry to this block". An
      // access before the object's address is published is elided even if the
      // object escapes later; see the note on ClUseEscapeAnalysisGlobal for
      // what that does and does not preserve.
      if (!EAIGlobal->isEscapedUndrlObjOrPointee(
              Addr, TLI, I->getParent(), EscReason)) {
        // Not escaped on any path to here. Whether that is enough depends on
        // what happens after; see ClEASoundFlowSensitive.
        bool Elide = true;
        if (ClEASoundFlowSensitive || ClAttributeFlowSensitivity) {
          EscReasonTy AnywhereReason;
          if (EAIGlobal->isEscapedUndrlObjOrPointeeAnywhere(
                  Addr, TLI, I->getFunction(), AnywhereReason)) {
            const LaterEscapes LE = collectLaterEscapes(I, Addr, TLI, LOI);
            if (ClAttributeFlowSensitivity)
              attributeFlowSensitiveElision(LE);
            if (ClEASoundFlowSensitive) {
              // A volatile access is an escape the walk does not model.
              const bool Volatile =
                  (AnywhereReason &
                   EscReasonTy(EscapeAnalysisInfo::VOLATILE)).any();
              Elide = !LE.ArgObject && !Volatile &&
                      LE.noUnorderedPublication();
              if (!Elide)
                NumEAKeptByLaterEscape++;
              else if (LE.Seen.any())
                NumEAElidedReleaseLike++;
              else
                NumEAElidedNoReachableEscape++;
            }
          }
        }
        if (Elide) {
          LLVM_DEBUG(dbgs() << "Instruction omitted due to escape analysis\n");
          NumOmittedNonEscaped++;
          continue;
        }
      } else {
        updateEscapeStatistics(EscReason);
      }
    }

    // 3. If lock ownership analysis is available
    if ((LOI != nullptr)) {
      if (ClUseLockOwnershipAnalysisUpperbound) {
        LLVM_DEBUG(dbgs() << "Lock ownership analysis -- upper bound\n");
        if (LOI->isInsideCriticalSection(I)) {
          if (const Value *V = getUnderlyingObject(Addr);
              isa<GlobalVariable>(V)) {
            LLVM_DEBUG(dbgs() << "Instruction omitted due to lock ownership\n");
            NumOmittedByLockOwnershipUpperbound++;
            continue;
          }
        }
      } else if (ClUseLockOwnershipAnalysis) {
        LLVM_DEBUG(dbgs() << "Lock ownership analysis\n");
        if (const Value *V = getUnderlyingObject(Addr))
          if (const auto *GV = dyn_cast<GlobalVariable>(V))
            if (LOI->isProtectedGV(GV)) {
              LLVM_DEBUG(dbgs()
                         << "Instruction omitted due to lock ownership\n");
              NumOmittedByLockOwnership++;
              continue;
            }
      }
    }

    // 3b. Skip accesses that run before the program has created any thread.
    // Whole functions are skipped earlier, in sanitizeFunction; this catches
    // main, whose prefix is single-threaded and whose remainder usually is
    // not, so it can only be classified one access at a time.
    if (ClUseSingleThreadedAnalysis && (STI != nullptr) &&
        STI->isSingleThreaded(I)) {
      // An access can be dropped here on the strength of no thread existing.
      // That is a statement about races; TSan's use-after-free reporting also
      // rides on this instrumentation and does not need a second thread, so
      // under -tsan-stc-preserve-uaf only accesses to memory that cannot be
      // freed are dropped.
      const Value *Obj = ClStcPreserveUaf ? getUnderlyingObject(Addr) : nullptr;
      if (!ClStcPreserveUaf || isa<AllocaInst>(Obj) ||
          isa<GlobalVariable>(Obj) || isa<Constant>(Obj)) {
        LLVM_DEBUG(dbgs() << "Instruction omitted: single-threaded context\n");
        NumOmittedBySingleThreaded++;
        continue;
      }
      LLVM_DEBUG(dbgs() << "Single-threaded, but may be heap: kept for "
                           "use-after-free reporting\n");
    }

    // 4. Skip instrumentation if SWMR (Single-Writer/Multiple-Reader) analysis is
    // enabled and indicates this global variable is read-only. This
    if (ClUseSWMRAnalysis && STI) {
      if (const Value *V = getUnderlyingObject(Addr))
        if (const auto *GV = dyn_cast<GlobalVariable>(V)) {
          if (STI->isSWMRGlobal(GV)) {
            LLVM_DEBUG(dbgs() << "Global variable " << GV->getName()
                              << " is read-only\n");
            NumOmittedBySWMR++;
            continue;
          }
        }
    }

    LLVM_DEBUG(dbgs() << "Instruction instrumented\n");

    // Instrument this instruction.
    All.emplace_back(I);
    if (IsWrite) {
      // For read-before-write and compound instrumentation we only need one
      // write target, and we can override any previous entry if it exists.
      WriteTargets[Addr] = All.size() - 1;
    }
  }
  Local.clear();
}

DenseMap<Instruction *, size_t> ThreadSanitizer::createInstrIndexMap(
      SmallVectorImpl<InstructionInfo> &AllInstr) {
  DenseMap<Instruction *, size_t> InstToIndexInAll;
  for (size_t i = 0; i < AllInstr.size(); ++i)
    if (AllInstr[i].Inst) // Ensure the instruction hasn't been removed
      InstToIndexInAll[AllInstr[i].Inst] = i;
  return InstToIndexInAll;
}

const SmallPtrSetImpl<const BasicBlock *> *
ThreadSanitizer::getReverseReachable(const BasicBlock *BB) {
  const auto It = RevReachCache.find(BB);
  if (It != RevReachCache.end())
    return &It->second;

  SmallPtrSet<const BasicBlock *, 32> Reach;
  SmallVector<const BasicBlock *, 32> Worklist;
  Reach.insert(BB);
  Worklist.push_back(BB);
  while (!Worklist.empty())
    for (const BasicBlock *Pred : predecessors(Worklist.pop_back_val()))
      if (Reach.insert(Pred).second)
        Worklist.push_back(Pred);

  return &RevReachCache.try_emplace(BB, std::move(Reach)).first->second;
}

/// True if \p I's instrumentation call checks exactly one shadow granule --
/// mirroring the choice instrumentLoadOrStore makes between the aligned and
/// the unaligned entry points. An access of 3, 5, 6 or 7 bytes has no entry
/// point at all and gets no call, so it checks nothing.
static bool checksOneGranule(Instruction *I, const DataLayout &DL) {
  const uint64_t Size = DL.getTypeStoreSize(getLoadStoreType(I));
  if (!isPowerOf2_64(Size) || Size > 8)
    return false;
  const Align Alignment = getLoadStoreAlignment(I);
  return Alignment >= Align(8) || Alignment.value() % Size == 0;
}

/// Condition (2) of redundancy: DomInst's instrumentation call must cover
/// everything CurrInst's would.
///
/// Both halves are needed. isMustAlias establishes that the two accesses start
/// at the same address but says nothing about their extent -- two
/// MemoryLocations with the same pointer and different sizes are still
/// MustAlias -- so a dominating one-byte write would otherwise be taken to
/// cover an eight-byte one, and races on the remaining seven bytes would go
/// unreported.
bool ThreadSanitizer::locationCovers(Instruction *DomInst,
                                     Instruction *CurrInst, AAResults *AA) {
  const MemoryLocation DomLoc = MemoryLocation::get(DomInst);
  const MemoryLocation CurrLoc = MemoryLocation::get(CurrInst);

  if (!DomLoc.Size.hasValue() || !CurrLoc.Size.hasValue() ||
      DomLoc.Size.isScalable() || CurrLoc.Size.isScalable())
    return false;
  if (DomLoc.Size.getValue().getFixedValue() <
      CurrLoc.Size.getValue().getFixedValue())
    return false;

  // The runtime checks a 16-byte or unaligned access granule by granule and
  // stops at the first granule that reports a race, leaving it marked. The
  // other access, had it stayed, would have passed over the marked granule
  // and gone on to check the next one -- a race nothing else reports. Within
  // one granule a report leaves nothing unchecked for either access.
  const DataLayout &DL = DomInst->getModule()->getDataLayout();
  if (!checksOneGranule(DomInst, DL) || !checksOneGranule(CurrInst, DL))
    return false;

  if (AA && AA->isMustAlias(DomLoc, CurrLoc))
    return true;

  // Alias analysis is conservative about some address computations that
  // nonetheless denote the same address by construction. If both pointers
  // reduce to the same SSA base with the same constant displacement, they are
  // the same address whatever AA managed to prove -- and since the base is one
  // SSA value, the two accesses see the same instance of it -- at least under
  // dominance; post-dominance checks that separately (condition (5)).
  const unsigned Bits = DL.getIndexTypeSizeInBits(DomLoc.Ptr->getType());
  if (Bits != DL.getIndexTypeSizeInBits(CurrLoc.Ptr->getType()))
    return false;

  APInt DomOff(Bits, 0), CurrOff(Bits, 0);
  const Value *DomBase = DomLoc.Ptr->stripAndAccumulateConstantOffsets(
      DL, DomOff, /*AllowNonInbounds=*/true);
  const Value *CurrBase = CurrLoc.Ptr->stripAndAccumulateConstantOffsets(
      DL, CurrOff, /*AllowNonInbounds=*/true);
  return DomBase == CurrBase && DomOff == CurrOff;
}

/// A value the removed access used is redefined before the cover runs only if
/// its defining block runs again in between -- and every such block dominates
/// the removed access. So walk the paths from \p Removed to the first \p Cover
/// after it: if no block entered on the way dominates \p Removed, every value
/// it saw is unchanged when \p Cover runs, and condition (2) holds as it was
/// checked. The walk takes in the cover's own block, whose prefix runs before
/// the cover: a phi there is the loop-carried pointer of the common case, a
/// store in the loop body "covered" by the next iteration's store in the
/// header.
///
/// If some block does run again, alias analysis may no longer be trusted: it
/// answers for values evaluated together. What still holds is one shared SSA
/// base at the same constant offset, provided the base is not defined in a
/// block the walk entered.
bool ThreadSanitizer::sameInstanceAtCover(Instruction *Removed,
                                          Instruction *Cover,
                                          const DominatorTree &DT) {
  BasicBlock *RemovedBB = Removed->getParent();
  BasicBlock *CoverBB = Cover->getParent();
  if (RemovedBB == CoverBB && Removed->comesBefore(Cover))
    return true; // straight-line code, nothing runs twice in between

  const SmallPtrSetImpl<const BasicBlock *> *ReachesCover =
      getReverseReachable(CoverBB);
  SmallPtrSet<const BasicBlock *, 32> Entered;
  SmallVector<const BasicBlock *, 16> Worklist;
  bool Reentered = false;
  auto enter = [&](const BasicBlock *BB) {
    if (!ReachesCover->count(BB) || !Entered.insert(BB).second)
      return;
    Reentered |= DT.dominates(BB, RemovedBB);
    if (BB != CoverBB)
      Worklist.push_back(BB);
  };
  for (const BasicBlock *Succ : successors(RemovedBB))
    enter(Succ);
  while (!Worklist.empty())
    for (const BasicBlock *Succ : successors(Worklist.pop_back_val()))
      enter(Succ);
  if (!Reentered)
    return true;

  const DataLayout &DL = Removed->getModule()->getDataLayout();
  const Value *RemovedPtr = getLoadStorePointerOperand(Removed);
  const Value *CoverPtr = getLoadStorePointerOperand(Cover);
  const unsigned Bits = DL.getIndexTypeSizeInBits(RemovedPtr->getType());
  if (Bits != DL.getIndexTypeSizeInBits(CoverPtr->getType()))
    return false;
  APInt RemovedOff(Bits, 0), CoverOff(Bits, 0);
  const Value *RemovedBase = RemovedPtr->stripAndAccumulateConstantOffsets(
      DL, RemovedOff, /*AllowNonInbounds=*/true);
  const Value *CoverBase = CoverPtr->stripAndAccumulateConstantOffsets(
      DL, CoverOff, /*AllowNonInbounds=*/true);
  if (RemovedBase != CoverBase || RemovedOff != CoverOff)
    return false;
  const auto *BaseInst = dyn_cast<Instruction>(RemovedBase);
  return !BaseInst || !Entered.count(BaseInst->getParent());
}

/// One call may check the bytes of several accesses when that is exactly
/// what their separate calls would have checked, at the same point in the
/// happens-before order. So a group qualifies only if:
///   - its accesses are all reads or all writes (plain: no volatile, compound,
///     vtable or swifterror access), in one block, with every instruction
///     between the first and the last free of synchronization and guaranteed
///     to pass control on -- so the later accesses do execute, and in the
///     epoch the widened call runs in;
///   - they share one SSA base at constant offsets, and their bytes form one
///     run with no gap, of 2, 4 or 8 bytes, whose start is provably aligned
///     to its size -- so the widened call checks one granule (see shape 26)
///     and no byte that is not accessed;
///   - no access dropped from the group is the cover some removed access
///     relies on: that cover's check must stay where it was.
/// The widened call sits at the group's first access. A race on a later
/// access's bytes is then reported at the first access's pc, with the
/// group's size.
/// -tsan-de-verified-wide and its census (de-verified-wide.md). The inline hit
/// test is exact at any site: it is the first step of the runtime's own check,
/// and on a miss the runtime continues where its check would. So where it goes
/// is a question of cost alone, and it goes where its location was likely
/// checked earlier in the same epoch: an earlier access through the same
/// pointer, of the same size, of a kind whose record the test matches (a
/// write's for a write; any for a read), with nothing between that may
/// release. That likelihood is estimated by one forward dataflow per location
/// over static block frequencies: the value entering a block is the
/// frequency-weighted mean of what its predecessors pass on; an access of the
/// location sets it to 1, an instruction that may release to 0, and so does
/// the pointer's own definition: an SSA pointer defined in a loop is a new
/// address in every iteration, and nothing checked through its old value
/// helps the new one. A back edge of a loop that holds none of these passes
/// the value through unchanged, and is left out of the mean, so that such
/// loops need no iteration. Estimates err low when the rounds run out, which
/// only places fewer tests.
void ThreadSanitizer::placeWideTests(SmallVectorImpl<InstructionInfo> &AllInstr,
                                     const TargetLibraryInfo &TLI,
                                     LoopInfo &LI) {
  if (AllInstr.empty())
    return;
  Function &F = *AllInstr.front().Inst->getFunction();
  const DataLayout &DL = F.getParent()->getDataLayout();

  auto isWriteRecord = [](const InstructionInfo &II) {
    return isa<StoreInst>(II.Inst) || (II.Flags & InstructionInfo::kCompoundRW);
  };
  auto sizeOf = [&](Instruction *I) {
    return DL.getTypeStoreSize(getLoadStoreType(I)).getFixedValue();
  };
  // What emitCheck takes: a plain aligned 1-8 byte load or store.
  auto testable = [&](const InstructionInfo &II) {
    Instruction *I = II.Inst;
    if ((II.Flags & InstructionInfo::kCompoundRW) || II.MergedSize ||
        isVtableAccess(I))
      return false;
    bool Volatile;
    if (const auto *L = dyn_cast<LoadInst>(I))
      Volatile = L->isVolatile();
    else if (const auto *S = dyn_cast<StoreInst>(I))
      Volatile = S->isVolatile();
    else
      return false;
    if (Volatile && ClDistinguishVolatile)
      return false;
    if (getLoadStorePointerOperand(I)->isSwiftError())
      return false;
    const uint64_t Size = sizeOf(I);
    return (Size == 1 || Size == 2 || Size == 4 || Size == 8) &&
           getLoadStoreAlignment(I) >= Align(Size);
  };

  // Locations: accesses through one pointer value, of one size.
  DenseMap<std::pair<const Value *, uint64_t>, SmallVector<size_t, 4>> Groups;
  for (size_t Idx = 0; Idx < AllInstr.size(); ++Idx) {
    Instruction *I = AllInstr[Idx].Inst;
    if ((!isa<LoadInst>(I) && !isa<StoreInst>(I)) || isVtableAccess(I))
      continue;
    Groups[{getLoadStorePointerOperand(I), sizeOf(I)}].push_back(Idx);
  }

  // Blocks in reverse post-order, positions of the accesses in their blocks,
  // and the positions of the instructions that may release.
  ReversePostOrderTraversal<Function *> RPOT(&F);
  SmallVector<BasicBlock *, 32> Blocks(RPOT.begin(), RPOT.end());
  const unsigned N = Blocks.size();
  DenseMap<const BasicBlock *, unsigned> Order;
  for (unsigned K = 0; K < N; ++K)
    Order[Blocks[K]] = K;
  DenseMap<const Instruction *, unsigned> AccessIdx;
  for (size_t Idx = 0; Idx < AllInstr.size(); ++Idx)
    AccessIdx[AllInstr[Idx].Inst] = Idx;
  SmallVector<unsigned, 64> Pos(AllInstr.size(), 0);
  SmallVector<SmallVector<unsigned, 2>, 32> Releases(N);
  for (unsigned K = 0; K < N; ++K) {
    unsigned P = 0;
    for (Instruction &I : *Blocks[K]) {
      if (const auto It = AccessIdx.find(&I); It != AccessIdx.end())
        Pos[It->second] = P;
      else if (classifySyncEffect(&I, TLI, SFI) & SYNC_BLOCKS_DOM)
        Releases[K].push_back(P);
      ++P;
    }
  }
  // Loops holding an instruction that may release.
  SmallPtrSet<const Loop *, 8> LoopReleases;
  for (unsigned K = 0; K < N; ++K)
    if (!Releases[K].empty())
      for (const Loop *L = LI.getLoopFor(Blocks[K]); L; L = L->getParentLoop())
        LoopReleases.insert(L);

  // Incoming edges, weighted by static frequency.
  BranchProbabilityInfo BPI(F, LI, &TLI);
  BlockFrequencyInfo BFI(F, BPI, LI);
  struct InEdge {
    unsigned From;
    double W;
    bool Back;
  };
  SmallVector<SmallVector<InEdge, 2>, 32> Preds(N);
  for (unsigned K = 0; K < N; ++K) {
    SmallPtrSet<const BasicBlock *, 4> Seen;
    for (BasicBlock *P : predecessors(Blocks[K])) {
      const auto It = Order.find(P);
      if (It == Order.end() || !Seen.insert(P).second)
        continue;
      const double W = double(
          (BFI.getBlockFreq(P) * BPI.getEdgeProbability(P, Blocks[K]))
              .getFrequency());
      Preds[K].push_back({It->second, W, It->second >= K});
    }
  }

  std::optional<PostDominatorTree> PDT;
  if (ClDEVerifiedWideCensus)
    PDT.emplace(F);

  for (auto &[Key, Members] : Groups) {
    bool Wanted = false;
    for (const size_t Idx : Members)
      Wanted |= !(AllInstr[Idx].Flags & InstructionInfo::kDEVerified) &&
                testable(AllInstr[Idx]);
    if (!Wanted && !ClDEVerifiedWideCensus)
      continue;

    // Per block: the last write and the last access of the location in it.
    DenseMap<unsigned, std::pair<int, int>> Last; // block -> (write, any)
    SmallPtrSet<const Loop *, 4> MemberLoops;
    // Where the pointer is defined, if in this function: a new address from
    // there on.
    int DefK = -1, DefPos = -1;
    if (const auto *Def = dyn_cast<Instruction>(Key.first))
      if (const auto OIt = Order.find(Def->getParent()); OIt != Order.end()) {
        DefK = OIt->second;
        DefPos = 0;
        for (const Instruction &I : *Def->getParent()) {
          if (&I == Def)
            break;
          ++DefPos;
        }
        for (const Loop *L = LI.getLoopFor(Def->getParent()); L;
             L = L->getParentLoop())
          MemberLoops.insert(L);
      }
    // The last event before position \p Before in block \p K that makes the
    // location unchecked: a release, or the pointer's definition.
    auto lastReset = [&](unsigned K, unsigned Before) {
      int Rel = -1;
      for (const unsigned R : Releases[K])
        if (R < Before)
          Rel = std::max<int>(Rel, R);
      if (int(K) == DefK && unsigned(DefPos) < Before)
        Rel = std::max(Rel, DefPos);
      return Rel;
    };
    for (const size_t Idx : Members) {
      const BasicBlock *BB = AllInstr[Idx].Inst->getParent();
      const auto OIt = Order.find(BB);
      if (OIt == Order.end())
        continue;
      auto &[LW, LA] = Last.try_emplace(OIt->second, -1, -1).first->second;
      LA = std::max<int>(LA, Pos[Idx]);
      if (isWriteRecord(AllInstr[Idx]))
        LW = std::max<int>(LW, Pos[Idx]);
      for (const Loop *L = LI.getLoopFor(BB); L; L = L->getParentLoop())
        MemberLoops.insert(L);
    }
    auto transfer = [&](unsigned K, double In, bool WriteOnly) {
      int Acc = -1;
      if (const auto It = Last.find(K); It != Last.end())
        Acc = WriteOnly ? It->second.first : It->second.second;
      const int Rel = lastReset(K, ~0u);
      if (Acc < 0 && Rel < 0)
        return In;
      return Acc > Rel ? 1.0 : 0.0;
    };
    // A back edge of a loop that holds neither the location, nor its
    // pointer's definition, nor a release.
    auto passesThrough = [&](unsigned K) {
      const Loop *L = LI.getLoopFor(Blocks[K]);
      return L && L->getHeader() == Blocks[K] && !LoopReleases.count(L) &&
             !MemberLoops.count(L);
    };

    SmallVector<double, 32> InW(N, 0.0), InA(N, 0.0), OutW(N, 0.0),
        OutA(N, 0.0);
    for (unsigned Round = 0; Round < 32; ++Round) {
      double Change = 0.0;
      for (unsigned K = 0; K < N; ++K) {
        double T = 0.0, SW = 0.0, SA = 0.0;
        const bool Through = passesThrough(K);
        for (const InEdge &E : Preds[K]) {
          if (E.Back && Through)
            continue;
          T += E.W;
          SW += E.W * OutW[E.From];
          SA += E.W * OutA[E.From];
        }
        const double NW = T > 0.0 ? SW / T : 0.0;
        const double NA = T > 0.0 ? SA / T : 0.0;
        Change = std::max({Change, std::abs(NW - InW[K]), std::abs(NA - InA[K])});
        InW[K] = NW;
        InA[K] = NA;
        OutW[K] = transfer(K, NW, true);
        OutA[K] = transfer(K, NA, false);
      }
      if (Change < 1e-3)
        break;
    }

    for (const size_t Idx : Members) {
      InstructionInfo &II = AllInstr[Idx];
      if (!testable(II))
        continue;
      const BasicBlock *BB = II.Inst->getParent();
      const auto OIt = Order.find(BB);
      if (OIt == Order.end())
        continue;
      const unsigned K = OIt->second;
      const bool WriteOnly = isWriteRecord(II);
      // The last event before the access in its own block, if any.
      int Acc = -1;
      for (const size_t Other : Members)
        if (Other != Idx && AllInstr[Other].Inst->getParent() == BB &&
            Pos[Other] < Pos[Idx] &&
            (!WriteOnly || isWriteRecord(AllInstr[Other])))
          Acc = std::max<int>(Acc, Pos[Other]);
      const int Rel = lastReset(K, Pos[Idx]);
      const double P = (Acc < 0 && Rel < 0) ? (WriteOnly ? InW[K] : InA[K])
                                             : (Acc > Rel ? 1.0 : 0.0);
      const bool Dom = II.Flags & InstructionInfo::kDEVerified;
      // How often the block runs per entry of the function, by the same static
      // estimate the hit probability uses.
      const double EntryFreq = double(BFI.getEntryFreq().getFrequency());
      const double RelFreq =
          EntryFreq > 0.0
              ? double(BFI.getBlockFreq(BB).getFrequency()) / EntryFreq
              : 0.0;

      if (ClDEVerifiedWideCensus) {
        StringRef Class = "NONE";
        const Value *Ptr = getLoadStorePointerOperand(II.Inst);
        const Loop *L = LI.getLoopFor(BB);
        if (Dom) {
          Class = "DOM";
        } else if (P > 0.0 &&
                   llvm::any_of(Members, [&](size_t A) {
                     return A != Idx &&
                            (!WriteOnly || isWriteRecord(AllInstr[A])) &&
                            PDT->dominates(II.Inst, AllInstr[A].Inst);
                   })) {
          Class = "RPD";
        } else if (P > 0.0 && L &&
                   !(isa<Instruction>(Ptr) &&
                     L->contains(cast<Instruction>(Ptr)))) {
          Class = "LC";
        } else if (P > 0.0) {
          Class = "PA";
        }
        StringRef Name = F.getName();
        unsigned Line = 0;
        if (const DILocation *Loc = II.Inst->getDebugLoc()) {
          Line = Loc->getLine();
          if (const DISubprogram *SP = Loc->getScope()->getSubprogram())
            Name = SP->getName();
        }
        errs() << "TSAN-WIDE " << Class << ' ' << format("%.3f", P) << ' '
               << Name << ' ' << Line << ' ' << format("%.3f", RelFreq) << ' '
               << LI.getLoopDepth(BB) << '\n';
      }

      if (ClDEVerifiedWide && !Dom && P >= ClDEVerifiedWideThreshold &&
          RelFreq >= ClDEVerifiedWideMinFreq &&
          (!ClDEVerifiedWideLoopsOnly || LI.getLoopDepth(BB) >= 1)) {
        II.Flags |= InstructionInfo::kDEVerified;
        II.VerifiedHoist = nullptr;
        ++NumDEVerifiedWide;
      }
    }
  }
}

void ThreadSanitizer::mergeAdjacentAccesses(
    SmallVectorImpl<InstructionInfo> &AllInstr, const TargetLibraryInfo &TLI) {
  if (AllInstr.size() < 2)
    return;
  const DataLayout &DL = AllInstr.front().Inst->getModule()->getDataLayout();

  DenseMap<const Instruction *, size_t> Index;
  for (size_t I = 0; I < AllInstr.size(); ++I)
    Index[AllInstr[I].Inst] = I;

  auto plain = [&](const InstructionInfo &II) {
    Instruction *I = II.Inst;
    if (II.Flags & InstructionInfo::kCompoundRW)
      return false;
    // The loop guard skips this access's own check in later iterations; that
    // argument is about its own bytes, not a widened call's.
    if (LoopGuardFlag.count(I))
      return false;
    if (const auto *L = dyn_cast<LoadInst>(I)) {
      if (L->isVolatile() || isVtableAccess(I))
        return false;
    } else if (const auto *S = dyn_cast<StoreInst>(I)) {
      if (S->isVolatile() || isVtableAccess(I))
        return false;
    } else {
      return false;
    }
    const Value *Ptr = getLoadStorePointerOperand(I);
    if (Ptr->isSwiftError())
      return false;
    const uint64_t Size = DL.getTypeStoreSize(getLoadStoreType(I));
    return Size == 1 || Size == 2 || Size == 4;
  };

  struct Piece {
    size_t Idx;
    int64_t Off;
    uint64_t Size;
    Align A;
  };
  auto pieceOf = [&](size_t Idx, const Value *&Base) -> std::optional<Piece> {
    Instruction *I = AllInstr[Idx].Inst;
    const Value *Ptr = getLoadStorePointerOperand(I);
    APInt Off(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
    Base = Ptr->stripAndAccumulateConstantOffsets(DL, Off,
                                                  /*AllowNonInbounds=*/true);
    if (Off.getSignificantBits() > 63)
      return std::nullopt;
    return Piece{Idx, Off.getSExtValue(),
                 DL.getTypeStoreSize(getLoadStoreType(I)),
                 getLoadStoreAlignment(I)};
  };

  SmallVector<bool, 16> Dropped(AllInstr.size(), false);
  SmallVector<bool, 16> Grouped(AllInstr.size(), false);
  unsigned MergedAway = 0;

  // Leaders are taken in program order, so a group starts at its earliest
  // access and the forward scan can reach the rest.
  SmallVector<size_t, 16> Order;
  for (BasicBlock &BB : *AllInstr.front().Inst->getFunction())
    for (Instruction &I : BB)
      if (const auto It = Index.find(&I); It != Index.end())
        Order.push_back(It->second);

  for (const size_t First : Order) {
    if (Grouped[First] || !plain(AllInstr[First]))
      continue;
    const Value *Base = nullptr;
    const std::optional<Piece> Lead = pieceOf(First, Base);
    if (!Lead)
      continue;
    const bool IsWrite = isa<StoreInst>(AllInstr[First].Inst);
    SmallVector<Piece, 4> Group{*Lead};
    int64_t Lo = Lead->Off, Hi = Lead->Off + int64_t(Lead->Size);

    // Scan forward in the block while control certainly reaches the next
    // instruction and nothing synchronizes.
    Instruction *FirstInst = AllInstr[First].Inst;
    for (Instruction *I = FirstInst->getNextNode(); I; I = I->getNextNode()) {
      if (const auto It = Index.find(I); It != Index.end()) {
        const size_t Idx = It->second;
        const Value *B = nullptr;
        std::optional<Piece> P;
        if (!Grouped[Idx] && plain(AllInstr[Idx]) &&
            isa<StoreInst>(I) == IsWrite && !DECoverUsed.count(I) &&
            (P = pieceOf(Idx, B)) && B == Base) {
          const int64_t NLo = std::min(Lo, P->Off);
          const int64_t NHi = std::max(Hi, P->Off + int64_t(P->Size));
          // Contiguous and disjoint: the new bytes extend the run at one end.
          const bool Adjacent = P->Off == Hi || P->Off + int64_t(P->Size) == Lo;
          if (Adjacent && NHi - NLo <= 8) {
            Group.push_back(*P);
            Lo = NLo;
            Hi = NHi;
          }
        }
      }
      if (classifySyncEffect(I, TLI, SFI) != SYNC_NONE ||
          !isGuaranteedToTransferExecutionToSuccessor(I))
        break;
    }
    if (Group.size() < 2)
      continue;

    // Trim the group to the longest prefix, in program order, whose run is a
    // power of two with a provably aligned start.
    while (Group.size() >= 2) {
      int64_t GLo = INT64_MAX, GHi = INT64_MIN;
      for (const Piece &P : Group) {
        GLo = std::min(GLo, P.Off);
        GHi = std::max(GHi, P.Off + int64_t(P.Size));
      }
      const uint64_t Size = GHi - GLo;
      Align Known(1);
      for (const Piece &P : Group)
        Known = std::max(Known, commonAlignment(P.A, uint64_t(P.Off - GLo)));
      if (isPowerOf2_64(Size) && Size <= 8 && Known >= Align(Size)) {
        Lo = GLo;
        Hi = GHi;
        break;
      }
      Group.pop_back();
    }
    if (Group.size() < 2)
      continue;

    InstructionInfo &LeadII = AllInstr[First];
    LeadII.MergedBase = const_cast<Value *>(Base);
    LeadII.MergedLo = Lo;
    LeadII.MergedSize = unsigned(Hi - Lo);
    for (const Piece &P : Group) {
      Grouped[P.Idx] = true;
      if (P.Idx != First) {
        Dropped[P.Idx] = true;
        ++MergedAway;
      }
    }
    ++NumDEWidened;
  }

  if (!MergedAway)
    return;
  NumDEMergedAway += MergedAway;
  SmallVector<InstructionInfo, 8> Kept;
  Kept.reserve(AllInstr.size() - MergedAway);
  for (size_t I = 0; I < AllInstr.size(); ++I)
    if (!Dropped[I])
      Kept.push_back(AllInstr[I]);
  AllInstr.swap(Kept);
}

/// A loop's accesses to one array, each at a fixed offset in a stream that
/// advances by a constant step, can be checked after the loop in one call:
/// every byte the loop touched, at the epoch it touched it. That holds when
///   - the loop is innermost, counted (its backedge-taken count is computable,
///     so the exit is reached), has a preheader, leaves only by branches, and
///     contains no call but intrinsics that touch no memory and nothing that
///     synchronizes -- one epoch, one clock, from the first iteration to the
///     exit edge;
///   - each access of the stream is plain (as for merging), survives
///     elimination, is not a cover some removed access relies on, and runs in
///     every iteration, including the one that leaves: its block dominates the
///     latch and every exiting block;
///   - the accesses of one kind that share a pointer base and a step, at
///     constant offsets, cover in one iteration a run of bytes with no gap at
///     least as long as the step, so that the iterations together sweep one
///     contiguous extent and nothing outside it.
/// On each exit edge the range runs from the stream's start to the last
/// iteration's address plus the run -- exactly the executed prefix, however
/// many iterations ran -- and __tsan_*_range_all checks and records every
/// granule of it. (__tsan_*_range stops at the first racing granule and would
/// lose the races on the others.) A race is reported at the exit edge, as one
/// range access.
bool ThreadSanitizer::rangeCheckLoops(SmallVectorImpl<InstructionInfo> &AllInstr,
                                      const TargetLibraryInfo &TLI,
                                      DominatorTree &DT, LoopInfo &LI,
                                      ScalarEvolution &SE) {
  if (AllInstr.empty())
    return false;
  const DataLayout &DL =
      AllInstr.front().Inst->getModule()->getDataLayout();

  auto plain = [&](const InstructionInfo &II) {
    Instruction *I = II.Inst;
    if (II.MergedSize || (II.Flags & InstructionInfo::kCompoundRW) ||
        DECoverUsed.count(I) || isVtableAccess(I))
      return false;
    if (const auto *L = dyn_cast<LoadInst>(I)) {
      if (L->isVolatile())
        return false;
    } else if (const auto *S = dyn_cast<StoreInst>(I)) {
      if (S->isVolatile())
        return false;
    } else {
      return false;
    }
    return !getLoadStorePointerOperand(I)->isSwiftError();
  };

  // Is L a loop whose body runs in one epoch and certainly ends?
  DenseMap<const Loop *, bool> Eligible;
  auto eligible = [&](Loop *L) {
    auto [It, Inserted] = Eligible.try_emplace(L, false);
    if (!Inserted)
      return It->second;
    // Some exit whose count scalar evolution can compute bounds the loop, so
    // the exit is reached; the exact count may depend on the data.
    if (!L->isInnermost() || !L->getLoopPreheader() || !L->getLoopLatch() ||
        isa<SCEVCouldNotCompute>(SE.getSymbolicMaxBackedgeTakenCount(L)))
      return false;
    SmallVector<BasicBlock *, 4> Exiting;
    L->getExitingBlocks(Exiting);
    for (BasicBlock *E : Exiting)
      if (!isa<BranchInst>(E->getTerminator()) &&
          !isa<SwitchInst>(E->getTerminator()))
        return false;
    for (BasicBlock *BB : L->blocks())
      for (Instruction &I : *BB) {
        if (const auto *CB = dyn_cast<CallBase>(&I)) {
          const auto *II = dyn_cast<IntrinsicInst>(CB);
          if (!II || isa<MemIntrinsic>(II) || !II->doesNotAccessMemory())
            return false;
        }
        if (classifySyncEffect(&I, TLI, SFI) != SYNC_NONE)
          return false;
      }
    Eligible[L] = true;
    return true;
  };

  struct Site {
    size_t Idx;
    int64_t Off;
    uint64_t Size;
  };
  struct Stream {
    Loop *L;
    const SCEV *Start; // the first site's start; offsets are relative to it
    int64_t Step;
    bool IsWrite;
    SmallVector<Site, 4> Sites;
  };
  SmallVector<Stream, 8> Streams;
  for (size_t Idx = 0; Idx < AllInstr.size(); ++Idx) {
    const InstructionInfo &II = AllInstr[Idx];
    Instruction *I = II.Inst;
    if (!plain(II))
      continue;
    Loop *L = LI.getLoopFor(I->getParent());
    if (!L || !eligible(L))
      continue;
    BasicBlock *BB = I->getParent();
    if (!DT.dominates(BB, L->getLoopLatch()))
      continue;
    SmallVector<BasicBlock *, 4> Exiting;
    L->getExitingBlocks(Exiting);
    if (!llvm::all_of(Exiting,
                      [&](BasicBlock *E) { return DT.dominates(BB, E); }))
      continue;
    Value *Ptr = const_cast<Value *>(getLoadStorePointerOperand(I));
    const auto *AR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(Ptr));
    if (!AR || AR->getLoop() != L || !AR->isAffine())
      continue;
    if (ClDELoopRangesRequireNuw && !AR->hasNoUnsignedWrap())
      continue;
    const auto *StepC = dyn_cast<SCEVConstant>(AR->getStepRecurrence(SE));
    if (!StepC || StepC->getAPInt().getSignificantBits() > 63 ||
        StepC->isZero())
      continue;
    assert(!LoopGuardFlag.count(I) &&
           "a loop-guarded address is the same in every iteration");
    const int64_t Step = StepC->getAPInt().getSExtValue();
    const bool IsWrite = isa<StoreInst>(I);
    const uint64_t Size = DL.getTypeStoreSize(getLoadStoreType(I));
    // Join the stream of this loop, step and kind whose start lies a constant
    // distance away; the starts themselves may be anything invariant.
    bool Joined = false;
    for (Stream &X : Streams) {
      if (X.L != L || X.Step != Step || X.IsWrite != IsWrite)
        continue;
      const auto *D =
          dyn_cast<SCEVConstant>(SE.getMinusSCEV(AR->getStart(), X.Start));
      if (!D || D->getAPInt().getSignificantBits() > 63)
        continue;
      X.Sites.push_back({Idx, D->getAPInt().getSExtValue(), Size});
      Joined = true;
      break;
    }
    if (!Joined)
      Streams.push_back({L, AR->getStart(), Step, IsWrite, {{Idx, 0, Size}}});
  }

  // Keep the streams whose bytes in one iteration are a gap-free run at
  // least one step long.
  struct Planned {
    Stream *S;
    size_t LoIdx;    // the site at the lowest offset
    uint64_t RunLen; // bytes covered by one iteration
    Value *Start = nullptr;
  };
  SmallVector<Planned, 8> Plans;
  for (Stream &St : Streams) {
    int64_t Lo = INT64_MAX, Hi = INT64_MIN;
    size_t LoIdx = St.Sites.front().Idx;
    for (const Site &X : St.Sites) {
      if (X.Off < Lo) {
        Lo = X.Off;
        LoIdx = X.Idx;
      }
      Hi = std::max<int64_t>(Hi, X.Off + int64_t(X.Size));
    }
    if (Hi - Lo > 4096)
      continue;
    SmallVector<bool, 64> Covered(Hi - Lo, false);
    for (const Site &X : St.Sites)
      for (uint64_t B = 0; B < X.Size; ++B)
        Covered[X.Off - Lo + B] = true;
    if (!llvm::all_of(Covered, [](bool B) { return B; }))
      continue;
    const uint64_t Run = Hi - Lo;
    if (Run < uint64_t(std::abs(St.Step)))
      continue;
    Plans.push_back({&St, LoIdx, Run});
  }
  if (Plans.empty())
    return false;

  // Materialize every start in its preheader before touching the CFG, while
  // scalar evolution's view of the loops is still current.
  for (Planned &P : Plans) {
    Instruction *I = AllInstr[P.LoIdx].Inst;
    const auto *AR = cast<SCEVAddRecExpr>(
        SE.getSCEV(const_cast<Value *>(getLoadStorePointerOperand(I))));
    SCEVExpander Exp(SE, DL, "tsan.range");
    P.Start = Exp.expandCodeFor(AR->getStart(), getLoadStorePointerOperand(I)
                                                    ->getType(),
                                P.S->L->getLoopPreheader()->getTerminator());
  }

  // Give each loop dedicated exits -- exit blocks entered from the loop
  // alone -- and check at the top of each, whichever edge led there. (Splitting
  // edges one at a time does not work: splitting one loop exit edge may
  // reroute the loop's other edges into the same exit, and a switch may hold
  // two edges to one block.) Every stream access dominates every exiting
  // block, hence each exit block, so its last address is available there.
  SmallPtrSet<Loop *, 4> Dedicated;
  SmallVector<bool, 16> Drop(AllInstr.size(), false);
  for (Planned &P : Plans) {
    Loop *L = P.S->L;
    if (Dedicated.insert(L).second)
      formDedicatedExitBlocks(L, &DT, &LI, /*MSSAU=*/nullptr,
                              /*PreserveLCSSA=*/false);
    SmallVector<BasicBlock *, 4> ExitBlocks;
    L->getUniqueExitBlocks(ExitBlocks);
    // An exit that could not be made dedicated keeps the stream's own checks.
    if (!llvm::all_of(ExitBlocks, [&](BasicBlock *X) {
          return llvm::all_of(predecessors(X), [&](BasicBlock *Pred) {
            return L->contains(Pred);
          });
        }))
      continue;
    Instruction *LoInst = AllInstr[P.LoIdx].Inst;
    Value *Last = const_cast<Value *>(getLoadStorePointerOperand(LoInst));
    for (BasicBlock *X : ExitBlocks) {
      InstrumentationIRBuilder IRB(&*X->getFirstInsertionPt());
      Value *Lo, *Hi;
      if (P.S->Step > 0) {
        Lo = P.Start;
        Hi = IRB.CreateConstGEP1_64(IRB.getInt8Ty(), Last, P.RunLen);
      } else {
        Lo = Last;
        Hi = IRB.CreateConstGEP1_64(IRB.getInt8Ty(), P.Start, P.RunLen);
      }
      Value *Len = IRB.CreateSub(IRB.CreatePtrToInt(Hi, IntptrTy),
                                 IRB.CreatePtrToInt(Lo, IntptrTy));
      IRB.CreateCall(P.S->IsWrite ? TsanWriteRangeAll : TsanReadRangeAll,
                     {Lo, Len});
    }
    for (const Site &X : P.S->Sites)
      Drop[X.Idx] = true;
    NumDELoopRangeSites += P.S->Sites.size();
    ++NumDELoopRangeGroups;
  }

  SmallVector<InstructionInfo, 8> Kept;
  for (size_t I = 0; I < AllInstr.size(); ++I)
    if (!Drop[I])
      Kept.push_back(AllInstr[I]);
  const bool Emitted = Kept.size() != AllInstr.size();
  AllInstr.swap(Kept);
  return Emitted;
}

static bool isTsanAtomic(const Instruction *I) {
  // TODO: Ask TTI whether synchronization scope is between threads.
  auto SSID = getAtomicSyncScopeID(I);
  if (!SSID)
    return false;
  if (isa<LoadInst>(I) || isa<StoreInst>(I))
    return *SSID != SyncScope::SingleThread;
  return true;
}

/// A relaxed (monotonic or unordered) atomic that the pass lowers to a
/// __tsan_atomic* entry with order mo_relaxed, as instrumentAtomic does. An
/// atomic it does not lower -- a size without an entry, a read-modify-write
/// operation without one -- is left to the backend, which may turn it into a
/// libatomic call that takes a lock the runtime sees.
static bool isRelaxedAtomicTheRuntimeSees(const Instruction *I) {
  const DataLayout &DL = I->getModule()->getDataLayout();
  auto Relaxed = [](AtomicOrdering O) {
    return O == AtomicOrdering::Monotonic || O == AtomicOrdering::Unordered;
  };
  // The sizes getMemoryAccessFuncIndex accepts.
  auto Lowered = [&DL](Type *Ty) {
    if (!Ty->isSized() || Ty->isScalableTy())
      return false;
    const uint64_t Bits = DL.getTypeStoreSizeInBits(Ty);
    return Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64 || Bits == 128;
  };
  if (const auto *LI = dyn_cast<LoadInst>(I))
    return Relaxed(LI->getOrdering()) && Lowered(LI->getType());
  if (const auto *SI = dyn_cast<StoreInst>(I))
    return Relaxed(SI->getOrdering()) &&
           Lowered(SI->getValueOperand()->getType());
  if (const auto *RMW = dyn_cast<AtomicRMWInst>(I)) {
    switch (RMW->getOperation()) {
    case AtomicRMWInst::Xchg:
    case AtomicRMWInst::Add:
    case AtomicRMWInst::Sub:
    case AtomicRMWInst::And:
    case AtomicRMWInst::Or:
    case AtomicRMWInst::Xor:
    case AtomicRMWInst::Nand:
      break;
    default:
      return false;
    }
    return Relaxed(RMW->getOrdering()) &&
           Lowered(RMW->getValOperand()->getType());
  }
  if (const auto *CX = dyn_cast<AtomicCmpXchgInst>(I))
    return Relaxed(CX->getSuccessOrdering()) &&
           Relaxed(CX->getFailureOrdering()) &&
           Lowered(CX->getCompareOperand()->getType());
  return false;
}

unsigned ThreadSanitizer::classifySyncEffect(const Instruction *Inst,
                                             const TargetLibraryInfo &TLI,
                                             const SyncFreeInfo *SFI) {
  if (!Inst)
    return SYNC_NONE;

  // The runtime does nothing for a fence: __tsan_atomic_thread_fence is a
  // hardware fence and nothing else (AtomicFence, "not implemented"), and
  // __tsan_atomic_signal_fence is empty. So no clock moves across one. Its
  // call does run pending signal handlers; a handler that synchronizes is
  // outside the model (shape 41), as it is for every intercepted call.
  if (ClDEFenceNoSync && isa<FenceInst>(Inst))
    return SYNC_NONE;

  // A relaxed atomic moves no clock either. The runtime's mo_relaxed paths
  // -- AtomicLoad without an acquire order, AtomicStore without a release
  // order, AtomicRMW, and AtomicCAS when both the success and the failure
  // order are relaxed -- record the access in shadow, as a plain access is
  // recorded, and perform the operation; nothing else. This rests on the
  // runtime's default force_seq_cst_atomics=0, which the pass cannot see. The
  // entry runs pending signal handlers, as every intercepted call does: the
  // delivery's acquire and a handler that synchronizes or does not return are
  // outside the model (shape 41), which is what lets post-dominance cross it.
  if (ClDERelaxedAtomicNoSync && isTsanAtomic(Inst) &&
      isRelaxedAtomicTheRuntimeSees(Inst))
    return SYNC_NONE;

  // An inter-thread atomic or fence can establish happens-before in either
  // direction, so it blocks elimination both ways.
  if (isTsanAtomic(Inst))
    return SYNC_UNKNOWN;

  const auto *CB = dyn_cast<CallBase>(Inst);
  if (!CB)
    return SYNC_NONE;

  const Function *Callee = CB->getCalledFunction();

  // Inline assembly the compiler may delete, duplicate or move -- no side
  // effects, no memory -- cannot call into the program or the runtime, so
  // nothing TSan observes synchronizes inside it: the runtime only sees
  // synchronization through intercepted calls and instrumented atomics.
  // Whether it returns is not claimed. (FFmpeg's bswap in put_bits was
  // blocking every loop that writes a bitstream.)
  if (ClDEPureAsmNoSync && CB->isInlineAsm() && isa<CallInst>(CB) &&
      !cast<InlineAsm>(CB->getCalledOperand())->hasSideEffects() &&
      CB->doesNotAccessMemory())
    return SYNC_MAY_NOT_RETURN;

  // An indirect call could do anything, including not returning.
  if (!Callee)
    return SYNC_UNKNOWN | SYNC_MAY_NOT_RETURN;

  // Neither can a definition the linker or loader may replace (weak,
  // linkonce without ODR, common): the body here need not be what runs, so
  // neither its name nor its body says anything (shape 40).
  if (!Callee->isDeclaration() && Callee->isInterposable())
    return SYNC_UNKNOWN | SYNC_MAY_NOT_RETURN;

  // Locks are the common case on a path between two accesses, and they are
  // directional -- see SyncEffect. Recognising them, rather than treating any
  // lock as opaque, is what lets dominance cross an acquire and post-dominance
  // cross a release. They are also modelled as returning: a lock that blocks
  // forever is a deadlock, not something the instrumentation reasons about.
  //
  // Only for a declaration. The name table holds plain names -- lock,
  // unlock, acquire_lock, release_lock, spinlock_lock -- that a program may
  // define for itself, and a body says what it does: a lock() built on a
  // condition variable releases its internal mutex, and taking it for a pure
  // acquire let dominance cross that release and drop a check on an access
  // that races with the thread which took the mutex (shape 37). A defined
  // callee is classified by its body below.
  if (Callee->isDeclaration()) {
    if (TargetLibraryInfo::isLockAcquireFunction(*Callee))
      return SYNC_ACQUIRE;
    if (TargetLibraryInfo::isLockReleaseFunction(*Callee))
      return SYNC_RELEASE;
  }

  // Whether a call synchronizes and whether it returns are separate
  // questions. Post-dominance relies on the covering access actually being
  // reached, so a call that may block or spin forever blocks it: a call is
  // known to return if it or its callee is willreturn, or the callee is
  // defined here and free of loops. Library functions and intrinsics get no
  // exemption -- read(2) blocks, and so can any function we have no body
  // for; the attribute inference passes mark the ones that provably return.
  //
  // What the optimizer inferred for a callee -- nosync, memory(none),
  // willreturn -- rests on the bodies it saw below it, and it infers across a
  // call-graph cycle with a member the linker may replace (a weak h and the g
  // that calls it both came out nosync). If such a body is reachable from the
  // callee, the premise may be replaced too, so the attributes are not
  // trusted and the callee is judged by its summary (shape 44).
  const bool AttrsTrusted = !(SFI && SFI->mayReachReplaceableBody(Callee));
  const bool MayNotReturn =
      !(AttrsTrusted && CB->hasFnAttr(Attribute::WillReturn)) &&
      !(SFI && SFI->isLoopFree(Callee));
  const unsigned Termination = MayNotReturn ? SYNC_MAY_NOT_RETURN : SYNC_NONE;

  // Library and intrinsic calls we recognise: their synchronization behaviour
  // is tabulated -- for a declaration. A program may define a function under a
  // library name (its own strlen, which takes a lock), and then the body, not
  // the table, says what it does: the table let dominance cross such a strlen
  // that released a mutex (shape 40).
  LibFunc Func;
  if (Callee->isDeclaration() && TLI.getLibFunc(*Callee, Func))
    return Termination | (TLI.isSyncFree(Func) ? SYNC_NONE : SYNC_UNKNOWN);
  // A declaration TLI does not know but the library-facts table does
  // (TsanLibFacts.def): its NoSync rests on the library's documented semantics
  // and on what TSan's interceptor for it records, and the table vouches only
  // for a declaration whose name and prototype match its row.
  if (Callee->isDeclaration() && tsanlib::has(*Callee, tsanlib::NoSync))
    return Termination;

  if (Callee->isIntrinsic())
    return Termination | (Intrinsic::isIntrinsicSyncFree(*Callee)
                              ? SYNC_NONE
                              : SYNC_UNKNOWN);

  // What is left is a call into code of this program; a callee that may
  // synchronize is already blocking both directions.

  if (AttrsTrusted && (Callee->hasFnAttribute(Attribute::NoSync) ||
                       Callee->hasFnAttribute(Attribute::ReadNone)))
    return Termination;

  // Interprocedural sync-freedom. This is where we go beyond what the NoSync
  // attribute alone can prove, and it accounts for a large share of the
  // elimination on real code. SFI answers false for anything it has no body
  // for, so an opaque external call still lands on SYNC_UNKNOWN below.
  if (SFI && SFI->isSyncFree(Callee))
    return Termination;

  // Only acquires or only releases: a callee that locks and returns holding
  // the lock is an acquire, as the lock call made here would be.
  if (ClSFIDirectional && SFI)
    return Termination | SFI->getSyncEffect(Callee);

  return Termination | SYNC_UNKNOWN;
}

bool ThreadSanitizer::isInstrDangerous(const Instruction *Inst,
                                       const TargetLibraryInfo &TLI,
                                       const SyncFreeInfo *SFI) {
  return (classifySyncEffect(Inst, TLI, SFI) &
          (SYNC_ACQUIRE | SYNC_RELEASE | SYNC_UNKNOWN)) != SYNC_NONE;
}

/// Union of the synchronization effects over every execution path that can
/// carry the program from FirstInst to SecondInst, plus -- when the access we
/// intend to remove sits on a cycle -- the path from that access back to
/// itself.
///
/// Accumulating rather than stopping at the first synchronizing instruction is
/// what makes the lock refinement usable: a path holding only acquires is
/// still eliminable under dominance, and previously the scan gave up before it
/// could establish that.
unsigned ThreadSanitizer::scanPaths(Instruction *FirstInst,
                                    Instruction *SecondInst,
                                    Instruction *RemovedInst,
                                    const TargetLibraryInfo &TLI,
                                    const LoopInfo *LI, ScalarEvolution *SE,
                                    bool NeedTermination) {
  unsigned Effect = SYNC_NONE;
  DenseMap<const Loop *, bool> LoopTerminates;

  // A loop on the path only matters when the covering access comes later: if
  // the loop may spin forever, that access is never reached. Rather than
  // vetoing every loop, ask scalar evolution for a trip count -- a loop with a
  // computable backedge-taken count terminates.
  auto noteTermination = [&](const BasicBlock *BB) {
    if (!NeedTermination || ClPostDomAggressive || !LI)
      return;
    // LoopInfo describes natural loops only; a cycle with more than one entry
    // is invisible to it, and nothing here can tell whether it ends. A block
    // on such a cycle, or on a loop nested in one, may keep the cover from
    // ever running. Natural loops are judged by their trip count below.
    if (functionIsIrreducible(*BB->getParent(), *LI) &&
        inIrreducibleCycle(BB)) {
      Effect |= SYNC_MAY_NOT_RETURN;
      return;
    }
    const Loop *L = LI->getLoopFor(BB);
    if (!L)
      return;
    const auto [It, Inserted] = LoopTerminates.try_emplace(L, false);
    if (Inserted)
      It->second =
          SE && !isa<SCEVCouldNotCompute>(SE->getBackedgeTakenCount(L));
    if (!It->second)
      Effect |= SYNC_MAY_NOT_RETURN;
  };

  auto scanRange = [&](BasicBlock::iterator B, BasicBlock::iterator E) {
    for (auto It = B; It != E; ++It)
      Effect |= classifySyncEffect(&*It, TLI, SFI);
  };

  auto scanWholeBlock = [&](const BasicBlock *BB) {
    noteTermination(BB);
    for (const Instruction &I : *BB)
      Effect |= classifySyncEffect(&I, TLI, SFI);
  };

  // Walk forward from Seeds, staying inside Bound and never re-entering Stop,
  // scanning each block in full.
  auto scanCone = [&](const BasicBlock *From, const BasicBlock *Stop,
                      const SmallPtrSetImpl<const BasicBlock *> *Bound) {
    SmallPtrSet<const BasicBlock *, 32> Visited;
    SmallVector<const BasicBlock *, 16> Worklist;
    auto enqueue = [&](const BasicBlock *BB) {
      if (BB != Stop && (!Bound || Bound->count(BB)) && Visited.insert(BB).second)
        Worklist.push_back(BB);
    };
    for (const BasicBlock *Succ : successors(From))
      enqueue(Succ);
    while (!Worklist.empty()) {
      const BasicBlock *BB = Worklist.pop_back_val();
      scanWholeBlock(BB);
      for (const BasicBlock *Succ : successors(BB))
        enqueue(Succ);
    }
  };

  BasicBlock *FirstBB = FirstInst->getParent();
  BasicBlock *SecondBB = SecondInst->getParent();

  if (FirstBB == SecondBB) {
    noteTermination(FirstBB);
    scanRange(std::next(FirstInst->getIterator()), SecondInst->getIterator());
  } else {
    noteTermination(FirstBB);
    noteTermination(SecondBB);
    // The suffix of the first block and the prefix of the second execute on
    // every path between the two accesses.
    scanRange(std::next(FirstInst->getIterator()), FirstBB->end());
    scanRange(SecondBB->begin(), SecondInst->getIterator());

    // Everything in between. Bounding the walk by the blocks that can actually
    // reach SecondBB keeps a diverging branch -- one that never reaches the
    // second access at all -- from vetoing the elimination.
    //
    // With -tsan-de-cycle-cut, under dominance, only the blocks that reach the
    // access without passing the cover's block: a path that enters that block
    // runs the cover again, and the access relies on the most recent run. (A
    // loop that releases in its latch and covers in its header was otherwise
    // still scanned through the latch.) As for the cycles below, a function
    // with a second return keeps the full walk.
    if (ClDECycleCut && RemovedInst == SecondInst &&
        !functionCallsReturnsTwice(*FirstBB->getParent())) {
      SmallPtrSet<const BasicBlock *, 32> ReachesAvoidingCover;
      SmallVector<const BasicBlock *, 16> Worklist;
      auto enqueue = [&](const BasicBlock *BB) {
        if (BB != FirstBB && BB != SecondBB &&
            ReachesAvoidingCover.insert(BB).second)
          Worklist.push_back(BB);
      };
      for (const BasicBlock *Pred : predecessors(SecondBB))
        enqueue(Pred);
      while (!Worklist.empty())
        for (const BasicBlock *Pred : predecessors(Worklist.pop_back_val()))
          enqueue(Pred);
      scanCone(FirstBB, SecondBB, &ReachesAvoidingCover);
    } else {
      scanCone(FirstBB, SecondBB, getReverseReachable(SecondBB));
    }
  }

  // Consecutive dynamic executions of the access we are about to remove. When
  // that access is on a cycle and its cover sits outside, the cover may run
  // once while the removed access runs many times; iterations after the first
  // are only covered if the path from the access back to itself is clear too.
  // Without this, a mutex released in a loop latch went unnoticed.
  BasicBlock *RemovedBB = RemovedInst->getParent();
  const SmallPtrSetImpl<const BasicBlock *> *ReachesRemoved =
      getReverseReachable(RemovedBB);
  const bool OnCycle = llvm::any_of(successors(RemovedBB),
                                    [&](const BasicBlock *Succ) {
                                      return ReachesRemoved->count(Succ);
                                    });
  if (!OnCycle)
    return Effect;

  // Only the cycles that avoid the cover's block matter. A cycle that enters
  // that block runs the cover again, and the access's next execution then
  // relies on that run: dominance on the most recent cover before it,
  // post-dominance on the first one after it -- and the path between those
  // two is what the scan above has already covered. A block is entered at its
  // top, so entering it runs the cover; the one exception, a second return
  // from a returns_twice call, is why such functions keep the full scan. With
  // the cover in the access's own block, every cycle passes it.
  if (ClDECycleCut && !functionCallsReturnsTwice(*RemovedBB->getParent())) {
    const BasicBlock *CoverBB =
        (FirstInst == RemovedInst ? SecondInst : FirstInst)->getParent();
    if (CoverBB == RemovedBB)
      return Effect;
    // Blocks that reach the access's block without passing the cover's.
    SmallPtrSet<const BasicBlock *, 32> AvoidsCover;
    SmallVector<const BasicBlock *, 16> Worklist;
    auto enqueue = [&](const BasicBlock *BB) {
      if (BB != CoverBB && BB != RemovedBB && AvoidsCover.insert(BB).second)
        Worklist.push_back(BB);
    };
    for (const BasicBlock *Pred : predecessors(RemovedBB))
      enqueue(Pred);
    while (!Worklist.empty())
      for (const BasicBlock *Pred : predecessors(Worklist.pop_back_val()))
        enqueue(Pred);
    const bool CycleAvoidsCover = llvm::any_of(
        successors(RemovedBB), [&](const BasicBlock *Succ) {
          return Succ == RemovedBB || AvoidsCover.count(Succ);
        });
    if (!CycleAvoidsCover)
      return Effect;
    noteTermination(RemovedBB);
    for (const Instruction &I : *RemovedBB)
      if (&I != RemovedInst)
        Effect |= classifySyncEffect(&I, TLI, SFI);
    scanCone(RemovedBB, RemovedBB, &AvoidsCover);
    return Effect;
  }

  noteTermination(RemovedBB);
  for (const Instruction &I : *RemovedBB)
    if (&I != RemovedInst)
      Effect |= classifySyncEffect(&I, TLI, SFI);
  scanCone(RemovedBB, RemovedBB, ReachesRemoved);

  return Effect;
}

/// -tsan-de-verified. A verified test computes the access's shadow address and
/// access bits from its pointer alone. When the access runs in a loop its
/// cover runs before -- the peeled first iteration covering the rest -- they
/// can be computed once, in front of the outermost such loop in which the
/// pointer is already defined, instead of in every iteration. They are the
/// values the access would compute itself: the pointer's definition dominates
/// that point, which dominates the access, so the pointer is not redefined
/// between the two. (Were it, the definition would reach the access on a path
/// avoiding the point.) Nothing here rests on the cover: it only says where
/// the saving is. Returns the preheader's terminator, or null.
static Instruction *verifiedHoistPoint(const Instruction *Access,
                                       const Instruction *Cover,
                                       const DominatorTree &DT,
                                       const LoopInfo &LI) {
  const auto *Ptr = dyn_cast<Instruction>(getLoadStorePointerOperand(Access));
  Instruction *At = nullptr;
  for (const Loop *L = LI.getLoopFor(Access->getParent());
       L && !L->contains(Cover); L = L->getParentLoop()) {
    BasicBlock *Preheader = L->getLoopPreheader();
    if (!Preheader || (Ptr && !DT.dominates(Ptr, Preheader->getTerminator())))
      break;
    At = Preheader->getTerminator();
  }
  return At;
}

template <bool IsPostDom>
void ThreadSanitizer::eliminateInstrByPrePostDominance(
    SmallVectorImpl<InstructionInfo> &AllInstr,
    const DominatorTreeBase<BasicBlock, IsPostDom> *DTBase, AAResults *AA,
    const TargetLibraryInfo &TLI, const LoopInfo *LI, ScalarEvolution *SE,
    const DominatorTree *DT) {
  LLVM_DEBUG(dbgs() << "\n=== Starting " << (IsPostDom ? "post-" : "")
                    << "dominance-based analysis ===\n");
  assert(DTBase && "(Post)DominationTree must be provided");
  assert((!IsPostDom || DT) && "post-dominance also needs the dominator tree");
  if (AllInstr.empty())
    return;
  // -tsan-de-verified keeps a covered access's check as the runtime's own
  // hit test, which is stock's check up to its first branch. A cover that
  // runs later cannot be verified at the covered access, which runs first.
  if (IsPostDom && ClDEVerified)
    return;

  const DenseMap<Instruction *, size_t> InstToIndexInAll =
      createInstrIndexMap(AllInstr);

  SmallVector<bool, 16> ToRemove(AllInstr.size(), false);

  // Coverage composes: if A covers B and B covers C, then A covers C, because
  // every path from A to C runs through B and both halves are clear. So an
  // access that has itself been eliminated may still stand in for a later one,
  // and we no longer lose eliminations to the order in which candidates happen
  // to be visited. Tracking the surviving root of each chain is what keeps two
  // accesses from covering each other into oblivion.
  SmallVector<size_t, 16> CoverRoot(AllInstr.size());
  for (size_t i = 0; i < AllInstr.size(); ++i)
    CoverRoot[i] = i;
  auto findRoot = [&CoverRoot](size_t I) {
    while (CoverRoot[I] != I) {
      CoverRoot[I] = CoverRoot[CoverRoot[I]];
      I = CoverRoot[I];
    }
    return I;
  };

  auto isVolatileAccess = [](const Instruction *I) {
    if (const auto *L = dyn_cast<LoadInst>(I))
      return L->isVolatile();
    if (const auto *S = dyn_cast<StoreInst>(I))
      return S->isVolatile();
    return false;
  };

  // Look for an instrumented access that (post-)dominates AllInstr[I] and
  // covers it. Returns the index of that access, if there is one.
  auto findCover = [&](size_t I) -> std::optional<size_t> {
    const InstructionInfo &CurrII = AllInstr[I];
    Instruction *CurrInst = CurrII.Inst;
    const BasicBlock *CurrBB = CurrInst->getParent();

    DomTreeNode *CurrDTNode = DTBase->getNode(const_cast<BasicBlock *>(CurrBB));
    if (!CurrDTNode)
      return std::nullopt;

    for (DomTreeNode *Node = CurrDTNode; Node && Node->getBlock();
         Node = Node->getIDom()) {
      BasicBlock *DomBB = Node->getBlock();

      // Within the access's own block, only instructions on the correct side
      // of it are candidates.
      auto StartIt = DomBB->begin();
      auto EndIt = DomBB->end();
      if (CurrBB == DomBB) {
        if (IsPostDom)
          StartIt = CurrInst->getIterator();
        else
          EndIt = CurrInst->getIterator();
      }

      for (auto InstIt = StartIt; InstIt != EndIt; ++InstIt) {
        Instruction *DomInst = &*InstIt;
        if (DomInst == CurrInst)
          continue;

        const auto It = InstToIndexInAll.find(DomInst);
        if (It == InstToIndexInAll.end())
          continue; // not an instrumented access
        const size_t DomIndex = It->second;
        if (findRoot(DomIndex) == I)
          continue; // would make the access cover itself

        const InstructionInfo &DomII = AllInstr[DomIndex];

        // With -tsan-distinguish-volatile the two emit different runtime
        // calls, so one cannot stand in for the other.
        if (ClDistinguishVolatile &&
            (isVolatileAccess(DomInst) || isVolatileAccess(CurrInst)))
          continue;

        // __tsan_vptr_update checks only when the stored value differs from
        // what memory already holds, so a vtable-pointer store may check
        // nothing at all and cannot stand in for another access.
        if (isa<StoreInst>(DomInst) && isVtableAccess(DomInst))
          continue;

        // Condition (2): same location, and the cover is at least as wide.
        if (!locationCovers(DomInst, CurrInst, AA))
          continue;

        // Condition (3): a write covers a later read or write; a read covers
        // only a read, since a write may race with a remote read that the
        // covering read would not flag.
        if (!DomII.isWriteOperation() && CurrII.isWriteOperation())
          continue;

        // Condition (4): no synchronization on any path between them.
        Instruction *FirstInst = IsPostDom ? CurrInst : DomInst;
        Instruction *SecondInst = IsPostDom ? DomInst : CurrInst;
        const unsigned Effect =
            scanPaths(FirstInst, SecondInst, CurrInst, TLI, LI, SE,
                      /*NeedTermination=*/IsPostDom);
        if (Effect & (IsPostDom ? SYNC_BLOCKS_POSTDOM : SYNC_BLOCKS_DOM))
          continue;
        // If the cover was itself removed, the access that will actually
        // stay is the root of its chain. Location, width, kind and the
        // (post-)dominance relation compose transitively; the path
        // condition is re-checked against the root so that nothing rests
        // on the composition of two clean segments alone.
        if (const size_t Root = findRoot(DomIndex); Root != DomIndex) {
          Instruction *RootInst = AllInstr[Root].Inst;
          const unsigned RootEffect = scanPaths(
              IsPostDom ? CurrInst : RootInst, IsPostDom ? RootInst : CurrInst,
              CurrInst, TLI, LI, SE, /*NeedTermination=*/IsPostDom);
          if (RootEffect & (IsPostDom ? SYNC_BLOCKS_POSTDOM : SYNC_BLOCKS_DOM))
            continue;
        }

        // Condition (5), post-dominance only: condition (2) compares the two
        // pointers as if evaluated together, but the cover runs later, and a
        // loop between them can give the same SSA pointer a new value. (Under
        // dominance this cannot happen: redefining a value between the cover
        // and the removed access would mean reaching the latter around the
        // former.) Covers composed through a removed access need nothing more:
        // each link was checked when it was made.
        if (IsPostDom && !sameInstanceAtCover(CurrInst, DomInst, *DT))
          continue;

        LLVM_DEBUG(dbgs() << "TSAN: Omitting instrumentation for " << *CurrInst
                          << " (covered by " << *DomInst << ")\n");
        return DomIndex;
      }
    }
    return std::nullopt;
  };

  unsigned RemovedCount = 0;
  for (size_t i = 0; i < AllInstr.size(); ++i) {
    if (ToRemove[i])
      continue;
    if (const std::optional<size_t> Cover = findCover(i)) {
      ToRemove[i] = true;
      CoverRoot[i] = findRoot(*Cover);
      DECoverUsed.insert(AllInstr[CoverRoot[i]].Inst);
      ++RemovedCount;
    }
  }

  if (RemovedCount == 0)
    return;

  // Verified, not removed: the check stays, as the inline hit test. It hits
  // when the cover's record is still in the shadow, which is when stock's
  // check at the same point returns without storing or tracing anything; on
  // any miss it calls the runtime as stock does.
  if (!IsPostDom && ClDEVerified) {
    for (size_t k = 0; k < AllInstr.size(); ++k)
      if (ToRemove[k]) {
        AllInstr[k].Flags |= InstructionInfo::kDEVerified;
        // Not across a second return: SSA values say nothing about what a
        // longjmp brings back, and the loop guard stays out for the same
        // reason.
        if (LI && DT &&
            !functionCallsReturnsTwice(*AllInstr[k].Inst->getFunction()))
          AllInstr[k].VerifiedHoist = verifiedHoistPoint(
              AllInstr[k].Inst, AllInstr[findRoot(k)].Inst, *DT, *LI);
      }
    return;
  }

  SmallVector<InstructionInfo, 8> NewAllInstr;
  NewAllInstr.reserve(AllInstr.size() - RemovedCount);
  for (size_t k = 0; k < AllInstr.size(); ++k)
    if (!ToRemove[k])
      NewAllInstr.push_back(AllInstr[k]);
  AllInstr.swap(NewAllInstr);

  if (IsPostDom)
    NumOmittedByPostDominance += RemovedCount;
  else
    NumOmittedByDominance += RemovedCount;

  LLVM_DEBUG(dbgs() << "=== " << (IsPostDom ? "Post-dominance" : "Dominance")
                    << " removed " << RemovedCount << " accesses ===\n");
}

void ThreadSanitizer::InsertRuntimeIgnores(Function &F) {
  InstrumentationIRBuilder IRB(F.getEntryBlock().getFirstNonPHI());
  IRB.CreateCall(TsanIgnoreBegin);
  EscapeEnumerator EE(F, "tsan_ignore_cleanup", ClHandleCxxExceptions);
  while (IRBuilder<> *AtExit = EE.Next()) {
    InstrumentationIRBuilder::ensureDebugInfo(*AtExit, F);
    AtExit->CreateCall(TsanIgnoreEnd);
  }
}

/// -tsan-inline-func-exit-unified: route every return of F through one new
/// block, the returned value through a phi, so that the exit is emitted once
/// rather than at each return. Between an old return and the new block there
/// is only a branch (and the phi): no access and no call, so the trace and the
/// shadow stack at each exit stay what they were. A return right after a
/// musttail call must stay where it is; a function with one is left alone.
static void unifyReturns(Function &F) {
  SmallVector<ReturnInst *, 8> Rets;
  for (BasicBlock &BB : F)
    if (auto *RI = dyn_cast<ReturnInst>(BB.getTerminator())) {
      if (BB.getTerminatingMustTailCall())
        return;
      Rets.push_back(RI);
    }
  if (Rets.size() < 2)
    return;
  LLVMContext &C = F.getContext();
  BasicBlock *Unified = BasicBlock::Create(C, "tsan.unified.ret", &F);
  PHINode *PN = nullptr;
  if (!F.getReturnType()->isVoidTy())
    PN = PHINode::Create(F.getReturnType(), Rets.size(), "tsan.ret.value",
                         Unified);
  ReturnInst *NewRet = ReturnInst::Create(C, PN, Unified);
  if (DISubprogram *SP = F.getSubprogram())
    NewRet->setDebugLoc(DILocation::get(C, 0, 0, SP));
  for (ReturnInst *RI : Rets) {
    BasicBlock *BB = RI->getParent();
    Value *V = RI->getReturnValue();
    DebugLoc DL = RI->getDebugLoc();
    RI->eraseFromParent();
    BranchInst::Create(Unified, BB)->setDebugLoc(DL);
    if (PN)
      PN->addIncoming(V, BB);
  }
  NumUnifiedReturns += Rets.size();
}

// ---------------------------------------------------------------------------
// Event-loop confinement (-tsan-evconf-spec).
//
// A program whose connections are each driven by one event loop, with the
// connection's read buffer taken from and returned to a per-thread pool, has
// read-buffer bytes that only the connection's owner touches -- except through
// paths that hand a connection to another thread. The spec names the buffer
// fields and those paths; the pass checks a covered access only while a guard
// read at run time says such a path may be active. The argument for one
// program (memcached) is in libevent-confinement.md; nothing here is generic
// beyond the mechanism.
//
// Spec format, one directive per line ('#' starts a comment):
//   struct <name>             a struct, by its TBAA base-type name; the field
//                             lines that follow belong to it
//   struct-anon               an anonymous struct (empty TBAA name), named by
//                             the member lines that follow: all of its
//                             members, in order
//   member <offset> <type>    a member of the anonymous struct above: its byte
//                             offset and its TBAA type name (the rest of the
//                             line, which may contain spaces)
//   field <offset>            byte offset of an owner-memory pointer field of
//                             the struct above: what it points to is touched
//                             only by the connection's owner thread
//   ptr-into-arg0 <function>  a library function whose result points into its
//                             first argument (memchr)
//   guard-zero <global> <offset> <bytes>   check while this integer is nonzero
//   guard-null <global>       check while this pointer is non-null
//   latch <function>          a lend function: its entry sets the latch, and
//                             accesses are checked once it is set
// ---------------------------------------------------------------------------
namespace {
struct EvConfSpec {
  bool Valid = false;
  struct StructFields {
    std::string Name;               // empty for an anonymous struct
    SmallVector<uint64_t, 0> Shape; // an anonymous struct's member offsets
    SmallVector<std::string, 0> Types; // and their TBAA type names
    SmallVector<uint64_t, 4> Fields;
  };
  SmallVector<StructFields, 4> Structs;
  SmallVector<std::string, 2> PtrIntoArg0;
  struct ZeroTerm { std::string Global; uint64_t Offset; unsigned Bytes; };
  SmallVector<ZeroTerm, 2> Zero;
  SmallVector<std::string, 2> Null;
  SmallVector<std::string, 4> Latch;
};
} // namespace

static const EvConfSpec &evconfSpec() {
  static EvConfSpec Spec;
  static bool Parsed = false;
  if (Parsed || ClEvConfSpec.empty())
    return Spec;
  Parsed = true;
  auto Buf = MemoryBuffer::getFile(ClEvConfSpec);
  if (!Buf)
    report_fatal_error(Twine("-tsan-evconf-spec: cannot read ") + ClEvConfSpec,
                       /*gen_crash_diag=*/false);
  SmallVector<StringRef, 32> Lines;
  (*Buf)->getBuffer().split(Lines, '\n');
  for (StringRef L : Lines) {
    L = L.split('#').first.trim();
    if (L.empty())
      continue;
    SmallVector<StringRef, 4> W;
    L.split(W, ' ', -1, /*KeepEmpty=*/false);
    auto Bad = [&]() {
      report_fatal_error(Twine("-tsan-evconf-spec: bad line: ") + L,
                         /*gen_crash_diag=*/false);
    };
    uint64_t N = 0, B = 0;
    if (W[0] == "struct" && W.size() == 2)
      Spec.Structs.push_back({W[1].str(), {}, {}, {}});
    else if (W[0] == "struct-anon" && W.size() == 1)
      Spec.Structs.push_back({});
    else if (W[0] == "member" && W.size() >= 3 && !W[1].getAsInteger(10, N) &&
             !Spec.Structs.empty() && Spec.Structs.back().Name.empty() &&
             Spec.Structs.back().Fields.empty()) {
      // The type name is the rest of the line: "any pointer", "long long".
      StringRef Type = L.drop_front(W[0].size()).ltrim();
      Type = Type.drop_front(W[1].size()).ltrim();
      Spec.Structs.back().Shape.push_back(N);
      Spec.Structs.back().Types.push_back(Type.str());
    } else if (W[0] == "field" && W.size() == 2 && !W[1].getAsInteger(10, N) &&
               !Spec.Structs.empty())
      Spec.Structs.back().Fields.push_back(N);
    else if (W[0] == "ptr-into-arg0" && W.size() == 2)
      Spec.PtrIntoArg0.push_back(W[1].str());
    else if (W[0] == "guard-zero" && W.size() == 4 &&
             !W[2].getAsInteger(10, N) && !W[3].getAsInteger(10, B) &&
             (B == 1 || B == 2 || B == 4 || B == 8))
      Spec.Zero.push_back({W[1].str(), N, unsigned(B)});
    else if (W[0] == "guard-null" && W.size() == 2)
      Spec.Null.push_back(W[1].str());
    else if (W[0] == "latch" && W.size() == 2)
      Spec.Latch.push_back(W[1].str());
    else
      Bad();
  }
  // Fail closed: without a struct, a field and a latch the spec covers
  // nothing safely, so it covers nothing; an anonymous struct needs its
  // members.
  Spec.Valid = !Spec.Structs.empty() && !Spec.Latch.empty() &&
               llvm::all_of(Spec.Structs, [](const auto &St) {
                 return !St.Fields.empty() &&
                        (!St.Name.empty() || !St.Shape.empty());
               });
  if (!Spec.Valid)
    report_fatal_error("-tsan-evconf-spec: needs struct, field and latch, and "
                       "an anonymous struct its member lines",
                       /*gen_crash_diag=*/false);
  return Spec;
}

static constexpr const char *EvConfLatchName = "__tsan_evconf_latch";

/// The latch: one word per program, defined weak in every unit that reads or
/// sets it, so the link keeps one.
static GlobalVariable *evconfLatch(Module &M) {
  Type *I32 = Type::getInt32Ty(M.getContext());
  if (GlobalVariable *G = M.getGlobalVariable(EvConfLatchName))
    return G;
  auto *G = new GlobalVariable(M, I32, /*isConstant=*/false,
                               GlobalValue::WeakAnyLinkage,
                               ConstantInt::get(I32, 0), EvConfLatchName);
  G->setAlignment(Align(4));
  return G;
}

static std::string evconfSiteName(StringRef LendFn) {
  return ("__tsan_evconf_site." + LendFn).str();
}

/// A store to the latch, recognised by its target rather than by its metadata:
/// a pass that merges or clones instructions may drop custom metadata (A35c).
static bool isEvConfLatchStore(const Instruction &I) {
  const auto *SI = dyn_cast<StoreInst>(&I);
  if (!SI)
    return false;
  const auto *G = dyn_cast<GlobalVariable>(
      SI->getPointerOperand()->stripPointerCasts());
  return G && G->getName() == EvConfLatchName;
}

/// Whether \p F's entry already sets the latch (inserted at pipeline start).
static bool hasEvConfLatch(const Function &F) {
  for (const Instruction &I : F.getEntryBlock())
    if (isEvConfLatchStore(I))
      return true;
  return false;
}

/// Set the latch at \p F's entry (seq_cst, never cleared) and define the
/// site symbol the guard readers reference. Not instrumented: it is the
/// guard's state, not a program access.
static void insertEvConfLatch(Function &F) {
  Module &M = *F.getParent();
  IRBuilder<> LB(&*F.getEntryBlock().getFirstNonPHIOrDbgOrAlloca());
  StoreInst *St =
      LB.CreateAlignedStore(LB.getInt32(1), evconfLatch(M), Align(4));
  St->setAtomic(AtomicOrdering::SequentiallyConsistent);
  St->setMetadata("tsan.evconf.latch", MDNode::get(M.getContext(), {}));
  // Never instrumented, even when the pipeline-start store is inlined into a
  // sanitized caller: an atomic seq_cst store would be a release in TSan's
  // model and could order, and hide, the races it guards.
  St->setMetadata(LLVMContext::MD_nosanitize, MDNode::get(M.getContext(), {}));
  const std::string Site = evconfSiteName(F.getName());
  if (!M.getGlobalVariable(Site)) {
    Type *I8 = Type::getInt8Ty(M.getContext());
    new GlobalVariable(M, I8, /*isConstant=*/true, GlobalValue::ExternalLinkage,
                       ConstantInt::get(I8, 1), Site);
  } else if (M.getGlobalVariable(Site)->isDeclaration()) {
    GlobalVariable *G = M.getGlobalVariable(Site);
    G->setInitializer(ConstantInt::get(Type::getInt8Ty(M.getContext()), 1));
    G->setConstant(true);
  }
  NumEvConfLatches++;
}

/// A unit that reads the guard references every lend function's site symbol
/// from a used array, so the link fails unless each was defined where its
/// latch was inserted.
static void referenceEvConfSites(Module &M, const EvConfSpec &S) {
  if (M.getGlobalVariable("__tsan_evconf_sites", /*AllowInternal=*/true))
    return;
  Type *I8 = Type::getInt8Ty(M.getContext());
  SmallVector<Constant *, 4> Refs;
  for (const std::string &L : S.Latch) {
    GlobalVariable *G = M.getGlobalVariable(evconfSiteName(L));
    if (!G)
      G = new GlobalVariable(M, I8, /*isConstant=*/true,
                             GlobalValue::ExternalLinkage, nullptr,
                             evconfSiteName(L));
    Refs.push_back(G);
  }
  auto *ArrTy = ArrayType::get(PointerType::getUnqual(M.getContext()),
                               Refs.size());
  auto *Arr = new GlobalVariable(M, ArrTy, /*isConstant=*/true,
                                 GlobalValue::PrivateLinkage,
                                 ConstantArray::get(ArrTy, Refs),
                                 "__tsan_evconf_sites");
  appendToUsed(M, {Arr});
}

static std::string evconfSpecDigest() {
  auto Buf = MemoryBuffer::getFile(ClEvConfSpec);
  if (!Buf)
    return "unreadable";
  return utohexstr(xxh3_64bits((*Buf)->getBuffer()));
}

/// The source checksum of the file that defines \p F (DWARF), or "-" without
/// debug info. A summary line carries it, and a reader whose own definition
/// has another checksum ignores the line: a summary left from an older build
/// under the same id (A35c). Only the defining unit is checked; a caller's
/// unit changing is not seen here, which the id (one per build) covers.
static std::string evconfFileChecksum(const Function &F) {
  if (const DISubprogram *SP = F.getSubprogram())
    if (const DIFile *File = SP->getFile())
      if (auto CS = File->getChecksum())
        return CS->Value.str();
  return "-";
}

static constexpr const char *EvConfSummaryFileName = "evconf_summary.txt";
// The first line after the summary header (openSummary skips every '#' line).
static const std::string EvConfSpecPrefix = "evconf-spec ";

/// Whether the struct-path base type node \p Base is \p St: by name, or for
/// an anonymous struct by the exact list of its members' offsets and type
/// names.
static bool evconfBaseIs(const MDNode *Base, StringRef Name,
                         const EvConfSpec::StructFields &St) {
  if (!St.Name.empty())
    return Name == St.Name;
  if (!Name.empty() || Base->getNumOperands() != 1 + 2 * St.Shape.size())
    return false;
  for (unsigned I = 0, E = St.Shape.size(); I != E; ++I) {
    const auto *O = mdconst::dyn_extract<ConstantInt>(Base->getOperand(2 + 2 * I));
    if (!O || O->getZExtValue() != St.Shape[I])
      return false;
    const auto *T = dyn_cast<MDNode>(Base->getOperand(1 + 2 * I));
    const auto *TN = T && T->getNumOperands()
                         ? dyn_cast<MDString>(T->getOperand(0))
                         : nullptr;
    if (!TN || TN->getString() != St.Types[I])
      return false;
  }
  return true;
}

/// A load of an owner-memory field: its TBAA struct-path tag names one of the
/// spec's structs as the base type, at one of that struct's offsets.
static bool isEvConfFieldLoad(const LoadInst *LI, const EvConfSpec &S) {
  if (!LI->getType()->isPointerTy())
    return false;
  const MDNode *Tag = LI->getMetadata(LLVMContext::MD_tbaa);
  if (!Tag || Tag->getNumOperands() < 3 || !isa<MDNode>(Tag->getOperand(0)))
    return false;
  const auto *Base = cast<MDNode>(Tag->getOperand(0));
  const auto *Name =
      Base->getNumOperands() ? dyn_cast<MDString>(Base->getOperand(0)) : nullptr;
  const auto *Off = mdconst::dyn_extract<ConstantInt>(Tag->getOperand(2));
  if (!Name || !Off)
    return false;
  for (const EvConfSpec::StructFields &St : S.Structs)
    if (evconfBaseIs(Base, Name->getString(), St) &&
        llvm::is_contained(St.Fields, Off->getZExtValue()))
      return true;
  return false;
}

namespace {
/// Per module: the pointer arguments that every call passes a covered value.
/// Only functions with local linkage whose every use is a direct call qualify,
/// so all their calls are in this module. Greatest fixed point: an argument
/// stays covered until some call passes it something else.
struct EvConfModuleInfo {
  const Module *Mod = nullptr;
  DenseSet<const Argument *> Args;
};
} // namespace

static bool evconfCovered(const Value *V, const EvConfSpec &S,
                          const DenseSet<const Argument *> &Args,
                          SmallPtrSetImpl<const Value *> &Visited) {
  V = V->stripPointerCasts();
  if (!Visited.insert(V).second)
    return true; // a cycle adds no new source
  if (const auto *A = dyn_cast<Argument>(V))
    return Args.contains(A);
  if (const auto *LI = dyn_cast<LoadInst>(V))
    return isEvConfFieldLoad(LI, S);
  if (const auto *GEP = dyn_cast<GetElementPtrInst>(V))
    return evconfCovered(GEP->getPointerOperand(), S, Args, Visited);
  if (const auto *PN = dyn_cast<PHINode>(V)) {
    for (const Value *In : PN->incoming_values())
      if (!evconfCovered(In, S, Args, Visited))
        return false;
    return true;
  }
  if (const auto *Sel = dyn_cast<SelectInst>(V))
    return evconfCovered(Sel->getTrueValue(), S, Args, Visited) &&
           evconfCovered(Sel->getFalseValue(), S, Args, Visited);
  if (const auto *CB = dyn_cast<CallBase>(V)) {
    const Function *Callee = CB->getCalledFunction();
    if (Callee && Callee->isDeclaration() && CB->arg_size() >= 1 &&
        llvm::is_contained(S.PtrIntoArg0, Callee->getName()))
      return evconfCovered(CB->getArgOperand(0), S, Args, Visited);
  }
  return false;
}

static const EvConfModuleInfo &evconfModuleInfo(const Module &M,
                                                const EvConfSpec &S) {
  static EvConfModuleInfo Info;
  if (Info.Mod == &M)
    return Info;
  Info.Mod = &M;
  Info.Args.clear();
  SmallVector<const Function *, 16> Cands;
  // Under -tsan-whole-program (closed world, A12) a function nothing outside
  // the program can name has all its calls in this module, whatever its
  // linkage. A per-unit compile takes the whole-program verdicts for its
  // externally visible functions from the summary.
  DenseSet<const Argument *> FromSummary;
  if (!TsanWholeProgram && TsanUseAnalysisSummaries) {
    std::ifstream In;
    if (openSummary(In, EvConfSummaryFileName)) {
      std::string Line;
      bool SpecOK = false;
      while (std::getline(In, Line)) {
        if (Line.rfind(EvConfSpecPrefix, 0) == 0) {
          SpecOK = Line.substr(EvConfSpecPrefix.size()) == evconfSpecDigest();
          if (!SpecOK)
            errs() << "warning: " << EvConfSummaryFileName
                   << " was written under another -tsan-evconf-spec; "
                      "ignored\n";
          continue;
        }
        if (!SpecOK || Line.empty())
          continue;
        SmallVector<StringRef, 3> W;
        StringRef(Line).split(W, ' ', -1, /*KeepEmpty=*/false);
        unsigned ArgNo;
        const Function *F = W.size() >= 2 ? M.getFunction(W[0]) : nullptr;
        if (!F || F->isDeclaration() || F->hasLocalLinkage() ||
            W[1].getAsInteger(10, ArgNo) || ArgNo >= F->arg_size())
          continue;
        // A line is taken only with the checksum of the source it was made
        // from, equal to this compile's own: a line from before the checksum
        // column, or one either side wrote without debug info, cannot be
        // checked against a change of the source, so it is not trusted.
        const std::string Mine = evconfFileChecksum(*F);
        if (W.size() < 3 || W[2] == "-" || Mine == "-") {
          errs() << "warning: " << EvConfSummaryFileName << ": " << W[0]
                 << " has no source checksum to check; ignored\n";
          continue;
        }
        if (W[2] != Mine) {
          errs() << "warning: " << EvConfSummaryFileName << ": " << W[0]
                 << " was summarized from another version of its source; "
                    "ignored\n";
          continue;
        }
        FromSummary.insert(F->getArg(ArgNo));
      }
    }
  }
  for (const Function &F : M) {
    if (F.isDeclaration() ||
        !(F.hasLocalLinkage() ||
          (TsanWholeProgram && !isNamedOutsideProgram(F))))
      continue;
    bool DirectOnly = true;
    for (const Use &U : F.uses()) {
      const auto *CB = dyn_cast<CallBase>(U.getUser());
      if (!CB || !CB->isCallee(&U)) {
        DirectOnly = false;
        break;
      }
    }
    if (!DirectOnly || F.use_empty())
      continue;
    Cands.push_back(&F);
    for (const Argument &A : F.args())
      if (A.getType()->isPointerTy())
        Info.Args.insert(&A);
  }
  Info.Args.insert(FromSummary.begin(), FromSummary.end());
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const Function *F : Cands)
      for (const Argument &A : F->args()) {
        if (!Info.Args.contains(&A))
          continue;
        for (const User *U : F->users()) {
          const auto *CB = cast<CallBase>(U);
          SmallPtrSet<const Value *, 16> Visited;
          if (A.getArgNo() >= CB->arg_size() ||
              !evconfCovered(CB->getArgOperand(A.getArgNo()), S, Info.Args,
                             Visited)) {
            Info.Args.erase(&A);
            Changed = true;
            break;
          }
        }
      }
  }
  // The whole-program pass writes its verdicts for externally visible
  // functions (a local name is ambiguous across units), with the spec's digest:
  // a summary made for another spec says nothing about this one.
  if (TsanWholeProgram) {
    sys::fs::create_directories(tsanSummaryDir());
    std::ofstream Out(tsanSummaryDir() + "/" + EvConfSummaryFileName);
    if (Out.is_open()) {
      Out << summaryHeader() << EvConfSpecPrefix << evconfSpecDigest() << "\n";
      std::vector<std::string> Lines;
      for (const Argument *A : Info.Args)
        if (!A->getParent()->hasLocalLinkage())
          Lines.push_back((A->getParent()->getName() + " " +
                           Twine(A->getArgNo()) + " " +
                           evconfFileChecksum(*A->getParent()))
                              .str());
      llvm::sort(Lines);
      for (const std::string &L : Lines)
        Out << L << "\n";
    }
  }
  return Info;
}

/// The guard's "check now" value: any term of the spec says a hand-off path may
/// be active. The latch is read with acquire; it is set (seq_cst) at the entry
/// of every lend function and never cleared.
Value *ThreadSanitizer::evconfCheckNow(IRBuilderBase &IRB, Module &Mod) {
  const EvConfSpec &S = evconfSpec();
  referenceEvConfSites(Mod, S);
  Type *I8 = IRB.getInt8Ty();
  auto Global = [&](StringRef Name) {
    return Mod.getOrInsertGlobal(Name, I8);
  };
  GlobalVariable *Latch = evconfLatch(Mod);
  LoadInst *L = IRB.CreateAlignedLoad(IRB.getInt32Ty(), Latch, Align(4),
                                      "tsan.evconf.latch");
  L->setAtomic(AtomicOrdering::Acquire);
  Value *Check = IRB.CreateICmpNE(L, IRB.getInt32(0));
  for (const auto &Z : S.Zero) {
    Type *Ty = IRB.getIntNTy(Z.Bytes * 8);
    Value *P = IRB.CreateConstGEP1_64(I8, Global(Z.Global), Z.Offset);
    Value *V = IRB.CreateAlignedLoad(Ty, P, Align(1), "tsan.evconf.zero");
    Check = IRB.CreateOr(Check, IRB.CreateICmpNE(V, ConstantInt::get(Ty, 0)));
  }
  for (const auto &N : S.Null) {
    Value *V = IRB.CreateAlignedLoad(IRB.getPtrTy(), Global(N), Align(1),
                                     "tsan.evconf.null");
    Check = IRB.CreateOr(Check, IRB.CreateIsNotNull(V));
  }
  return Check;
}

PreservedAnalyses EvConfLatchPass::run(Module &M, ModuleAnalysisManager &) {
  if (ClEvConfSpec.empty())
    return PreservedAnalyses::all();
  bool Changed = false;
  for (const std::string &Name : evconfSpec().Latch)
    if (Function *F = M.getFunction(Name);
        F && !F->isDeclaration() && !hasEvConfLatch(*F)) {
      insertEvConfLatch(*F);
      Changed = true;
    }
  return Changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

PreservedAnalyses EvConfSummaryPass::run(Module &M, ModuleAnalysisManager &) {
  // evconfModuleInfo writes the summary under -tsan-whole-program.
  if (!ClEvConfSpec.empty() && TsanWholeProgram)
    (void)evconfModuleInfo(M, evconfSpec());
  return PreservedAnalyses::all();
}

static unsigned countInstructions(const Function &F) {
  unsigned N = 0;
  for (const BasicBlock &BB : F)
    N += BB.size();
  return N;
}

bool ThreadSanitizer::sanitizeFunction(
    Function &F, const TargetLibraryInfo &TLI,
    const EscapeAnalysisInfo *EAI,
    EscapeAnalysisGlobalInfo *EAIGlobal,
    LockOwnershipInfo *LOI,
    SingleThreadedInfo *STI, DominatorTree *DT,
    PostDominatorTree *PDT, AAResults *AA, LoopInfo *LI, AssumptionCache *AC,
    ScalarEvolution *SE, const SyncFreeInfo *SyncFree) {
  LLVM_DEBUG(dbgs() << "\n%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%"
                       "%%%%%%%%%%%%%%%%%\n"
    "%%%%%%%%%%%%%%%%%%%% Func " << F.getName() << "\t%%%%%%%%%%%%%%%%%%%%%%\n"
    "%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%\n");
  M = F.getParent();
  SFI = SyncFree;
  CurLOI = LOI;
  Func = &F;
  RevReachCache.clear();
  IrreducibleCache.reset();
  ReturnsTwiceCache.reset();
  Cycles.reset();
  DECoverUsed.clear();
  VerifiedHoistedShadow.clear();
  VerifiedHoistedBits.clear();
  MTCondLeader.clear();
  ThreadCountGuard = ClTsanUseActiveThreadCountFastPath &&
                     !moduleIgnoresSync(*F.getParent());
  MTCondValue.clear();
  EvConfPoint.clear();
  EvConfValue.clear();
  LoopGuardFlag.clear();
  LoopGuardAllocas.clear();
  Batches.clear();
  BatchOf.clear();

  // This is required to prevent instrumenting call to __tsan_init from within
  // the module constructor.
  if (F.getName() == kTsanModuleCtorName)
    return false;
  // Naked functions can not have prologue/epilogue
  // (__tsan_func_entry/__tsan_func_exit) generated, so don't instrument them at
  // all.
  if (F.hasFnAttribute(Attribute::Naked))
    return false;

  // __attribute__(disable_sanitizer_instrumentation) prevents all kinds of
  // instrumentation.
  if (F.hasFnAttribute(Attribute::DisableSanitizerInstrumentation))
    return false;

  // Single-threaded functions are handled per access in
  // chooseInstructionsToInstrument, which suppresses exactly the memory-access
  // instrumentation and nothing else.
  //
  // Returning here instead, as this used to, also suppressed
  // __tsan_func_entry/__tsan_func_exit, the atomics and the intercepted calls.
  // Losing the shadow-stack calls truncates the stack of every report that
  // passes through such a function -- including reports raised by the
  // interceptors, which have nothing to do with what the analysis proved.
  // longjmp3, longjmp4 and suppressions_mutex all still produced their
  // "destroy of a locked mutex" warning and failed on the frames underneath it.

  initialize(*F.getParent(), TLI);
  // Before instrumentation: -tsan-inline-func-entry-exit-max-insts compares
  // the function's own size.
  const unsigned OriginalInsts =
      ClInlineFuncEntryExitMaxInsts ? countInstructions(F) : 0;
  SmallVector<InstructionInfo, 8> AllLoadsAndStores;
  SmallVector<Instruction*, 8> LocalLoadsAndStores;
  SmallVector<Instruction*, 8> AtomicAccesses;
  SmallVector<Instruction*, 8> MemIntrinCalls;
  SmallVector<CallInst*, 8> InterceptedCalls;

  bool Res = false;
  bool HasCalls = false;
  bool SanitizeFunction = F.hasFnAttribute(Attribute::SanitizeThread);
  const DataLayout &DL = F.getParent()->getDataLayout();

  ///////////////////////////////////////////////////////////////////////////////
  // List of instructions (function calls) to delete
  SmallVector<CallInst*, 8> EnableDisableFuncCleanupList;

  // Counter for considering nesting __tsan_disable/__tsan_enable
  int enableDisableTSanCntr = 0;

  // Traverse all instructions, collect loads/stores/returns, check for calls.
  for (auto &BB : F) {
    LLVM_DEBUG(dbgs() << "\nInstrumenting BB: " << BB.getName() << "\n");
    for (auto &Inst : BB) {
      LLVM_DEBUG(dbgs() << "Instrumenting I: " << Inst << "\n");
            ///////////////////////////////////////////////////////////////////////////////
      // This code is for disabling/enabling instrumentation
      // for specific code section
      //
      // Check whether we encountered TSan disable/enable intrinsics
      if (auto *CI = dyn_cast<CallInst>(&Inst)) {
        Function *CalledFunc = CI->getCalledFunction();
        if (CalledFunc) {
          // errs() << "CalledFunc: " << CalledFunc->getName() << "\n";
          if (CalledFunc->getName() == "__tsan_disable") {
            enableDisableTSanCntr++;
            EnableDisableFuncCleanupList.push_back(CI);
            continue;
          }
          if (CalledFunc->getName() == "__tsan_enable") {
            enableDisableTSanCntr--;
            EnableDisableFuncCleanupList.push_back(CI);
            continue;
          }
        }
      }

      if (enableDisableTSanCntr > 0)
        continue;
      ///////////////////////////////////////////////////////////////////////////////

      // Skip instructions inserted by another instrumentation. The evconf
      // latch store also by its target: merging may drop its nosanitize, and
      // an instrumented seq_cst store would be a release in TSan's model.
      if (Inst.hasMetadata(LLVMContext::MD_nosanitize) ||
          isEvConfLatchStore(Inst))
        continue;
      if (isTsanAtomic(&Inst))
        AtomicAccesses.push_back(&Inst);
      else if (isa<LoadInst>(Inst) || isa<StoreInst>(Inst))
        LocalLoadsAndStores.push_back(&Inst);
      else if ((isa<CallInst>(Inst) && !isa<DbgInfoIntrinsic>(Inst)) ||
               isa<InvokeInst>(Inst)) {
        bool IsIntr = false, IsInterc = false;
        if (CallInst *CI = dyn_cast<CallInst>(&Inst))
          maybeMarkSanitizerLibraryCallNoBuiltin(CI, &TLI);
        if (isa<MemIntrinsic>(Inst)) {
          MemIntrinCalls.push_back(&Inst);
          IsIntr = true;
        }

        if (auto *CI = dyn_cast<CallInst>(&Inst)) {
          if (Function *Callee = CI->getCalledFunction()) {
            if (Callee->getName() == "strcmp" ||
                Callee->getName() == "memchr" ||
                Callee->getName() == "strlen") {
              InterceptedCalls.push_back(CI);
              IsInterc = true;
            }
          }
        }

        if (!IsIntr && !IsInterc)
          HasCalls = true;
        chooseInstructionsToInstrument(LocalLoadsAndStores, AllLoadsAndStores,
                                       TLI, DL, EAI, EAIGlobal, LOI, STI);
      }
    }
    chooseInstructionsToInstrument(LocalLoadsAndStores, AllLoadsAndStores, TLI,
                                   DL, EAI, EAIGlobal, LOI, STI);
  }

  if (ClUseDominanceAnalysis) {
    eliminateInstrByPrePostDominance(AllLoadsAndStores, DT, AA, TLI, LI, SE,
                                     DT);
    eliminateInstrByPrePostDominance(AllLoadsAndStores, PDT, AA, TLI, LI, SE,
                                     DT);
  } else {
    if (ClUseDominanceAnalysisDom)
      eliminateInstrByPrePostDominance(AllLoadsAndStores, DT, AA, TLI, LI, SE,
                                       DT);
    if (ClUseDominanceAnalysisPostDom)
      eliminateInstrByPrePostDominance(AllLoadsAndStores, PDT, AA, TLI, LI, SE,
                                       DT);
  }

  // After dominance has marked the accesses it covers, before anything below
  // changes the CFG.
  if (ClDEVerified && InlineHitTestTarget && LI && SanitizeFunction &&
      ClInstrumentMemoryAccesses &&
      (ClDEVerifiedWide || ClDEVerifiedWideCensus))
    placeWideTests(AllLoadsAndStores, TLI, *LI);

  //////////////////////////////////////////////////////////////////////////////
  // This is for disabling/enabling TSan instrumentation
  // Disable for now check of matching
  /* if (disableEnableNesting != 0) {
    // Error: __tsan_enable without __tsan_disable
    report_fatal_error("Unmatched __tsan_enable__ call in function " +
                       F.getName());
  } */

  // Erase all __tsan_disable/enable functions
  for (auto *CI: EnableDisableFuncCleanupList)
    CI->eraseFromParent();

  // Before any instrumentation changes the CFG.
  if (InlineHitTestTarget && ClInlineHitTestMaxLoop && SanitizeFunction)
    chooseInlineHitTestSites(F, AllLoadsAndStores, LI);
  //////////////////////////////////////////////////////////////////////////////

  // We have collected all loads and stores.
  // FIXME: many of these accesses do not need to be checked for races
  // (e.g. variables that do not escape, etc).

  // Before anything below replaces a call or an atomic: the flags are reset
  // after the original instructions.
  if (ClLoopGuard && ClInstrumentMemoryAccesses && SanitizeFunction && LI &&
      SE && !ThreadCountGuard &&
      !functionCallsReturnsTwice(F))
    planLoopGuards(F, AllLoadsAndStores, TLI, *LI, *SE);

  // After the loop guard has taken its accesses: merging leaves those alone
  // (a guarded access keeps its own check), and a range stream never is one
  // (its address steps; a guarded address is the same in every iteration).
  // Merging is part of dominance-based elimination: without it, the flag
  // leaves every configuration as it was.
  // Not under -tsan-de-verified: a member's own hit test cannot match the
  // leader's wider record, so it would always miss.
  if (ClDEMerge && !ClDEVerified &&
      (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
       ClUseDominanceAnalysisPostDom))
    mergeAdjacentAccesses(AllLoadsAndStores, TLI);
  // Only where accesses are checked at all: the range calls are checks. Not
  // under -tsan-de-verified: a range on the exit edge checks after the
  // accesses it covers, which the hit test cannot verify.
  if (ClDELoopRanges && !ClDEVerified && ClInstrumentMemoryAccesses &&
      SanitizeFunction && DT && LI && SE &&
      (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
       ClUseDominanceAnalysisPostDom))
    // A range call is a check like any other: the function keeps its
    // entry/exit hooks even when no per-access check is left, so that a race
    // found there is reported in this frame.
    Res |= rangeCheckLoops(AllLoadsAndStores, TLI, *DT, *LI, *SE);

  // After the loop guards, whose accesses keep their own checks.
  if (ClBatchChecks && ClInstrumentMemoryAccesses && SanitizeFunction)
    planBatches(F, AllLoadsAndStores, DL);

  if (ClInstrumentMemIntrinsics && SanitizeFunction)
    for (auto *Inst : MemIntrinCalls) {
      Res |= instrumentMemIntrinsic(Inst, TLI, EAIGlobal);
    }

  for (CallInst *CI: InterceptedCalls)
    Res |= instrumentInterceptedCalls(CI, TLI, EAIGlobal);

  if (ClInstrumentMemoryAccesses && SanitizeFunction &&
      ThreadCountGuard) {
    // Program order, so each run's leader is instrumented first, and the
    // grouping itself: a run ends at a call and at a block boundary.
    DenseMap<const Instruction *, unsigned> ProgIdx;
    unsigned Idx = 0;
    for (const BasicBlock &BB : F)
      for (const Instruction &I : BB)
        ProgIdx[&I] = Idx++;
    llvm::stable_sort(AllLoadsAndStores,
                      [&ProgIdx](const InstructionInfo &A,
                                 const InstructionInfo &B) {
                        return ProgIdx.lookup(A.Inst) < ProgIdx.lookup(B.Inst);
                      });

    SmallPtrSet<const Instruction *, 16> Instrumented;
    for (const auto &II : AllLoadsAndStores)
      Instrumented.insert(II.Inst);
    for (BasicBlock &BB : F) {
      Instruction *Leader = nullptr;
      for (Instruction &I : BB) {
        if (isa<CallBase>(&I)) {
          Leader = nullptr; // a call may create or join a thread
          continue;
        }
        if (!Instrumented.contains(&I))
          continue;
        if (!Leader)
          Leader = &I;
        MTCondLeader[&I] = Leader;
      }
    }
  }

  // -tsan-evconf-spec: the plain accesses whose address comes only from an
  // owner-buffer field, and where each one's guard is read. A lend can set the
  // latch only through a call, so the guard may be read once ahead of a
  // call-free loop; elsewhere it is read at the access.
  if (!ClEvConfSpec.empty() && ClInstrumentMemoryAccesses && SanitizeFunction) {
    const EvConfSpec &S = evconfSpec();
    const EvConfModuleInfo &MI = evconfModuleInfo(*F.getParent(), S);
    // The loops, before any instrumentation splits a block: from the
    // dominance analysis when it ran, else computed here.
    std::optional<DominatorTree> EvDT;
    std::optional<LoopInfo> EvLI;
    const LoopInfo *Loops = LI;
    if (!Loops) {
      EvDT.emplace(F);
      EvLI.emplace(*EvDT);
      Loops = &*EvLI;
    }
    DenseMap<const Loop *, bool> CallFree;
    auto callFree = [&](const Loop *L) {
      auto [It, New] = CallFree.try_emplace(L, true);
      if (New)
        for (const BasicBlock *BB : L->blocks())
          for (const Instruction &I : *BB)
            // A latch store inlined into the loop (from a lend function's
            // body, A35b) sets the latch inside it, as a lend call would.
            if (isEvConfLatchStore(I))
              It->second = false;
            else if (const auto *CB = dyn_cast<CallBase>(&I))
              if (!isa<IntrinsicInst>(CB) ||
                  (CB->mayHaveSideEffects() && !isa<DbgInfoIntrinsic>(CB) &&
                   !CB->isLifetimeStartOrEnd()))
                It->second = false;
      return It->second;
    };
    for (const InstructionInfo &II : AllLoadsAndStores) {
      if (II.MergedSize || BatchOf.count(II.Inst) || isVtableAccess(II.Inst))
        continue;
      const Value *Ptr;
      if (const auto *Ld = dyn_cast<LoadInst>(II.Inst)) {
        if (!Ld->isSimple())
          continue;
        Ptr = Ld->getPointerOperand();
      } else {
        const auto *SI = cast<StoreInst>(II.Inst);
        if (!SI->isSimple())
          continue;
        Ptr = SI->getPointerOperand();
      }
      SmallPtrSet<const Value *, 16> Visited;
      if (!evconfCovered(Ptr, S, MI.Args, Visited))
        continue;
      Instruction *Point = II.Inst;
      for (const Loop *L = Loops->getLoopFor(II.Inst->getParent()); L;
             L = L->getParentLoop()) {
          BasicBlock *Pre = L->getLoopPreheader();
          if (!Pre || !callFree(L))
            break;
          Point = Pre->getTerminator();
        }
      if (Point != II.Inst)
        NumEvConfHoisted++;
      EvConfPoint[II.Inst] = Point;
    }
  }

  // Instrument memory accesses only if we want to report bugs in the function.
  if (ClInstrumentMemoryAccesses && SanitizeFunction) {
    // A batch is emitted when its first member comes up, so the accesses go
    // in program order (with the thread-count guard they already are).
    if (!Batches.empty() && !ThreadCountGuard) {
      DenseMap<const Instruction *, unsigned> ProgIdx;
      unsigned Idx = 0;
      for (const BasicBlock &BB : F)
        for (const Instruction &I : BB)
          ProgIdx[&I] = Idx++;
      llvm::stable_sort(AllLoadsAndStores,
                        [&ProgIdx](const InstructionInfo &A,
                                   const InstructionInfo &B) {
                          return ProgIdx.lookup(A.Inst) < ProgIdx.lookup(B.Inst);
                        });
    }
    for (const auto &II : AllLoadsAndStores) {
      if (const auto It = BatchOf.find(II.Inst); It != BatchOf.end()) {
        const Batch &B = Batches[It->second];
        if (B.Members.front() == II.Inst)
          emitBatch(B, DL);
        Res = true;
        continue;
      }
      Res |= instrumentLoadOrStore(II, DL);
    }
  }

  // Instrument atomic memory accesses in any case (they can be used to
  // implement synchronization).
  if (ClInstrumentAtomics)
    for (auto *Inst : AtomicAccesses) {
      Res |= instrumentAtomic(Inst, DL);
    }

  // The loop guards' flags live in registers: a phi per loop header, not a
  // stack slot loaded and stored in every iteration.
  if (!LoopGuardAllocas.empty()) {
    DominatorTree GuardDT(F);
    PromoteMemToReg(LoopGuardAllocas, GuardDT);
  }

  if (F.hasFnAttribute("sanitize_thread_no_checking_at_run_time")) {
    assert(!F.hasFnAttribute(Attribute::SanitizeThread));
    if (HasCalls)
      InsertRuntimeIgnores(F);
  }

  // -tsan-evconf-spec: a lend function sets the latch at entry, before it can
  // hand a connection to another thread. Never cleared; seq_cst so that it is
  // visible before anything the lend causes. Not instrumented: it is the
  // guard's state, not a program access.
  // Normally done at pipeline start (EvConfLatchPass); this covers a pipeline
  // without it (opt -passes=...function(tsan)).
  if (!ClEvConfSpec.empty() &&
      llvm::is_contained(evconfSpec().Latch, F.getName()) &&
      !hasEvConfLatch(F)) {
    insertEvConfLatch(F);
    Res = true;
  }
  // Instrument function entry/exit points if there were instrumented accesses.
  const bool SkipEntryExit =
      ClStcSkipFuncEntryExit && ClUseSingleThreadedAnalysis &&
      (STI != nullptr) && STI->isSingleThreaded(&F);
  if ((Res || HasCalls) && ClInstrumentFuncEntryExit && !SkipEntryExit) {
    // A function larger than -tsan-inline-func-entry-exit-max-insts keeps the
    // calls: there they are a small share of its cost.
    const bool InlineHere =
        InlineFuncEntryExitTarget &&
        (!ClInlineFuncEntryExitMaxInsts ||
         OriginalInsts <= ClInlineFuncEntryExitMaxInsts);
    // Before the entry's place is taken: merging the returns may replace the
    // entry block's own return.
    if (InlineHere && ClInlineFuncExitUnified)
      unifyReturns(F);
    // With -tsan-inline-func-entry-exit the entry goes after the entry
    // block's allocas: splitting the block above them would make them dynamic.
    BasicBlock::iterator EntryIP = F.getEntryBlock().getFirstNonPHIIt();
    if (InlineHere)
      while (isa<AllocaInst>(*EntryIP) || isa<DbgInfoIntrinsic>(*EntryIP))
        ++EntryIP;
    InstrumentationIRBuilder IRB(&*EntryIP);
    Value *ReturnAddress = IRB.CreateCall(
        Intrinsic::getDeclaration(F.getParent(), Intrinsic::returnaddress),
        IRB.getInt32(0));
    WeakTrackingVH Entry = IRB.CreateCall(TsanFuncEntry, ReturnAddress);

    // The exits as calls first: rewriting them while EscapeEnumerator walks
    // the function would show it the split blocks again.
    SmallVector<WeakTrackingVH, 8> Exits;
    EscapeEnumerator EE(F, "tsan_cleanup", ClHandleCxxExceptions);
    while (IRBuilder<> *AtExit = EE.Next()) {
      InstrumentationIRBuilder::ensureDebugInfo(*AtExit, F);
      Exits.push_back(AtExit->CreateCall(TsanFuncExit, {}));
    }
    if (InlineHere) {
      // A module that declares the entry points itself without nounwind (the
      // Java interface tests do) has had these calls turned into invokes by
      // EscapeEnumerator; those stay as they are.
      auto Rewrite = [&](Value *V, Value *PC) {
        if (auto *Call = dyn_cast_or_null<CallInst>(V))
          inlineFuncEntryExit(Call, PC);
      };
      Rewrite(Entry, ReturnAddress);
      // Every exit gets its own copy; a function with many (returns and
      // cleanup pads alike) keeps the calls there, which is just as exact.
      // With -tsan-inline-func-exit-cold-unwind only the exits before a
      // normal return count and are inlined: an exit whose block ends in a
      // resume is on an unwinding path, cold by definition, and keeps its call.
      auto IsReturnExit = [](Value *V) {
        auto *Call = dyn_cast_or_null<CallInst>(V);
        return Call && isa<ReturnInst>(Call->getParent()->getTerminator());
      };
      SmallVector<Value *, 8> ToInline;
      for (Value *Exit : Exits)
        if (!ClInlineFuncExitColdUnwind || IsReturnExit(Exit))
          ToInline.push_back(Exit);
      if (ToInline.size() <= ClInlineFuncExitMax)
        for (Value *Exit : ToInline)
          Rewrite(Exit, nullptr);
    }
    Res = true;
  }
  return Res;
}

/// -tsan-inline-func-entry-exit: the fast path of FuncEntry/FuncExit
/// (tsan_rtl.h) in place of the call, which stays for a trace part's end.
/// FuncEntry(thr, pc), thr = cur_thread() = placeholder->current (byte 40):
///   pos = trace_pos (byte 24, relaxed);
///   if (((pos + 8) & TracePart::kAlignment) == 0) the part ends: the runtime
///     switches parts and does all of what follows itself (the call);
///   else *pos = EventFunc{is_access 0, is_func 1, pc} = (pc << 2) | 2,
///        trace_pos = pos + 8 (relaxed),
///        *shadow_stack_pos++ = pc (byte 16);
/// FuncExit: the same with pc 0 (the word 2), then shadow_stack_pos--. Outside
/// Go the shadow stack does not grow (the runtime checks its end only in debug
/// builds). The same stores in the same order, so the trace and the shadow
/// stack after every entry and exit are what the call leaves. The runtime
/// checks the offsets and the encoding at start-up
/// (CheckInlineFuncEntryExitAbi). Volatile throughout, the trace position
/// atomic as the runtime's relaxed accesses: no later pass may merge, sink or
/// delete any of it, or fold an exit into the next entry.
void ThreadSanitizer::inlineFuncEntryExit(CallInst *Call, Value *PC) {
  LLVMContext &C = Call->getContext();
  Type *I8 = Type::getInt8Ty(C), *I64 = Type::getInt64Ty(C);
  Type *PtrTy = PointerType::get(C, 0);
  auto *NoSanitize = MDNode::get(C, {});
  auto Mark = [&](Value *V) {
    cast<Instruction>(V)->setMetadata(LLVMContext::MD_nosanitize, NoSanitize);
    return V;
  };
  IRBuilder<> IRB(Call);  // the call's location for everything emitted
  Value *TP = IRB.CreateThreadLocalAddress(TsanThreadPlaceholder);
  Value *Thr = Mark(IRB.CreateAlignedLoad(
      PtrTy, IRB.CreateConstInBoundsGEP1_64(I8, TP, 40), Align(8),
      /*isVolatile=*/true, "tsan.thr"));
  Value *TracePosP = IRB.CreateConstInBoundsGEP1_64(I8, Thr, 24);
  LoadInst *Pos = IRB.CreateAlignedLoad(I64, TracePosP, Align(8),
                                        /*isVolatile=*/true, "tsan.tpos");
  Pos->setAtomic(AtomicOrdering::Monotonic);
  Mark(Pos);
  Value *Next = IRB.CreateAdd(Pos, ConstantInt::get(I64, 8), "tsan.tpos.next");
  Value *PartEnd = IRB.CreateICmpEQ(
      IRB.CreateAnd(Next, ConstantInt::get(I64, 0xff0)), ConstantInt::get(I64, 0),
      "tsan.tpart.end");
  Instruction *ThenTerm = nullptr, *ElseTerm = nullptr;
  SplitBlockAndInsertIfThenElse(PartEnd, Call, &ThenTerm, &ElseTerm,
                                MDBuilder(C).createUnlikelyBranchWeights());
  Call->moveBefore(ThenTerm);  // the part's end: the runtime does it all
  IRB.SetInsertPoint(ElseTerm);
  Value *PCInt = PC ? IRB.CreatePtrToInt(PC, I64) : nullptr;
  Value *Word = PC ? IRB.CreateOr(IRB.CreateShl(PCInt, 2), 2)
                   : ConstantInt::get(I64, 2);
  Mark(IRB.CreateAlignedStore(Word, IRB.CreateIntToPtr(Pos, PtrTy), Align(8),
                              /*isVolatile=*/true));
  StoreInst *NewPos =
      IRB.CreateAlignedStore(Next, TracePosP, Align(8), /*isVolatile=*/true);
  NewPos->setAtomic(AtomicOrdering::Monotonic);
  Mark(NewPos);
  Value *SPP = IRB.CreateConstInBoundsGEP1_64(I8, Thr, 16);
  Value *SP = Mark(IRB.CreateAlignedLoad(PtrTy, SPP, Align(8),
                                         /*isVolatile=*/true, "tsan.ssp"));
  if (PC) {
    Mark(IRB.CreateAlignedStore(PCInt, SP, Align(8), /*isVolatile=*/true));
    Mark(IRB.CreateAlignedStore(IRB.CreateConstInBoundsGEP1_64(I64, SP, 1), SPP,
                                Align(8), /*isVolatile=*/true));
  } else {
    Mark(IRB.CreateAlignedStore(IRB.CreateConstGEP1_64(I64, SP, -1), SPP,
                                Align(8), /*isVolatile=*/true));
  }
  NumInlineFuncEntryExit++;
}

Value *ThreadSanitizer::checkActiveThreadCount(IRBuilderBase &IRB, Module &M) {
  // External global maintained by the TSan runtime.
  // If it's > 1, we may have multiple threads and should do the expensive check.
  LLVMContext &Ctx = M.getContext();
  Type *I32Ty = Type::getInt32Ty(Ctx);

  // Model this as an atomic i32 so the generated load can be marked atomic.
  // This matches the runtime's use of sanitizer_common atomics.
  Type *AtomicI32Ty = I32Ty;
  auto *ThreadCount = cast<GlobalVariable>(
      M.getOrInsertGlobal("__tsan_active_thread_count", AtomicI32Ty));

  LoadInst *Cnt = IRB.CreateLoad(AtomicI32Ty, ThreadCount,
                                "tsan.active_thread_count");
  // Runtime updates this concurrently; use an atomic acquire load to prevent
  // undesired reordering around the check.
  Cnt->setAtomic(AtomicOrdering::Monotonic);
  // Cnt->setAtomic(AtomicOrdering::Acquire);

  return IRB.CreateICmpUGT(Cnt, ConstantInt::get(I32Ty, 1), "tsan.mt");
}

/// -tsan-loop-guard. In a loop, an access whose address is the same in every
/// iteration is checked in the first iteration; if nothing that may
/// synchronize runs before the next iteration reaches it, the thread is still
/// in the same epoch, its first check is still in the shadow, and TSan would
/// return from the second call without doing anything. A flag per access
/// records "checked since the last possible synchronization": it is false on
/// entry to the loop, set by the check, and cleared right after every
/// instruction in the loop that may synchronize. The check runs only while
/// the flag is false. A loop whose cold path calls something opaque (FFmpeg's
/// put_bits calls av_log when the buffer is full) keeps its hot path
/// guard-only, which static dominance cannot do.
///
/// A cover the dominance elimination relies on stays a cover: when its check
/// is skipped, an earlier check of the same access, with nothing that may
/// synchronize in between, covers everything the skipped one did. Not done
/// where a longjmp could come back into the loop with a stale flag (the
/// function calls a returns-twice function), where an invoke's unwind edge or
/// a callbr would need a reset on an edge, or under the dynamic thread-count
/// guard, whose runs this would split.
void ThreadSanitizer::planLoopGuards(Function &F,
                                     ArrayRef<InstructionInfo> AllInstr,
                                     const TargetLibraryInfo &TLI,
                                     LoopInfo &LI, ScalarEvolution &SE) {
  if (ClLoopGuardUnsoundControl != LoopGuardControl::None) {
    static bool Warned = false;
    if (!Warned) {
      errs() << "warning: -tsan-loop-guard-unsound-control is UNSOUND; for "
                "negative-test controls only\n";
      Warned = true;
    }
  }
  MapVector<Loop *, SmallVector<Instruction *, 4>> Candidates;
  for (const InstructionInfo &II : AllInstr) {
    Instruction *I = II.Inst;
    if (II.Flags & InstructionInfo::kCompoundRW)
      continue;
    // -tsan-de-verified: a covered access keeps the runtime's own hit test;
    // the guard's skip rests on a record the shadow may have evicted.
    if (II.Flags & InstructionInfo::kDEVerified)
      continue;
    Value *Addr = nullptr;
    if (auto *L = dyn_cast<LoadInst>(I)) {
      if (L->isVolatile())
        continue;
      Addr = L->getPointerOperand();
    } else if (auto *S = dyn_cast<StoreInst>(I)) {
      if (S->isVolatile())
        continue;
      Addr = S->getPointerOperand();
    } else {
      continue;
    }
    if (isVtableAccess(I) || Addr->isSwiftError())
      continue;
    // An access that spans two shadow granules (16 bytes, unaligned) is
    // checked granule by granule, and the runtime stops at the first racing
    // one: the second is checked by a later iteration, never by this one
    // (shape 26).
    if (!checksOneGranule(I, F.getParent()->getDataLayout()))
      continue;
    Loop *L = LI.getLoopFor(I->getParent());
    if (!L || !L->getLoopPreheader())
      continue;
    if (!SE.isLoopInvariant(SE.getSCEV(Addr), L))
      continue;
    Candidates[L].push_back(I);
  }

  std::optional<DominatorTree> LocalDT;
  for (auto &[L, Accesses] : Candidates) {
    // Where the guard cannot pay, leave the checks as they are.
    if (ClLoopGuardMaxLoop) {
      unsigned Checked = 0;
      for (const InstructionInfo &II : AllInstr)
        Checked += L->contains(II.Inst);
      if (Checked > ClLoopGuardMaxLoop)
        continue;
    }
    SmallVector<Instruction *, 8> SyncPoints;
    bool Supported = true;
    for (BasicBlock *BB : L->blocks()) {
      for (Instruction &I : *BB) {
        if (isa<InvokeInst>(I) || isa<CallBrInst>(I)) {
          Supported = false;
          break;
        }
        if ((classifySyncEffect(&I, TLI, SFI) &
             (SYNC_ACQUIRE | SYNC_RELEASE | SYNC_UNKNOWN)) != SYNC_NONE)
          SyncPoints.push_back(&I);
      }
      if (!Supported)
        break;
    }
    if (!Supported)
      continue;
    if (ClLoopGuardSkipSyncEveryIteration && !SyncPoints.empty()) {
      // A sync point that dominates the latch resets every guard in every
      // iteration. Nothing above changed the CFG, so one tree serves every
      // loop of the function.
      if (!LocalDT)
        LocalDT.emplace(F);
      BasicBlock *Latch = L->getLoopLatch();
      if (Latch && llvm::any_of(SyncPoints, [&](Instruction *S) {
            return LocalDT->dominates(S->getParent(), Latch);
          }))
        continue;
    }
    // One counter per loop, bumped after each instruction that may
    // synchronize; each access remembers the count (and the runtime's shadow
    // generation) at its last check. A reset is one add, however many accesses
    // the loop guards.
    LLVMContext &C = F.getContext();
    const unsigned AS = F.getParent()->getDataLayout().getAllocaAddrSpace();
    BasicBlock &Entry = F.getEntryBlock();
    Instruction *PreTerm = L->getLoopPreheader()->getTerminator();
    // 64 bits: the count never wraps back to a value a check recorded.
    auto *Syncs = new AllocaInst(Type::getInt64Ty(C), AS, "tsan.lg.syncs",
                                 Entry.getFirstInsertionPt());
    new StoreInst(ConstantInt::get(Type::getInt64Ty(C), 0), Syncs,
                  PreTerm->getIterator());
    for (Instruction *S : SyncPoints) {
      if (ClLoopGuardUnsoundControl == LoopGuardControl::NoSync)
        break;
      IRBuilder<> B(S->getParent(), std::next(S->getIterator()));
      B.CreateStore(
          B.CreateAdd(B.CreateLoad(B.getInt64Ty(), Syncs), B.getInt64(1)),
          Syncs);
    }
    LoopGuardAllocas.push_back(Syncs);
    for (Instruction *I : Accesses) {
      // SeenSyncs 0 means "not checked in this run of the loop": the
      // compared value, the count + 1, is never 0.
      auto *SeenSyncs = new AllocaInst(Type::getInt64Ty(C), AS,
                                       "tsan.lg.seen.syncs",
                                       Entry.getFirstInsertionPt());
      auto *SeenGen = new AllocaInst(Type::getInt64Ty(C), AS,
                                     "tsan.lg.seen.gen",
                                     Entry.getFirstInsertionPt());
      new StoreInst(ConstantInt::get(Type::getInt64Ty(C), 0), SeenSyncs,
                    PreTerm->getIterator());
      new StoreInst(ConstantInt::get(Type::getInt64Ty(C), 0), SeenGen,
                    PreTerm->getIterator());
      LoopGuardFlag[I] = {SeenSyncs, SeenGen, Syncs};
      LoopGuardAllocas.push_back(SeenSyncs);
      LoopGuardAllocas.push_back(SeenGen);
    }
  }
}

/// A call to an access entry with the entry's calling convention
/// (preserve_most under -tsan-preserve-most-entries): a call whose convention
/// differs from its callee's is undefined.
static CallInst *createAccessCall(IRBuilder<> &IRB, FunctionCallee Entry,
                                  Value *Addr) {
  CallInst *Check = IRB.CreateCall(Entry, Addr);
  if (auto *F = dyn_cast<Function>(Entry.getCallee()))
    Check->setCallingConv(F->getCallingConv());
  return Check;
}

/// The check of one access at IRB's insertion point: a call to the runtime's
/// entry, or, for a plain aligned 1-8 byte access under -tsan-inline-hit-test,
/// the runtime's fast-path hit test inline and the call only on a miss.
///
/// The test mirrors ContainsSameAccess (n1-inline-spec.md): the thread is the
/// pointer at byte 40 of the runtime's TLS placeholder, its fast state the
/// first i32; the shadow cell is 0x100000000000 + ((a & 0xffff8ffffffffff8)
/// << 1), four i32 slots; the access word is fast_state | byte mask | read
/// bit. A write hits if a slot equals the word; a read also if a slot equals
/// it with the read bit set, or holds the rodata marker. The fast state is
/// loaded per access: any runtime call, the miss call included, may change it.
/// An ignored thread's word carries bit 31 (the atomic bit), so it can match
/// only what the runtime's own test would match with the same word; otherwise
/// it takes the miss call, which ignores it as the plain entry does.
// A loop repeats its accesses, so the inline test's code is fetched once and
// run many times; outside loops the extra code mostly costs instruction-cache
// space instead. Each inline test adds about twenty instructions, so the
// limit is on the loop's checked accesses, inner loops included.
void ThreadSanitizer::chooseInlineHitTestSites(
    Function &F, ArrayRef<InstructionInfo> Accesses, LoopInfo *LI) {
  InlineHitTestSites.clear();
  std::optional<DominatorTree> LocalDT;
  std::optional<LoopInfo> LocalLI;
  if (!LI) {
    LocalDT.emplace(F);
    LocalLI.emplace(*LocalDT);
    LI = &*LocalLI;
  }
  DenseMap<const Loop *, unsigned> Checks;
  for (const InstructionInfo &II : Accesses)
    for (const Loop *L = LI->getLoopFor(II.Inst->getParent()); L;
         L = L->getParentLoop())
      ++Checks[L];
  for (const InstructionInfo &II : Accesses)
    if (const Loop *L = LI->getLoopFor(II.Inst->getParent());
        L && Checks.lookup(L) <= ClInlineHitTestMaxLoop)
      InlineHitTestSites.insert(II.Inst);
}

void ThreadSanitizer::emitCheck(IRBuilder<> &IRB, Instruction *Access,
                                bool Verified, FunctionCallee OnAccessFunc,
                                Value *Addr, int Idx, bool IsWrite,
                                bool Plain, Instruction *HoistAt) {
  // -tsan-inline-hit-test inlines the test everywhere (or in its chosen
  // loops); -tsan-de-verified only where dominance covers the access.
  const bool Wanted =
      Verified || (ClInlineHitTest && (!ClInlineHitTestMaxLoop ||
                                       InlineHitTestSites.contains(Access)));
  if (!InlineHitTestTarget || !Plain || Idx < 0 ||
      Idx + 1 >= static_cast<int>(kNumberOfAccessSizes) || !Wanted) {
    createAccessCall(IRB, OnAccessFunc, Addr);
    return;
  }
  LLVMContext &C = IRB.getContext();
  Type *I32 = IRB.getInt32Ty();
  Type *I64 = IRB.getInt64Ty();
  auto *NoSanitize = MDNode::get(C, {});
  auto Mark = [&](Value *V) {
    if (auto *I = dyn_cast<Instruction>(V))
      I->setMetadata(LLVMContext::MD_nosanitize, NoSanitize);
    return V;
  };
  Value *TP = IRB.CreateThreadLocalAddress(TsanThreadPlaceholder);
  Value *Thr = Mark(IRB.CreateLoad(
      IRB.getPtrTy(), IRB.CreateConstInBoundsGEP1_64(IRB.getInt8Ty(), TP, 40),
      "tsan.thr"));
  // Volatile: a synchronous signal's handler runs at the faulting access, not
  // in a runtime call, and a release there moves the thread's epoch between
  // two tests with no call between them; a reused fast state would then match
  // a record of the old epoch.
  Value *FastState = Mark(IRB.CreateLoad(I32, Thr, /*isVolatile=*/true, "tsan.fs"));
  // The shadow address and the access's byte mask depend on the pointer
  // alone.
  auto ShadowOf = [&](IRBuilderBase &B, Value *A) {
    return B.CreateIntToPtr(
        B.CreateAdd(
            B.CreateShl(
                B.CreateAnd(A, ConstantInt::get(I64, 0xffff8ffffffffff8ULL)),
                1),
            ConstantInt::get(I64, 0x100000000000ULL)),
        B.getPtrTy(), "tsan.shadow");
  };
  auto MaskOf = [&](IRBuilderBase &B, Value *A) {
    const uint64_t Size = 1ULL << Idx;
    return B.CreateTrunc(
        B.CreateAnd(B.CreateShl(ConstantInt::get(I64, (1ULL << Size) - 1),
                                B.CreateAnd(A, ConstantInt::get(I64, 7))),
                    ConstantInt::get(I64, 0xff)),
        I32);
  };
  Value *Shadow;
  Value *Cur;
  if (HoistAt && Addr == getLoadStorePointerOperand(Access)) {
    // Computed once in front of the loop (verifiedHoistPoint): the shadow
    // address, and all of the access word but the fast state.
    IRBuilder<> HB(HoistAt);
    Value *&HoistedShadow = VerifiedHoistedShadow[{HoistAt, Addr}];
    if (!HoistedShadow)
      HoistedShadow = ShadowOf(HB, HB.CreatePtrToInt(Addr, I64));
    Value *&Bits = VerifiedHoistedBits[std::make_tuple(
        HoistAt, Addr, static_cast<unsigned>(Idx) * 2 + IsWrite)];
    if (!Bits) {
      Bits = MaskOf(HB, HB.CreatePtrToInt(Addr, I64));
      if (!IsWrite)
        Bits = HB.CreateOr(Bits, ConstantInt::get(I32, 0x40000000));
    }
    Shadow = HoistedShadow;
    Cur = IRB.CreateOr(FastState, Bits);
    NumDEVerifiedHoisted++;
  } else {
    Value *A = IRB.CreatePtrToInt(Addr, I64);
    Shadow = ShadowOf(IRB, A);
    Cur = IRB.CreateOr(FastState, MaskOf(IRB, A));
    if (!IsWrite)
      Cur = IRB.CreateOr(Cur, ConstantInt::get(I32, 0x40000000));
  }
  auto *CellsTy = FixedVectorType::get(I32, 4);
  // Volatile: other threads change the shadow at any time, so each test must
  // read it afresh. A pass after instrumentation (LTO's GVN) would otherwise
  // reuse one test's cells for a later test.
  Value *Cells = Mark(IRB.CreateAlignedLoad(CellsTy, Shadow, Align(16),
                                            /*isVolatile=*/true, "tsan.cells"));
  Value *Word = IRB.CreateVectorSplat(4, Cur);
  Value *Eq;
  if (IsWrite) {
    Eq = IRB.CreateICmpEQ(Cells, Word);
  } else {
    Value *RO = IRB.CreateVectorSplat(4, ConstantInt::get(I32, 0x40000000));
    Eq = IRB.CreateOr(IRB.CreateICmpEQ(IRB.CreateOr(Cells, RO), Word),
                      IRB.CreateICmpEQ(Cells, RO));
  }
  Value *Hit = IRB.CreateICmpNE(IRB.CreateBitCast(Eq, IRB.getIntNTy(4)),
                                ConstantInt::get(IRB.getIntNTy(4), 0),
                                "tsan.hit");
  Instruction *MissTerm = SplitBlockAndInsertIfThen(
      IRB.CreateNot(Hit), &*IRB.GetInsertPoint(), /*Unreachable=*/false,
      MDBuilder(C).createBranchWeights(1, 2000));
  IRB.SetInsertPoint(MissTerm);
  // The call's return address is the report's pc, as for the plain entry.
  // SetInsertPoint took the split's location, the access's own; an access
  // without one gets the line-0 location the plain call gets.
  InstrumentationIRBuilder::ensureDebugInfo(IRB, *MissTerm->getFunction());
  CallInst *Miss = IRB.CreateCall(
      IsWrite ? TsanWriteMiss2[Idx] : TsanReadMiss2[Idx],
      {Thr, Addr, Shadow, Cur});
  NumInlineHitTests++;
  if (Verified)
    NumDEVerified++;
}

/// -tsan-batch-checks. A run is a sequence of instrumented plain accesses in
/// one block with nothing between them that can move the thread's clock: no
/// call (intrinsics that lower to no code aside), atomic or fence. Its checks
/// are made by one call in front of its first access, and the accesses run
/// after. That is stock's order of checks with every check moved up to the
/// run's start, within one epoch: the batch sees the clock each access runs
/// under, and every access is checked before it runs, so a fault inside the
/// run -- fatal, or a handler that resumes elsewhere -- leaves no executed
/// access unchecked. (A member after one that faulted was checked without
/// running: a false report is possible in a run that is dying anyway.)
///
/// A member's address must exist at the batch call: defined before the run's
/// first access, or computable there from such values by speculatable
/// instructions (GEPs, casts, arithmetic), which are rebuilt in front of the
/// call. A member whose address comes from a load in the run -- pointer
/// chasing -- starts a new run. Accesses the batch entry does not take (sizes
/// other than 1, 2, 4 and 8, under-aligned, vtable pointers, distinguished
/// volatiles, compound read-writes, loop-guarded ones) keep their own check
/// and end the run.
static bool endsBatchRun(const Instruction &I) {
  if (I.isTerminator() || isTsanAtomic(&I) || isa<FenceInst>(I))
    return true;
  const auto *CB = dyn_cast<CallBase>(&I);
  if (!CB)
    return false;
  if (const auto *II = dyn_cast<IntrinsicInst>(CB)) {
    switch (II->getIntrinsicID()) {
    case Intrinsic::dbg_declare:
    case Intrinsic::dbg_value:
    case Intrinsic::dbg_label:
    case Intrinsic::dbg_assign:
    case Intrinsic::lifetime_start:
    case Intrinsic::lifetime_end:
    case Intrinsic::assume:
    case Intrinsic::experimental_noalias_scope_decl:
      return false; // lowered to no code
    default:
      break;
    }
  }
  return ClBatchChecksUnsoundControl != BatchControl::SpanCalls;
}

/// Whether \p V exists in front of \p First, where every member's address
/// must be. Instructions after \p First that are safe to compute early are
/// appended to \p Rebuild, operands first.
static bool addrAvailableAt(Value *V, const Instruction *First,
                            SmallVectorImpl<Instruction *> &Rebuild,
                            unsigned Depth = 0) {
  auto *I = dyn_cast<Instruction>(V);
  // Arguments, constants and globals; anything defined in another block,
  // which a use in this block implies dominates it; and whatever comes
  // before the first access (phis included).
  if (!I || I->getParent() != First->getParent() ||
      (I != First && I->comesBefore(First)))
    return true;
  if (I == First)
    return false; // the first access's own value: pointer chasing
  if (is_contained(Rebuild, I))
    return true;
  if (Depth >= 4 || I->mayReadOrWriteMemory() ||
      !isSafeToSpeculativelyExecute(I) ||
      !(isa<GetElementPtrInst>(I) || isa<CastInst>(I) ||
        isa<BinaryOperator>(I)))
    return false;
  const size_t Mark = Rebuild.size();
  for (Value *Op : I->operands())
    if (!addrAvailableAt(Op, First, Rebuild, Depth + 1)) {
      Rebuild.truncate(Mark);
      return false;
    }
  Rebuild.push_back(I);
  return true;
}

void ThreadSanitizer::planBatches(Function &F,
                                  ArrayRef<InstructionInfo> AllInstr,
                                  const DataLayout &DL) {
  if (ClBatchChecksUnsoundControl != BatchControl::None) {
    static bool Warned = false;
    if (!Warned) {
      errs() << "warning: -tsan-batch-checks-unsound-control is UNSOUND; for "
                "negative-test controls only\n";
      Warned = true;
    }
  }
  SmallPtrSet<const Instruction *, 32> Instrumented, Eligible;
  for (const InstructionInfo &II : AllInstr) {
    Instruction *I = II.Inst;
    Instrumented.insert(I);
    Value *Addr = getLoadStorePointerOperand(I);
    if (!Addr || Addr->isSwiftError() || isVtableAccess(I) ||
        LoopGuardFlag.contains(I))
      continue;
    if (ClCompoundReadBeforeWrite && (II.Flags & InstructionInfo::kCompoundRW))
      continue;
    const bool IsWrite = isa<StoreInst>(I);
    if (ClDistinguishVolatile && (IsWrite ? cast<StoreInst>(I)->isVolatile()
                                          : cast<LoadInst>(I)->isVolatile()))
      continue;
    const int Idx = getMemoryAccessFuncIndex(getLoadStoreType(I), Addr, DL);
    if (Idx < 0 || Idx > 3)
      continue;
    const Align A = IsWrite ? cast<StoreInst>(I)->getAlign()
                            : cast<LoadInst>(I)->getAlign();
    if (A.value() < (uint64_t(1) << Idx))
      continue; // the entry relies on natural alignment
    // A merged check covers its partners' bytes as well as its own.
    if (II.MergedSize) {
      NumBatchExcludedMerged++;
      continue;
    }
    // -tsan-de-verified: a covered access keeps its own hit test.
    if (II.Flags & InstructionInfo::kDEVerified)
      continue;
    // N1's inline hit test takes a plain aligned 1-8 byte access (emitCheck's
    // condition); such an access keeps its own test.
    if (InlineHitTestTarget && ClInlineHitTest &&
        (!ClInlineHitTestMaxLoop || InlineHitTestSites.contains(I))) {
      NumBatchExcludedInlineHitTest++;
      continue;
    }
    Eligible.insert(I);
  }

  const unsigned MaxK = std::clamp<unsigned>(ClBatchChecksMax, 2, kMaxBatch);
  for (BasicBlock &BB : F) {
    Batch Run;
    auto Flush = [&] {
      if (Run.Members.size() >= 2) {
        for (Instruction *Member : Run.Members)
          BatchOf[Member] = Batches.size();
        NumBatchedChecks += Run.Members.size();
        Batches.push_back(std::move(Run));
      }
      Run = Batch();
    };
    for (Instruction &I : BB) {
      if (endsBatchRun(I)) {
        Flush();
        continue;
      }
      if (!Instrumented.contains(&I))
        continue;
      if (!Eligible.contains(&I)) {
        Flush(); // its own check stays where it is
        continue;
      }
      if (!Run.Members.empty()) {
        const size_t Mark = Run.Rebuild.size();
        if (Run.Members.size() == MaxK ||
            !addrAvailableAt(getLoadStorePointerOperand(&I),
                             Run.Members.front(), Run.Rebuild)) {
          Run.Rebuild.truncate(Mark);
          Flush();
        }
      }
      Run.Members.push_back(&I);
    }
    Flush();
  }
}

/// The signatures the runtime has an entry of its own for,
/// __tsan_check_batch_<sig> with <sig> the members in order, each r or w and
/// its size in bytes: the most common runs, cut as planBatches cuts them.
/// Kept in step with tsan_rtl_amd64.S.
static constexpr StringLiteral kSpecialisedBatchSignatures[] = {
    "r1r1",     "r1r2",     "r1r4",     "r4r2",     "r4r4",     "r8r2",
    "r8r4",     "r8r8",     "r8w8",     "w4r8",     "w4w4",     "w4w8",
    "w8r4",     "w8r8",     "r1r1r1",   "r4r4r4",   "r4r8w4",   "r8w8w8",
    "w2w4r8",   "w4w4r4",   "r1r1r1r1", "r1r1w4r1", "r2w2r2w2", "r4r4r4r4",
    "r8r1r1r1", "r8r2r8r1", "r8r4r4r4", "r8r4r8r8", "r8w1w1r8", "w1r8r2r8",
    "w2w8w1w1", "w8w4w8r2", "w8w8w1w4"};

void ThreadSanitizer::emitBatch(const Batch &B, const DataLayout &DL) {
  Instruction *First = B.Members.front();
  Function &F = *First->getFunction();
  LLVMContext &Ctx = F.getContext();
  InstrumentationIRBuilder IRB(First);
  Instruction *InsertPt = First;
  if (ThreadCountGuard) {
    // Inside the thread-count guard, like any check. The run lies within one
    // of the guard's runs, whose leader comes first.
    const auto LeaderIt = MTCondLeader.find(First);
    Instruction *Leader =
        LeaderIt != MTCondLeader.end() ? LeaderIt->second : First;
    Value *DoCheck = nullptr;
    if (const auto It = MTCondValue.find(Leader); It != MTCondValue.end())
      DoCheck = It->second;
    else {
      DoCheck = checkActiveThreadCount(IRB, *F.getParent());
      MTCondValue[Leader] = DoCheck;
    }
    Instruction *ThenTerm = nullptr;
    Instruction *ElseTerm = nullptr;
    SplitBlockAndInsertIfThenElse(DoCheck, First, &ThenTerm, &ElseTerm);
    InsertPt = ThenTerm;
    NumGuardedByThreadCount += B.Members.size();
  }
  IRB.SetInsertPoint(InsertPt);
  IRB.SetCurrentDebugLocation(First->getDebugLoc());
  InstrumentationIRBuilder::ensureDebugInfo(IRB, F);

  // Addresses computed after the first access, rebuilt in front of the call.
  ValueToValueMapTy Rebuilt;
  for (Instruction *I : B.Rebuild) {
    Instruction *C = I->clone();
    C->setName(I->getName() + ".tsan.b");
    RemapInstruction(C, Rebuilt,
                     RF_NoModuleLevelChanges | RF_IgnoreMissingLocals);
    C->insertBefore(InsertPt);
    Rebuilt[I] = C;
  }

  const unsigned K = B.Members.size();
  uint64_t Kinds = 0;
  SmallVector<Value *, kMaxBatch> Addrs;
  SmallVector<FunctionCallee, kMaxBatch> Slow;
  for (unsigned J = 0; J < K; ++J) {
    Instruction *I = B.Members[J];
    const bool IsWrite = isa<StoreInst>(I);
    Value *Addr = getLoadStorePointerOperand(I);
    if (Value *C = Rebuilt.lookup(Addr))
      Addr = C;
    const int Idx = getMemoryAccessFuncIndex(getLoadStoreType(I), Addr, DL);
    // Member j at bits [4j+3:4j]: log2 of the size, and bit 2 for a read. A
    // 16-byte access (4) would read as a 1-byte read; planBatches keeps it out.
    assert(Idx >= 0 && Idx <= 3 && "a batch member is 1, 2, 4 or 8 bytes");
    Kinds |= uint64_t(Idx | (IsWrite ? 0 : 4)) << (4 * J);
    Addrs.push_back(Addr);
    // The _pm entries under -tsan-preserve-most-entries.
    Slow.push_back(IsWrite ? TsanWrite[Idx] : TsanRead[Idx]);
    if (IsWrite)
      NumInstrumentedWrites++;
    else
      NumInstrumentedReads++;
  }
  // The runtime has an entry of its own for the most common signatures; it
  // takes the addresses alone. Others go through the generic entry.
  CallInst *Miss = nullptr;
  std::string Sig;
  for (Instruction *I : B.Members)
    Sig += (isa<StoreInst>(I) ? "w" : "r") +
           utostr(DL.getTypeStoreSize(getLoadStoreType(I)).getFixedValue());
  if (is_contained(kSpecialisedBatchSignatures, StringRef(Sig))) {
    SmallVector<Type *, kMaxBatch> Params(K, IRB.getPtrTy());
    FunctionCallee FC = F.getParent()->getOrInsertFunction(
        "__tsan_check_batch_" + Sig,
        FunctionType::get(IRB.getInt32Ty(), Params, /*isVarArg=*/false),
        AttributeList().addFnAttribute(Ctx, Attribute::NoUnwind));
    if (auto *Fn = dyn_cast<Function>(FC.getCallee())) {
      Fn->setCallingConv(CallingConv::PreserveMost);
      Fn->addFnAttr(Attribute::NonLazyBind);
    }
    Miss = IRB.CreateCall(FC, Addrs, "tsan.batch");
  } else {
    SmallVector<Value *, kMaxBatch + 1> Args = {IRB.getInt64(Kinds)};
    Args.append(Addrs.begin(), Addrs.end());
    Miss = IRB.CreateCall(TsanCheckBatch[K], Args, "tsan.batch");
  }
  Miss->setCallingConv(CallingConv::PreserveMost);

  // From the first member that missed, the ordinary entries in order, each
  // at its own member's source location, so that reports and traces name the
  // access as they do today. All hitting (k) is the likely case.
  BasicBlock *Head = InsertPt->getParent();
  BasicBlock *Cont = SplitBlock(Head, InsertPt);
  Head->getTerminator()->eraseFromParent();
  SmallVector<BasicBlock *, kMaxBatch> Steps;
  for (unsigned J = 0; J < K; ++J)
    Steps.push_back(BasicBlock::Create(Ctx, "tsan.batch.miss", &F, Cont));
  for (unsigned J = 0; J < K; ++J) {
    IRBuilder<> SB(Steps[J]);
    SB.SetCurrentDebugLocation(B.Members[J]->getDebugLoc());
    if (!SB.getCurrentDebugLocation())
      InstrumentationIRBuilder::ensureDebugInfo(SB, F);
    createAccessCall(SB, Slow[J], Addrs[J]); // the _pm entry's convention
    SB.CreateBr(J + 1 < K ? Steps[J + 1] : Cont);
  }
  // Only k means "all hit"; anything the entry should never return fails
  // closed, into the ordinary checks of every member.
  IRBuilder<> HB(Head);
  HB.SetCurrentDebugLocation(Miss->getDebugLoc());
  SmallVector<uint32_t, kMaxBatch + 1> Weights(K, 1); // default, cases 1..k-1
  Weights.push_back(1u << 20);                         // case k
  SwitchInst *SW = HB.CreateSwitch(Miss, Steps[0], K,
                                   MDBuilder(Ctx).createBranchWeights(Weights));
  for (unsigned J = 1; J < K; ++J)
    SW->addCase(HB.getInt32(J), Steps[J]);
  SW->addCase(HB.getInt32(K), Cont);
  NumBatches++;
}

bool ThreadSanitizer::instrumentLoadOrStore(const InstructionInfo &II,
                                            const DataLayout &DL) {
  InstrumentationIRBuilder IRB(II.Inst);
  const bool IsWrite = isa<StoreInst>(*II.Inst);
  Value *Addr = IsWrite ? cast<StoreInst>(II.Inst)->getPointerOperand()
                        : cast<LoadInst>(II.Inst)->getPointerOperand();
  Type *OrigTy = getLoadStoreType(II.Inst);

  // swifterror memory addresses are mem2reg promoted by instruction selection.
  // As such they cannot have regular uses like an instrumentation function and
  // it makes no sense to track them as memory.
  if (Addr->isSwiftError())
    return false;

  int Idx = getMemoryAccessFuncIndex(OrigTy, Addr, DL);
  if (Idx < 0)
    return false;
  if (II.MergedSize) {
    // A widened call (mergeAdjacentAccesses): the group's run is aligned to
    // its size, so the aligned entry point checks exactly its bytes.
    Idx = countr_zero(II.MergedSize);
  }
  if (IsWrite && isVtableAccess(II.Inst)) {
    LLVM_DEBUG(dbgs() << "  VPTR : " << *II.Inst << "\n");
    Value *StoredValue = cast<StoreInst>(II.Inst)->getValueOperand();
    // StoredValue may be a vector type if we are storing several vptrs at once.
    // In this case, just take the first element of the vector since this is
    // enough to find vptr races.
    if (isa<VectorType>(StoredValue->getType()))
      StoredValue = IRB.CreateExtractElement(
          StoredValue, ConstantInt::get(IRB.getInt32Ty(), 0));
    if (StoredValue->getType()->isIntegerTy())
      StoredValue = IRB.CreateIntToPtr(StoredValue, IRB.getPtrTy());
    // Call TsanVptrUpdate.
    IRB.CreateCall(TsanVptrUpdate, {Addr, StoredValue});
    NumInstrumentedVtableWrites++;
    return true;
  }
  if (!IsWrite && isVtableAccess(II.Inst)) {
    IRB.CreateCall(TsanVptrLoad, Addr);
    NumInstrumentedVtableReads++;
    return true;
  }

  const Align Alignment = IsWrite ? cast<StoreInst>(II.Inst)->getAlign()
                                  : cast<LoadInst>(II.Inst)->getAlign();
  const bool IsCompoundRW =
      ClCompoundReadBeforeWrite && (II.Flags & InstructionInfo::kCompoundRW);
  const bool IsVolatile = ClDistinguishVolatile &&
                          (IsWrite ? cast<StoreInst>(II.Inst)->isVolatile()
                                   : cast<LoadInst>(II.Inst)->isVolatile());
  assert((!IsVolatile || !IsCompoundRW) && "Compound volatile invalid!");

  const uint32_t TypeSize = DL.getTypeStoreSizeInBits(OrigTy);
  FunctionCallee OnAccessFunc = nullptr;
  if (II.MergedSize) {
    OnAccessFunc = IsWrite ? TsanWrite[Idx] : TsanRead[Idx];
  } else if (Alignment >= Align(8) ||
             (Alignment.value() % (TypeSize / 8)) == 0) {
    if (IsCompoundRW)
      OnAccessFunc = TsanCompoundRW[Idx];
    else if (IsVolatile)
      OnAccessFunc = IsWrite ? TsanVolatileWrite[Idx] : TsanVolatileRead[Idx];
    else
      OnAccessFunc = IsWrite ? TsanWrite[Idx] : TsanRead[Idx];
  } else {
    if (IsCompoundRW)
      OnAccessFunc = TsanUnalignedCompoundRW[Idx];
    else if (IsVolatile)
      OnAccessFunc = IsWrite ? TsanUnalignedVolatileWrite[Idx]
                             : TsanUnalignedVolatileRead[Idx];
    else
      OnAccessFunc = IsWrite ? TsanUnalignedWrite[Idx] : TsanUnalignedRead[Idx];
  }

  if (ThreadCountGuard) {
    // Fast path: skip the call into TSan while the program has one thread.
    //
    // The counter is one global word shared by every thread, so loading it
    // before every access puts every thread on the same cache line for the
    // whole run. The load is therefore shared across a run of accesses that
    // cannot observe the count change: only a call can create or join a
    // thread, so within a call-free run the value is fixed. Runs are computed
    // before any splitting, and the leader's condition dominates the rest of
    // its run because a split leaves the tail dominated by the block the
    // condition was computed in.
    const auto LeaderIt = MTCondLeader.find(II.Inst);
    Instruction *Leader = LeaderIt != MTCondLeader.end() ? LeaderIt->second
                                                         : II.Inst;
    Value *DoCheck = nullptr;
    if (const auto It = MTCondValue.find(Leader); It != MTCondValue.end())
      DoCheck = It->second;
    else {
      DoCheck = checkActiveThreadCount(IRB, *II.Inst->getModule());
      MTCondValue[Leader] = DoCheck;
    }

    Instruction *ThenTerm = nullptr;
    Instruction *ElseTerm = nullptr;
    SplitBlockAndInsertIfThenElse(DoCheck, II.Inst, &ThenTerm, &ElseTerm);
    IRB.SetInsertPoint(ThenTerm);
    NumGuardedByThreadCount++;
  }
  if (const auto PIt = EvConfPoint.find(II.Inst); PIt != EvConfPoint.end()) {
    // Event-loop confinement: check only while the guard says a hand-off
    // path may be active. Read at the access, or once ahead of its call-free
    // loop (the point dominates the access).
    Value *CheckNow = nullptr;
    if (PIt->second == II.Inst) {
      CheckNow = evconfCheckNow(IRB, *II.Inst->getModule());
    } else if (const auto VIt = EvConfValue.find(PIt->second);
               VIt != EvConfValue.end()) {
      CheckNow = VIt->second;
    } else {
      InstrumentationIRBuilder PB(PIt->second);
      CheckNow = evconfCheckNow(PB, *II.Inst->getModule());
      EvConfValue[PIt->second] = CheckNow;
    }
    Instruction *ThenTerm = SplitBlockAndInsertIfThen(
        CheckNow, &*IRB.GetInsertPoint(), false,
        MDBuilder(II.Inst->getContext()).createUnlikelyBranchWeights());
    IRB.SetInsertPoint(ThenTerm);
    // Named so that tests and the census can find the covered accesses.
    II.Inst->setMetadata("tsan.evconf", MDNode::get(II.Inst->getContext(), {}));
    NumEvConfGuarded++;
  }
  if (II.MergedSize && II.MergedLo)
    Addr = IRB.CreateConstGEP1_64(IRB.getInt8Ty(), II.MergedBase, II.MergedLo);
  else if (II.MergedSize)
    Addr = II.MergedBase;
  // N1's inline test is for a plain aligned access of its own size and
  // address: not a merged check, and not a loop-guarded one, whose call
  // is already the guard's rare path.
  const bool Plain = !IsCompoundRW && !IsVolatile && !II.MergedSize &&
                     (Alignment >= Align(8) ||
                      (Alignment.value() % (TypeSize / 8)) == 0);
  // Counted to decide whether inlining merged checks would pay.
  if (II.MergedSize && II.MergedSize <= 8 && !IsCompoundRW && !IsVolatile &&
      InlineHitTestTarget && ClInlineHitTest &&
      (!ClInlineHitTestMaxLoop || InlineHitTestSites.contains(II.Inst)))
    NumMergedNotInlined++;
  if (const auto It = LoopGuardFlag.find(II.Inst); It != LoopGuardFlag.end()) {
    // Checked already in this run of the loop, with nothing since that may
    // synchronize and no shadow record dropped by the runtime since: the
    // thread is in the same epoch, and TSan would find its own earlier access
    // in the shadow and return. Check only otherwise, and remember the token.
    Module &Mod = *II.Inst->getModule();
    auto *GenVar = cast<GlobalVariable>(
        Mod.getOrInsertGlobal("__tsan_shadow_generation", IRB.getInt64Ty()));
    Value *Gen = IRB.getInt64(0);
    if (ClLoopGuardUnsoundControl != LoopGuardControl::NoGen) {
      // Acquire: once the new value is seen, so is the shadow the runtime
      // dropped before bumping it. Volatile: re-read in every iteration.
      LoadInst *GenLoad =
          IRB.CreateAlignedLoad(IRB.getInt64Ty(), GenVar, Align(8),
                                /*isVolatile=*/true, "tsan.lg.gen");
      GenLoad->setAtomic(AtomicOrdering::Acquire);
      Gen = GenLoad;
    }
    Value *SyncsNow = IRB.CreateAdd(
        IRB.CreateLoad(IRB.getInt64Ty(), It->second.Syncs), IRB.getInt64(1));
    Value *Stale = IRB.CreateOr(
        IRB.CreateICmpNE(IRB.CreateLoad(IRB.getInt64Ty(), It->second.SeenSyncs),
                         SyncsNow),
        IRB.CreateICmpNE(IRB.CreateLoad(IRB.getInt64Ty(), It->second.SeenGen),
                         Gen),
        "tsan.lg.stale");
    // Checking is the rare path in the loops this is for.
    Instruction *ThenTerm = SplitBlockAndInsertIfThen(
        Stale, II.Inst, false,
        MDBuilder(II.Inst->getContext()).createUnlikelyBranchWeights());
    IRB.SetInsertPoint(ThenTerm);
    createAccessCall(IRB, OnAccessFunc, Addr);
    IRB.CreateStore(SyncsNow, It->second.SeenSyncs);
    IRB.CreateStore(Gen, It->second.SeenGen);
    NumLoopGuarded++;
  } else {
    const bool Verified = II.Flags & InstructionInfo::kDEVerified;
    emitCheck(IRB, II.Inst, Verified, OnAccessFunc, Addr, Idx, IsWrite,
              Plain, Verified ? II.VerifiedHoist : nullptr);
  }

  if (IsCompoundRW || IsWrite)
    NumInstrumentedWrites++;
  if (IsCompoundRW || !IsWrite)
    NumInstrumentedReads++;
  return true;
}

static ConstantInt *createOrdering(IRBuilder<> *IRB, AtomicOrdering ord) {
  uint32_t v = 0;
  switch (ord) {
    case AtomicOrdering::NotAtomic:
      llvm_unreachable("unexpected atomic ordering!");
    case AtomicOrdering::Unordered:              [[fallthrough]];
    case AtomicOrdering::Monotonic:              v = 0; break;
    // Not specified yet:
    // case AtomicOrdering::Consume:                v = 1; break;
    case AtomicOrdering::Acquire:                v = 2; break;
    case AtomicOrdering::Release:                v = 3; break;
    case AtomicOrdering::AcquireRelease:         v = 4; break;
    case AtomicOrdering::SequentiallyConsistent: v = 5; break;
  }
  return IRB->getInt32(v);
}

void ThreadSanitizer::disableInterceptorForInstr(
    Instruction *I, InstrumentationIRBuilder &IRB) {
  // Save and restore rather than forcing the flag back on afterwards: the
  // guarded call may sit inside a region where interceptors were already
  // disabled, and storing true would re-arm them early.
  Value *Saved = IRB.CreateLoad(IRB.getInt1Ty(), InterceptorEnabled,
                                "tsan.interceptors.saved");
  IRB.CreateStore(IRB.getInt1(false), InterceptorEnabled);
  IRB.SetInsertPoint(++BasicBlock::iterator(I));
  IRB.CreateStore(Saved, InterceptorEnabled);
}

/// Whether the interceptor for a memory or string call on \p Ptr must stay
/// on. The same rule as for an ordinary access under the sound
/// flow-sensitive escape analysis: the object may not have escaped on any
/// path to here, and no escape may be reachable afterwards (release-like
/// ones only under -tsan-ea-trust-first-receiver) -- a memcpy into a local
/// that is later handed to an opaque call is exactly the case the runtime
/// must see.
static bool
isPointerEscaped(Value *Ptr, Instruction *I, const TargetLibraryInfo &TLI,
                 EscapeAnalysisGlobalInfo *EAIGlobal, LockOwnershipInfo *LOI) {
  if (!EAIGlobal)
    return true;
  EscReasonTy EscReason;
  if (EAIGlobal->isEscapedUndrlObjOrPointee(Ptr, TLI, I->getParent(),
                                            EscReason))
    return true;
  EscReasonTy AnywhereReason;
  if (!EAIGlobal->isEscapedUndrlObjOrPointeeAnywhere(Ptr, TLI, I->getFunction(),
                                                     AnywhereReason))
    return false;
  const LaterEscapes LE = collectLaterEscapes(I, Ptr, TLI, LOI);
  const bool Volatile =
      (AnywhereReason & EscReasonTy(EscapeAnalysisInfo::VOLATILE)).any();
  return LE.ArgObject || Volatile || !LE.noUnorderedPublication();
}

bool ThreadSanitizer::instrumentInterceptedCalls(
    CallInst *CI, const TargetLibraryInfo &TLI,
    EscapeAnalysisGlobalInfo *EAIGlobal) {
  // Check which intercepted function is being called
  // LLVM_DEBUG(dbgs() << "Check " << *CI << "\n");

  Function *Callee = CI->getCalledFunction();
  // The toggle clears InterceptorEnabled before the call and restores it in
  // the instruction after. A call that unwinds never reaches that
  // instruction and leaves the thread's interceptors off for good, losing
  // every later intercepted access; only a call that cannot unwind may be
  // guarded.
  if (!CI->doesNotThrow())
    return true;
  bool ArePointersEscaped = true;

  // Check if pointers passed to the function escape
  if (Callee->getName() == "strcmp" || Callee->getName() == "memchr") {
    if (!isPointerEscaped(CI->getArgOperand(0), CI, TLI, EAIGlobal, CurLOI) &&
        !isPointerEscaped(CI->getArgOperand(1), CI, TLI, EAIGlobal, CurLOI)) {
      ArePointersEscaped = false;
    }
  } else if (Callee->getName() == "strlen") {
    if (!isPointerEscaped(CI->getArgOperand(0), CI, TLI, EAIGlobal, CurLOI))
      ArePointersEscaped = false;
  }

  // If none of the arguments escape, disable the interceptor
  if (!ArePointersEscaped) {
    LLVM_DEBUG(dbgs() << "Call does not escape any pointers\n");
    InstrumentationIRBuilder IRB(CI);
    disableInterceptorForInstr(CI, IRB);
    NumMemIntrinsicsInterceptorSkipped++;
    return true;
  }
  return true;
}

// So, we either need to ensure the intrinsic is not inlined, or instrument it.
// We do not instrument memset/memmove/memcpy intrinsics (too complicated),
// instead we simply replace them with regular function calls, which are then
// intercepted by the run-time.
// Since tsan is running after everyone else, the calls should not be
// replaced back with intrinsics. If that becomes wrong at some point,
// we will need to call e.g. __tsan_memset to avoid the intrinsics.
bool ThreadSanitizer::instrumentMemIntrinsic(
    Instruction *I, const TargetLibraryInfo &TLI,
    EscapeAnalysisGlobalInfo *EAIGlobal) {
  InstrumentationIRBuilder IRB(I);
  LLVM_DEBUG(dbgs() << "Instrumenting MemIntrinsic: " << *I << "\n");

  if (MemSetInst *M = dyn_cast<MemSetInst>(I)) {
    Value *Cast1 =
        IRB.CreateIntCast(M->getArgOperand(1), IRB.getInt32Ty(), false);
    Value *Cast2 = IRB.CreateIntCast(M->getArgOperand(2), IntptrTy, false);

    // Check if pointer is not escape
    if (!isPointerEscaped(M->getArgOperand(0), I, TLI, EAIGlobal, CurLOI)) {
      LLVM_DEBUG(dbgs() << "MemIntrinsic does not escape any pointers\n");
      disableInterceptorForInstr(I, IRB);
      NumMemIntrinsicsInterceptorSkipped++;
      // The toggle is IR the pass added; report it as such.
      return true;
    }
    LLVM_DEBUG(dbgs() << "MemIntrinsic escapes pointers\n");

    IRB.CreateCall(
        MemsetFn,
        {M->getArgOperand(0),
         Cast1,
         Cast2});
    I->eraseFromParent();
    // The intrinsic was replaced by an intercepted call, so the function does
    // now carry instrumentation. Reporting false here left functions whose
    // only instrumentation was a memory intrinsic without
    // __tsan_func_entry/__tsan_func_exit, dropping their frame from every race
    // report raised inside the interceptor.
    return true;
  } else if (MemTransferInst *M = dyn_cast<MemTransferInst>(I)) {
 
    // Check if pointers are not escape
    if (!isPointerEscaped(M->getArgOperand(0), I, TLI, EAIGlobal, CurLOI) &&
        !isPointerEscaped(M->getArgOperand(1), I, TLI, EAIGlobal, CurLOI)) {
      disableInterceptorForInstr(I, IRB);
      NumMemIntrinsicsInterceptorSkipped++;
      // The toggle is IR the pass added; report it as such.
      return true;
    }

    IRB.CreateCall(
        isa<MemCpyInst>(M) ? MemcpyFn : MemmoveFn,
        {M->getArgOperand(0),
         M->getArgOperand(1),
         IRB.CreateIntCast(M->getArgOperand(2), IntptrTy, false)});
    I->eraseFromParent();
    return true;
  }
  return false;
}

// Both llvm and ThreadSanitizer atomic operations are based on C++11/C1x
// standards.  For background see C++11 standard.  A slightly older, publicly
// available draft of the standard (not entirely up-to-date, but close enough
// for casual browsing) is available here:
// http://www.open-std.org/jtc1/sc22/wg21/docs/papers/2011/n3242.pdf
// The following page contains more background information:
// http://www.hpl.hp.com/personal/Hans_Boehm/c++mm/

bool ThreadSanitizer::instrumentAtomic(Instruction *I, const DataLayout &DL) {
  InstrumentationIRBuilder IRB(I);
  if (LoadInst *LI = dyn_cast<LoadInst>(I)) {
    Value *Addr = LI->getPointerOperand();
    Type *OrigTy = LI->getType();
    int Idx = getMemoryAccessFuncIndex(OrigTy, Addr, DL);
    if (Idx < 0)
      return false;
    Value *Args[] = {Addr,
                     createOrdering(&IRB, LI->getOrdering())};
    Value *C = IRB.CreateCall(TsanAtomicLoad[Idx], Args);
    Value *Cast = IRB.CreateBitOrPointerCast(C, OrigTy);
    I->replaceAllUsesWith(Cast);
  } else if (StoreInst *SI = dyn_cast<StoreInst>(I)) {
    Value *Addr = SI->getPointerOperand();
    int Idx =
        getMemoryAccessFuncIndex(SI->getValueOperand()->getType(), Addr, DL);
    if (Idx < 0)
      return false;
    const unsigned ByteSize = 1U << Idx;
    const unsigned BitSize = ByteSize * 8;
    Type *Ty = Type::getIntNTy(IRB.getContext(), BitSize);
    Value *Args[] = {Addr,
                     IRB.CreateBitOrPointerCast(SI->getValueOperand(), Ty),
                     createOrdering(&IRB, SI->getOrdering())};
    IRB.CreateCall(TsanAtomicStore[Idx], Args);
    SI->eraseFromParent();
  } else if (AtomicRMWInst *RMWI = dyn_cast<AtomicRMWInst>(I)) {
    Value *Addr = RMWI->getPointerOperand();
    int Idx =
        getMemoryAccessFuncIndex(RMWI->getValOperand()->getType(), Addr, DL);
    if (Idx < 0)
      return false;
    FunctionCallee F = TsanAtomicRMW[RMWI->getOperation()][Idx];
    if (!F)
      return false;
    const unsigned ByteSize = 1U << Idx;
    const unsigned BitSize = ByteSize * 8;
    Type *Ty = Type::getIntNTy(IRB.getContext(), BitSize);
    Value *Val = RMWI->getValOperand();
    Value *Args[] = {Addr, IRB.CreateBitOrPointerCast(Val, Ty),
                     createOrdering(&IRB, RMWI->getOrdering())};
    Value *C = IRB.CreateCall(F, Args);
    I->replaceAllUsesWith(IRB.CreateBitOrPointerCast(C, Val->getType()));
    I->eraseFromParent();
  } else if (AtomicCmpXchgInst *CASI = dyn_cast<AtomicCmpXchgInst>(I)) {
    Value *Addr = CASI->getPointerOperand();
    Type *OrigOldValTy = CASI->getNewValOperand()->getType();
    int Idx = getMemoryAccessFuncIndex(OrigOldValTy, Addr, DL);
    if (Idx < 0)
      return false;
    const unsigned ByteSize = 1U << Idx;
    const unsigned BitSize = ByteSize * 8;
    Type *Ty = Type::getIntNTy(IRB.getContext(), BitSize);
    Value *CmpOperand =
      IRB.CreateBitOrPointerCast(CASI->getCompareOperand(), Ty);
    Value *NewOperand =
      IRB.CreateBitOrPointerCast(CASI->getNewValOperand(), Ty);
    Value *Args[] = {Addr,
                     CmpOperand,
                     NewOperand,
                     createOrdering(&IRB, CASI->getSuccessOrdering()),
                     createOrdering(&IRB, CASI->getFailureOrdering())};
    CallInst *C = IRB.CreateCall(TsanAtomicCAS[Idx], Args);
    Value *Success = IRB.CreateICmpEQ(C, CmpOperand);
    Value *OldVal = C;
    if (Ty != OrigOldValTy) {
      // The value is a pointer, so we need to cast the return value.
      OldVal = IRB.CreateIntToPtr(C, OrigOldValTy);
    }

    Value *Res =
      IRB.CreateInsertValue(PoisonValue::get(CASI->getType()), OldVal, 0);
    Res = IRB.CreateInsertValue(Res, Success, 1);

    I->replaceAllUsesWith(Res);
    I->eraseFromParent();
  } else if (FenceInst *FI = dyn_cast<FenceInst>(I)) {
    Value *Args[] = {createOrdering(&IRB, FI->getOrdering())};
    FunctionCallee F = FI->getSyncScopeID() == SyncScope::SingleThread
                           ? TsanAtomicSignalFence
                           : TsanAtomicThreadFence;
    IRB.CreateCall(F, Args);
    FI->eraseFromParent();
  }
  return true;
}

int ThreadSanitizer::getMemoryAccessFuncIndex(Type *OrigTy, Value *Addr,
                                              const DataLayout &DL) {
  assert(OrigTy->isSized());
  if (OrigTy->isScalableTy()) {
    // FIXME: support vscale.
    return -1;
  }
  uint32_t TypeSize = DL.getTypeStoreSizeInBits(OrigTy);
  if (TypeSize != 8  && TypeSize != 16 &&
      TypeSize != 32 && TypeSize != 64 && TypeSize != 128) {
    NumAccessesWithBadSize++;
    // Ignore all unusual sizes.
    return -1;
  }
  size_t Idx = llvm::countr_zero(TypeSize / 8);
  assert(Idx < kNumberOfAccessSizes);
  return Idx;
}

//===----------------------------------------------------------------------===//
// Sync-free analysis (needed by eliminateDominatingInstr)
//===----------------------------------------------------------------------===//

/// SyncFreeInfo analyzes whether functions are "sync-free" - meaning they have
/// no operations that could cause synchronization between threads. This
/// includes:
/// - No explicit synchronization operations (locks, memory fences etc)
/// - No atomic operations, except relaxed ones with
///   -tsan-de-relaxed-atomic-nosync
/// - No calls to functions that are not sync-free
/// This analysis works on the whole module by traversing the call graph
/// bottom-up. Results are used to optimize instrumentation by skipping thread
/// checks in sync-free code.
///
/// @param M_ The LLVM module to analyze
/// @param CG_ The call graph for the module
SyncFreeInfo::SyncFreeInfo(Module &M_, CallGraph &CG_,
                           AnalysisManager<Function> &AM_)
    : M(M_), CG(CG_), AM(AM_) {
  findFunsContainsLoops();
  LLVM_DEBUG(dbgs() << "\n-----------------------------------------------\n"
                    << "=== Starting sync-free analysis ===\n"
                    << "Module: " << M.getName() << "\n";);

  // A function we have a body for starts out assumed sync-free and is proven
  // dangerous below. A declaration has no body to prove anything from: it is
  // defined in another translation unit and may lock, unlock or spawn threads,
  // so it stays dangerous. Initializing declarations to false made every call
  // to an invisible external function look synchronization-free, which let
  // dominance elimination remove instrumentation across it.
  // Pessimistic until an SCC is proven: a lookup of a function whose SCC has
  // not been processed reads as "synchronizes". Bottom-up SCC order means
  // callees are settled before callers, so only a cycle sees the optimistic
  // per-SCC reset below, which is the standard SCC fixpoint.
  for (const Function &F : M)
    IsFuncDangerousGlobal[&F] = true;

  // Analyze strongly connected components (SCCs) of the call graph in reverse
  // topological order. This ensures we process callees before their callers:
  // 1. Start from leaf functions (SCCs with no outgoing edges)
  // 2. Mark functions as dangerous if they contain sync operations
  // 3. Propagate results up through caller-callee relationships
  // 4. Handle recursive calls by processing SCCs as a unit until fixpoint
  for (auto SCCI = scc_begin(&CG); !SCCI.isAtEnd(); ++SCCI) {
    const auto &CurrentSCC = *SCCI;

    // Init by non-dangerous
    for (const CallGraphNode *CGNode : CurrentSCC) {
      const Function *F = CGNode->getFunction();
      if (!F || F->isDeclaration())
        continue;
      IsFuncDangerousGlobal[F] = false;
    }

    // Check if any function in the SCC calls contains an intrinsically
    // dangerous instruction.
    // do {
    // IsFuncDangerousSCCOld = IsFuncDangerousGlobal;
    bool AnySCCFuncDangerous = false;
    for (const CallGraphNode *CGNode : CurrentSCC) {
      Function *F = CGNode->getFunction();
      if (!F || F->isDeclaration())
        continue;
      LLVM_DEBUG(dbgs() << "\nChecking function: " << F->getName() << "\n");

      // If it's not sync-free already, it will never become sync-free
      if (const auto It = IsFuncDangerousGlobal.find(F);
          It != IsFuncDangerousGlobal.end() && It->second)
        continue;

      for (const Instruction &I : instructions(F)) {
        LLVM_DEBUG(dbgs() << "Checking instruction: " << I << "\n");
        // Check if it's a call, and we already know the status of the callee
        if (const auto *CB = dyn_cast<CallBase>(&I)) {
          if (const Function *Callee = CB->getCalledFunction()) {
            // First check in FuncsInSSCMap (current SCC). A member the linker
            // may replace is not skipped: its body here need not be what
            // runs, and isInstrDangerous below says so (shapes 40 and 44).
            if (!Callee->isInterposable() &&
                std::any_of(CurrentSCC.begin(), CurrentSCC.end(),
                            [&Callee](const CallGraphNode *CGN) {
                              return CGN->getFunction() == Callee;
                            }))
              continue;

            // If not in the current SCC, check global IsFuncDangerousMap.
            // A declaration reads as dangerous there, which the check below
            // would refine: the library table, the intrinsic properties and
            // the nosync attribute answer for functions without a body.
            const bool JudgeBelow = ClSFIJudgeCalls && Callee->isDeclaration();
            if (const auto It = IsFuncDangerousGlobal.find(Callee);
                !JudgeBelow && It != IsFuncDangerousGlobal.end() &&
                It->second) {
              AnySCCFuncDangerous = true;
              break;
            }
          }
        }

        if (ThreadSanitizer::isInstrDangerous(
                &I, AM.getResult<TargetLibraryAnalysis>(*F), this)) {
          AnySCCFuncDangerous = true;
          break;
        }
      }
    }

    // Whether a body the linker may replace is reachable from this SCC
    // through direct calls -- a member itself, or a callee's body or what it
    // reaches. Calls into the SCC are covered by the members.
    bool ReachesReplaceable = false;
    for (const CallGraphNode *CGNode : CurrentSCC) {
      const Function *F = CGNode->getFunction();
      if (!F || F->isDeclaration())
        continue;
      ReachesReplaceable |= F->isInterposable();
      for (const Instruction &I : instructions(F))
        if (const auto *CB = dyn_cast<CallBase>(&I))
          if (const Function *Callee = CB->getCalledFunction();
              Callee && !Callee->isDeclaration())
            ReachesReplaceable |= Callee->isInterposable() ||
                                  mayReachReplaceableBody(Callee);
    }
    if (ReachesReplaceable)
      for (const CallGraphNode *CGNode : CurrentSCC)
        if (const Function *F = CGNode->getFunction();
            F && !F->isDeclaration())
          ReachesReplaceableBody.insert(F);

    // If any function in SCC is dangerous, mark all functions in SCC as
    // dangerous
    if (AnySCCFuncDangerous) {
      for (const CallGraphNode *CGNode : CurrentSCC) {
        const Function *F = CGNode->getFunction();
        if (!F || F->isDeclaration())
          continue;
        IsFuncDangerousGlobal[F] = true;
      }
    }

    // -tsan-sfi-directional: which ways the SCC may synchronize, the union
    // over its members' instructions as the scan between two accesses
    // classifies them. Every member may reach every other, so they share it;
    // calls within the SCC add nothing a body does not already contribute.
    if (ClSFIDirectional && AnySCCFuncDangerous) {
      unsigned Effect = ThreadSanitizer::SYNC_NONE;
      for (const CallGraphNode *CGNode : CurrentSCC) {
        Function *F = CGNode->getFunction();
        if (!F || F->isDeclaration())
          continue;
        const TargetLibraryInfo &TLI = AM.getResult<TargetLibraryAnalysis>(*F);
        for (const Instruction &I : instructions(F)) {
          if (const auto *CB = dyn_cast<CallBase>(&I)) {
            const Function *Callee = CB->getCalledFunction();
            // As above, a member the linker may replace is asked about.
            if (Callee && !Callee->isInterposable() &&
                std::any_of(CurrentSCC.begin(), CurrentSCC.end(),
                            [&Callee](const CallGraphNode *CGN) {
                              return CGN->getFunction() == Callee;
                            }))
              continue;
            // Without -tsan-sfi-judge-calls a declaration is dangerous in the
            // summary whatever it is, and so it stays here.
            if (Callee && Callee->isDeclaration() && !ClSFIJudgeCalls) {
              Effect |= ThreadSanitizer::SYNC_UNKNOWN;
              continue;
            }
          }
          Effect |= ThreadSanitizer::classifySyncEffect(&I, TLI, this) &
                    (ThreadSanitizer::SYNC_ACQUIRE |
                     ThreadSanitizer::SYNC_RELEASE |
                     ThreadSanitizer::SYNC_UNKNOWN);
        }
      }
      for (const CallGraphNode *CGNode : CurrentSCC)
        if (const Function *F = CGNode->getFunction();
            F && !F->isDeclaration())
          SyncEffect[F] = Effect;
    }
  }

  LLVM_DEBUG(dbgs() << "\n=== Completed sync-free analysis ===\n";
             dbgs() << "\nResults of sync-free analysis:\n";
             for (const auto &Pair : IsFuncDangerousGlobal)
               // if (!Pair.first->isDeclaration())
               dbgs() << "Function " << Pair.first->getName() << ": "
                      << (Pair.second ? "contains sync operations"
                                      : "is sync-free")
                      << "\n";
             dbgs()
             << "-----------------------------------------------\n\n";);
}

unsigned SyncFreeInfo::getSyncEffect(const Function *F) const {
  if (isSyncFree(F))
    return ThreadSanitizer::SYNC_NONE;
  const auto It = SyncEffect.find(F);
  return It != SyncEffect.end() ? It->second : ThreadSanitizer::SYNC_UNKNOWN;
}

void SyncFreeInfo::findFunsContainsLoops() {
  // As above: without a body we cannot claim the function terminates, so treat
  // a declaration as if it looped.
  for (const Function &F : M)
    IsFuncContainsLoops[&F] = true;

  // Analyze strongly connected components (SCCs) of the call graph in reverse
  // topological order. This ensures we process callees before their callers:
  // 1. Start from leaf functions (SCCs with no outgoing edges)
  // 2. Mark functions as dangerous if they contain sync operations
  // 3. Propagate results up through caller-callee relationships
  // 4. Handle recursive calls by processing SCCs as a unit until fixpoint
  for (auto SCCI = scc_begin(&CG); !SCCI.isAtEnd(); ++SCCI) {
    const auto &CurrentSCC = *SCCI;

    // Init by non-dangerous
    for (const CallGraphNode *CGNode : CurrentSCC) {
      const Function *F = CGNode->getFunction();
      if (!F || F->isDeclaration())
        continue;
      IsFuncContainsLoops[F] = false;
    }

    // Check if any function in the SCC calls contains an intrinsically
    // dangerous instruction.
    // do {
    // IsFuncDangerousSCCOld = IsFuncDangerousGlobal;
    //
    // A cycle in the call graph is recursion, which need not end any more
    // than a loop need -- with tail calls it does not even run out of stack.
    // That is why calls within the SCC are not looked at below.
    bool AnySCCFuncContainsLoop = SCCI.hasCycle();
    for (const CallGraphNode *CGNode : CurrentSCC) {
      if (AnySCCFuncContainsLoop)
        break;
      Function *F = CGNode->getFunction();
      if (!F || F->isDeclaration())
        continue;
      LLVM_DEBUG(dbgs() << "\nChecking function: " << F->getName() << "\n");
      const LoopInfo &LI = AM.getResult<LoopAnalysis>(*F);

      // If it's not sync-free already, it will never become sync-free
      if (const auto It = IsFuncContainsLoops.find(F);
          It != IsFuncContainsLoops.end() && It->second)
        continue;

      // LoopInfo describes natural loops only. A cycle with more than one
      // entry is invisible to it, and nothing here can tell whether it ends
      // (the callee's side of what scanPaths checks for its own function).
      ReversePostOrderTraversal<const Function *> RPOT(F);
      if (!LI.empty() || containsIrreducibleCFG<const BasicBlock *>(RPOT, LI)) {
        AnySCCFuncContainsLoop = true;
        break;
      }

      for (const Instruction &I : instructions(F)) {
        LLVM_DEBUG(dbgs() << "Checking instruction: " << I << "\n");
        const auto *CB = dyn_cast<CallBase>(&I);
        if (!CB)
          continue;
        // A call through a pointer, or into inline assembly, may reach code
        // that never returns.
        const Function *Callee = CB->getCalledFunction();
        if (!Callee) {
          AnySCCFuncContainsLoop = true;
          break;
        }

        // Nor does a definition the linker may replace say how the code that
        // runs behaves (shape 40).
        if (!Callee->isDeclaration() && Callee->isInterposable()) {
          AnySCCFuncContainsLoop = true;
          break;
        }

        // Recursion was settled above.
        if (std::any_of(CurrentSCC.begin(), CurrentSCC.end(),
                        [&Callee](const CallGraphNode *CGN) {
                          return CGN->getFunction() == Callee;
                        }))
          continue;

        // A call that it or its callee says will return does, as the scan
        // between two accesses takes it; without this every function that
        // calls a declaration -- an intrinsic, strlen -- counted as looping.
        if (ClSFIJudgeCalls && CB->hasFnAttr(Attribute::WillReturn))
          continue;

        // A lock or unlock declaration is taken to return, as the scan takes
        // it at a direct call: a lock that blocks forever is a deadlock.
        if (ClSFIDirectional && Callee->isDeclaration() &&
            (TargetLibraryInfo::isLockAcquireFunction(*Callee) ||
             TargetLibraryInfo::isLockReleaseFunction(*Callee)))
          continue;

        // If not in the current SCC, check global IsFuncDangerousMap
        if (const auto It = IsFuncContainsLoops.find(Callee);
            It != IsFuncContainsLoops.end() && It->second) {
          AnySCCFuncContainsLoop = true;
          break;
        }
      }
    }

    // If any function in SCC is dangerous, mark all functions in SCC as
    // dangerous
    if (AnySCCFuncContainsLoop) {
      for (const CallGraphNode *CGNode : CurrentSCC) {
        const Function *F = CGNode->getFunction();
        if (!F || F->isDeclaration())
          continue;
        IsFuncContainsLoops[F] = true;
      }
    }
  }
}
