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
#include "llvm/Analysis/ConstantFolding.h"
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
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DebugInfo.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/DebugProgramInstruction.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Operator.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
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
#include "llvm/IR/PatternMatch.h"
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
#include "llvm/Transforms/Utils/SSAUpdater.h"
#include "llvm/Transforms/Utils/Cloning.h"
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

#include <map>
#include <set>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include "llvm/Analysis/CFG.h"
#include "llvm/Support/xxhash.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/ADT/ScopeExit.h"
#include <fstream>
#include <optional>
#include <array>
#include <bitset>
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/StringSet.h"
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
static cl::opt<bool> ClMemIntrinOneSide(
    "tsan-memintrin-one-side", cl::init(false),
    cl::desc("Check only the destination of a memcpy/memmove whose source is "
             "a constant global defined here or a local whose address is "
             "never captured (__tsan_memcpy_nosrc/__tsan_memmove_nosrc)"),
    cl::Hidden);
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
static cl::opt<bool> ClEAToggleWithoutSummary(
    "tsan-ea-toggle-without-summary", cl::init(false), cl::Hidden,
    cl::desc("Let EA's interceptor toggle wrap a C-library call in a compile "
             "that has no whole-program list of the names the program "
             "defines itself, on the premise that the program defines no "
             "function with a name the C library reserves (C11 7.1.3)"));
static cl::opt<bool> ClLoopGuard(
    "tsan-loop-guard", cl::init(false),
    cl::desc("Rejected (see ThreadSanitizer::initialize). Was: check an "
             "access whose address is the same in every iteration of its "
             "loop only until it has been checked, and again after anything "
             "in the loop that may synchronize has run"),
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
static cl::opt<bool> ClDEAllPaths(
    "tsan-de-all-paths", cl::init(false), cl::Hidden,
    cl::desc("Dominance-based elimination, both modes: after dominance, also "
             "take an access as covered when every path that reaches it has "
             "checked its location (same address, at least as wide, a write "
             "for a write) since the last instruction that may release; found "
             "by a forward must-dataflow over the CFG to a fixed point. Off "
             "with -tsan-loop-guard or -tsan-batch-checks"));
static cl::opt<bool> ClDENoAssumedFinite(
    "tsan-de-no-assumed-finite", cl::init(false), cl::Hidden,
    cl::desc("Loop ranges and post-dominance take a loop to end only if scalar "
             "evolution computes its count without assuming it finite "
             "(mustprogress): a count derived from the language's forward-"
             "progress rule does not prove the exit is reached (audit A38, F2)"));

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
static cl::opt<bool> ClTlsHidden(
    "tsan-tls-hidden", cl::init(true),
    cl::desc("In a module built for an executable (PIE), reach the runtime's "
             "thread-locals through their hidden names, which resolve inside "
             "the link and need no GOT load; turn off when the runtime is a "
             "shared library (-shared-libsan)"),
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
enum class SkipSingle { Off, Front, Miss, Fs };
static cl::opt<SkipSingle> ClInlineHitTestSkipSingle(
    "tsan-inline-hit-test-skip-single", cl::init(SkipSingle::Off),
    cl::desc("Where the inline hit test is emitted (-tsan-inline-hit-test, "
             "-tsan-de-verified): while the runtime keeps the thread in "
             "DynSTC-RT's single mode (dynstc_rt=1), where it does nothing for "
             "an access, skip the test and its miss call (front, the default "
             "value, or fs), or only the miss call (miss)"),
    cl::values(clEnumValN(SkipSingle::Front, "front",
                          "test the flag before the hit test"),
               clEnumValN(SkipSingle::Miss, "miss",
                          "test the flag on a miss, before the call"),
               clEnumValN(SkipSingle::Fs, "fs",
                          "test the flag's copy in the fast state, which the "
                          "hit test loads anyway, before the hit test"),
               // The flag given without a value.
               clEnumValN(SkipSingle::Front, "", "")),
    cl::ValueOptional, cl::Hidden);
static cl::opt<bool> ClInlineHitTestSkipSingleUnsoundControl(
    "tsan-inline-hit-test-skip-single-unsound-control", cl::init(false),
    cl::desc("Negative-test control only, UNSOUND: read the single-mode flag "
             "(or, with =fs, the fast state) once, at the function's entry, so "
             "that a thread the function creates leaves it stale"),
    cl::Hidden);
static cl::opt<std::string> ClPhaseGuardSpec(
    "tsan-phase-guard-spec", cl::init(""),
    cl::desc("Phase guard (redis-phase-guard design; with "
             "-tsan-inline-hit-test-skip-single=fs and the runtime flag "
             "phase_guard): the file naming the objects other threads park "
             "on, the functions that park, and the objects whose accesses the "
             "main thread must keep checking. The compiler checks the park "
             "regions and the memory orders and emits the registrations; a "
             "failed check turns the guard off at run time"),
    cl::Hidden);
static cl::opt<bool> ClPhaseQuietWords(
    "tsan-phase-quiet-words", cl::init(false),
    cl::desc("Phase guard, quiet-thread mode: the inline hit test builds its "
             "access word without the fast state's ignore bit, which a shadow "
             "word reads as is_atomic, so a thread whose ignore bit the runtime "
             "set to trap its next access cannot hit on its own atomic record "
             "(audit A43, question 8); modules report it to the runtime"),
    cl::Hidden);
static cl::opt<bool> ClPhaseHoistFront(
    "tsan-phase-hoist-front", cl::init(false),
    cl::desc("With -tsan-inline-hit-test-skip-single=fs: read the fast state's "
             "single bit once at the function's entry and again after each "
             "call or atomic operation (the bit changes only inside runtime "
             "calls), and let each front test branch on that value, loading "
             "the thread's state only on the path that checks"),
    cl::Hidden);
static cl::opt<bool> ClPhaseRegisterExcluded(
    "tsan-phase-register-excluded", cl::init(false),
    cl::desc("Phase guard: also register the spec's excluded objects, kind 4 "
             "(exclude-all) and 5 (exclude-writes), for the runtime's range "
             "and interceptor skip (phase_guard_ranges=1), which keeps an "
             "access of the main thread that overlaps one checked; they never "
             "keep a quiet thread quiet"),
    cl::Hidden);
static cl::opt<bool> ClPhaseEmptyInert(
    "tsan-phase-empty-inert", cl::init(true),
    cl::desc("Phase guard, with -tsan-phase-derive: when neither the spec file "
             "nor the whole-program record gives a line, compile the module as "
             "without the phase options. Without -tsan-phase-derive an empty "
             "spec keeps the guard: the main thread still skips while the "
             "others are quiet, acknowledged through synchronization"),
    cl::Hidden);
static cl::opt<bool> ClPhaseGuardStrict(
    "tsan-phase-guard-strict", cl::init(false),
    cl::desc("Phase guard: make a failed check a compile error instead of a "
             "warning and a run-time latch"),
    cl::Hidden);
static cl::opt<bool> ClPhaseDerive(
    "tsan-phase-derive", cl::init(false),
    cl::desc("Phase guard, AUTO-BIO: in tsan-phase-summary (-tsan-whole-program), "
             "derive spec lines over the whole program and write them into the "
             "record; in each unit's compile (-tsan-use-analysis-summaries), "
             "read them into the spec, refusing without them"),
    cl::Hidden);
static cl::opt<bool> ClPhaseDeriveReport(
    "tsan-phase-derive-report", cl::init(false),
    cl::desc("tsan-phase-summary: print the phase-guard spec lines the "
             "whole-program rules derive on top of the spec given (AUTO-BIO), "
             "and write nothing"),
    cl::Hidden);
static cl::opt<bool> ClPhaseContainerReport(
    "tsan-phase-container-report", cl::init(false),
    cl::desc("Print the role the config-table proof's container check gives "
             "each dict.c function it checks (P-DICT as a check)"),
    cl::Hidden);
static cl::opt<bool> ClPhaseConfigTableProof(
    "tsan-phase-config-table-proof", cl::init(false),
    cl::desc("Phase guard: a config table's module refuses the table unless "
             "the whole-program record says the table's entries and copies are "
             "read only by the table's own unit (tsan-phase-summary's proof), "
             "instead of resting on that as a premise"),
    cl::Hidden);
static cl::opt<std::string> ClPhaseProgramDigest(
    "tsan-phase-program-digest", cl::init(""),
    cl::desc("Phase guard: the digest of the linked program this build is "
             "(tsan-phase-print-program-digest over its linked IR); a config "
             "table's proof is used only when the record names that program. "
             "Required by -tsan-phase-config-table-proof"),
    cl::Hidden);
static cl::opt<bool> ClPhasePrintProgramDigest(
    "tsan-phase-print-program-digest", cl::init(false),
    cl::desc("tsan-phase-summary: print the linked program's digest (the value "
             "for -tsan-phase-program-digest) and write nothing"),
    cl::Hidden);
static cl::opt<std::string> ClInlineHotList(
    "tsan-inline-hot-list", cl::init(""),
    cl::desc("Profile-guided placement: with -tsan-inline-hit-test, emit the "
             "inline hit test only for accesses at the source locations this "
             "file lists (one <path>:<line>:<column> per line, the path "
             "matched as a suffix at a '/'), and with "
             "-tsan-inline-func-entry-exit inline the entry and exit only of "
             "functions holding a listed location; the call elsewhere"),
    cl::Hidden);
enum class HotListScope { All, HitTest };
static cl::opt<HotListScope> ClInlineHotListScope(
    "tsan-inline-hot-list-scope", cl::init(HotListScope::All),
    cl::desc("What -tsan-inline-hot-list places: the inline hit test and the "
             "inline entry and exit (all, the default), or the hit test alone "
             "(hit-test), leaving -tsan-inline-func-entry-exit everywhere"),
    cl::values(clEnumValN(HotListScope::All, "all", "both"),
               clEnumValN(HotListScope::HitTest, "hit-test",
                          "the inline hit test only")),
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
// EVCONF-RANGES (4 Oct 2026): the spec's confinement applied to memory
// intrinsics. A memset, memcpy or memmove whose destination is an object the
// spec confines to its owner's event loop is checked only while the guard says
// a hand-off path may be active, like a covered plain access; otherwise the
// intrinsic runs with the interceptors toggled off (EA's toggle), so neither
// the pass nor the libc interceptor checks it. Constant lengths only, inside
// the object a GEP's type names (audit A46). A source that the spec does not
// cover keeps its read range. The argument: libevent-confinement.md, "Ranges
// on response objects".
static cl::opt<bool> ClEvConfRanges(
    "tsan-evconf-ranges", cl::init(false),
    cl::desc("With -tsan-evconf-spec, also guard memory intrinsics whose "
             "destination is a confined object"),
    cl::Hidden);
// EVCONF v5 (5 Oct 2026; libevent-confinement.md, "EVCONF v5"). IN-BOUNDS (no
// access leaves the object its pointer was derived from) keeps a range through
// a covered pointer inside the allocation the covered field points into, which
// the claim covers whole: any length then qualifies, not only a constant one
// inside the object a GEP's type names (A46 M2).
static cl::opt<bool> ClEvConfRangesInBounds(
    "tsan-evconf-ranges-in-bounds", cl::init(false),
    cl::desc("With -tsan-evconf-ranges, guard a covered half of a memory "
             "intrinsic of any length (IN-BOUNDS)"),
    cl::Hidden);
// EVCONF-INTERCEPT: the C library's memchr and strlen on a covered pointer,
// and bcmp and memcmp with a covered side, run with the interceptors toggled
// off while the guard holds; an uncovered side is checked explicitly.
static cl::opt<bool> ClEvConfIntercept(
    "tsan-evconf-intercept", cl::init(false),
    cl::desc("With -tsan-evconf-spec, also guard the C library's memchr, "
             "strlen, bcmp and memcmp on covered memory"),
    cl::Hidden);
// EVCONF-FIELDS: the spec's owner-reads fields are loaded unchecked while the
// guard holds, outside the foreign readers and the functions they reach; every
// write to them stays checked.
static cl::opt<bool> ClEvConfFields(
    "tsan-evconf-fields", cl::init(false),
    cl::desc("With -tsan-evconf-spec, guard the loads of the spec's "
             "owner-reads fields outside its foreign readers"),
    cl::Hidden);
static bool evconfFieldsOn();
static cl::opt<std::string> ClEvConfFieldsReport(
    "tsan-evconf-fields-report", cl::init(""),
    cl::desc("Under -tsan-whole-program with -tsan-evconf-fields, write the "
             "foreign set, the writers of the owner-reads structs' fields and "
             "where their pointers are stored, loaded and passed, to this file"),
    cl::Hidden);
// EVCONF-ARGS (4 Oct 2026): the spec's confinement carried into a callee's
// pointer argument. A covered-arg directive names a function and one of its
// arguments. The unit that defines the function gets a clone in which that
// argument is covered, and a call that passes a covered pointer there calls
// the clone instead when its callee is the function: decided at run time for
// an indirect call, and for a unit that does not define the function, by
// whether the clone was linked in. The argument: libevent-confinement.md,
// "EVCONF-ARGS".
static cl::opt<bool> ClEvConfArgs(
    "tsan-evconf-args", cl::init(false),
    cl::desc("With -tsan-evconf-spec, give each covered-arg function a clone "
             "in which that argument is covered, and call the clone where the "
             "argument passed is covered"),
    cl::Hidden);
static cl::opt<bool> ClEvConfArgsUnsoundEntry(
    "tsan-evconf-args-unsound-entry", cl::init(false),
    cl::desc("Negative-test control only, UNSOUND: read a covered-arg clone's "
             "guard once at its entry even when the clone may set the latch"),
    cl::Hidden);
// Audit A54 L7: the unsound entry-guard control is refused unless this is given
// too, so that neither can reach a build by a stray flag; gates grep timed
// flags for both.
static cl::opt<bool> ClAllowUnsoundControls(
    "tsan-allow-unsound-controls", cl::init(false),
    cl::desc("Negative tests only: allow -tsan-evconf-args-unsound-entry"),
    cl::Hidden);
// Called by the module pass and by the function pass (A54b I1): a
// function-only run over IR that already holds a clone must refuse it too.
static void refuseUnallowedUnsoundControls() {
  if (ClEvConfArgsUnsoundEntry && !ClAllowUnsoundControls)
    report_fatal_error("-tsan-evconf-args-unsound-entry is an unsound "
                       "negative-test control; it needs "
                       "-tsan-allow-unsound-controls",
                       /*gen_crash_diag=*/false);
}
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
static cl::opt<std::string> ClLoObjSpec(
    "tsan-lo-obj-spec", cl::init(""),
    cl::desc("LO-OBJ-G: a lock-annotation spec. An access to an object the "
             "spec says a lock guards skips its check while the calling "
             "thread holds that object's own lock (tested at run time). "
             "Premises R3 (every conflicting access to an annotated object "
             "holds the annotated lock or happens before the object's "
             "publication by a release) and P-OWN (the owner field is set "
             "before publication and fixed until free; the owner's lock "
             "field is set before the owner is published and fixed until it "
             "is freed; a bytes or param pointer's target has its root's "
             "owner while the pointer is used, or a param pointer's target "
             "is private to the calling thread)"),
    cl::Hidden);
static cl::opt<std::string> ClLoObjReport(
    "tsan-lo-obj-report", cl::init(""),
    cl::desc("LO-OBJ-G, measurement: append one line per guarded access "
             "(location, function, read|write, root type, planned test; a "
             "test whose accesses end up checked another way is not emitted)"),
    cl::Hidden);
static cl::opt<bool> ClLoObjVersion(
    "tsan-lo-obj-version", cl::init(true),
    cl::desc("LO-OBJ-G: give a function with guarded accesses a plain copy "
             "that runs when the thread holds no mutex on entry; one test at "
             "entry picks the copy, so code that runs without locks pays for "
             "no test"),
    cl::Hidden);
static cl::opt<unsigned> ClLoObjVersionMaxInsts(
    "tsan-lo-obj-version-max-insts", cl::init(40000),
    cl::desc("LO-OBJ-G: largest function (in instructions) given a plain "
             "copy"),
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
static cl::opt<bool> ClInlineThrCSE(
    "tsan-inline-thr-cse", cl::init(false),
    cl::desc("One load of the thread's ThreadState for the inline entry, the "
             "inline exits and the inline hit tests of a function, reloaded "
             "after every call that is not one of the instrumentation's own "
             "entries (a fiber switch changes it); exact"),
    cl::Hidden);
static cl::opt<bool> ClFESink(
    "tsan-fe-sink", cl::init(false),
    cl::desc("Place __tsan_func_entry before the first event point on each "
             "path (a call that may record a trace event, report or read the "
             "shadow stack, or an inline test's miss call) and each "
             "__tsan_func_exit only where the entry happened; a call that "
             "reaches no event point pushes no frame. Pays with "
             "-tsan-inline-hit-test everywhere; exact under P-EV"),
    cl::Hidden);
STATISTIC(NumFESinkFunctions, "Functions whose entry and exits were sunk");
STATISTIC(NumFESinkEntries, "Conditional entries placed by -tsan-fe-sink");
STATISTIC(NumFESinkMissEntries,
          "Of those, entries made by the miss call itself (*_miss2_fe)");
STATISTIC(NumFESinkNoFrame,
          "Functions with no event point, left without entry and exit");
STATISTIC(NumFESinkKeptTop,
          "Functions that keep the entry at the top: an event point in the "
          "entry block");
static cl::opt<bool> ClFESinkCensus(
    "tsan-fe-sink-census", cl::init(false),
    cl::desc("Measurement only: print, for each instrumented function, whether "
             "it has a reporting point other than an inline test's miss call "
             "(FESINK lines on stderr), and for each instrumented access "
             "whether a path from the entry reaches it without passing one "
             "(FESINKACC lines). Changes nothing"),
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
STATISTIC(NumHotListCold,
          "Accesses that keep the call because -tsan-inline-hot-list omits "
          "them");
STATISTIC(NumHotListColdFunctions,
          "Functions whose entry and exit keep the call because "
          "-tsan-inline-hot-list lists none of their locations");
STATISTIC(NumInlineHitTests,
          "Number of accesses whose hit test is emitted inline");
STATISTIC(NumSkipSingleTests,
          "Inline hit tests that skip themselves in DynSTC-RT's single mode");
STATISTIC(NumPhaseEntryCalls,
          "Number of accesses routed to a phase entry (R3)");
STATISTIC(NumMergedNotInlined,
          "Number of merged 1-8 byte checks at sites the inline hit test "
          "would take, kept as calls");
STATISTIC(NumGuardedByThreadCount,
          "Number of accesses guarded by the active-thread-count check");
STATISTIC(NumEvConfRanges, "Memory intrinsics guarded by event-loop confinement");
STATISTIC(NumEvConfIntercepted,
          "C library calls guarded by event-loop confinement");
STATISTIC(NumEvConfOwnerReads,
          "Loads of owner-reads fields guarded by event-loop confinement");
STATISTIC(NumEvConfGuarded,
          "Number of accesses checked only while the event-loop confinement "
          "guard fails (-tsan-evconf-spec)");
STATISTIC(NumEvConfHoisted,
          "Number of those whose guard is read in a call-free loop's preheader");
STATISTIC(NumEvConfLatches, "Number of lend-function entries that set the "
                            "event-loop confinement latch");
STATISTIC(NumEvConfArgClones,
          "Number of covered-arg clones made (-tsan-evconf-args)");
STATISTIC(NumEvConfArgCalls,
          "Number of calls that may call a covered-arg clone");
STATISTIC(NumBatches, "Number of batch calls (-tsan-batch-checks)");
STATISTIC(NumBatchedChecks, "Number of accesses checked by a batch call");
STATISTIC(NumBatchExcludedMerged,
          "Batch candidates left out: a merged check (-tsan-de-merge)");
STATISTIC(NumBatchExcludedInlineHitTest,
          "Batch candidates left out: N1's inline hit test takes them");
STATISTIC(NumMemIntrinsicsInterceptorSkipped,
          "Number of memory intrinsics / string calls whose interceptor is "
          "disabled because their operands are local");
STATISTIC(NumMemTransferSrcUnchecked,
          "Number of memcpy/memmove whose source read check is dropped "
          "(-tsan-memintrin-one-side)");
STATISTIC(NumOmittedByDominance, "Number of accesses ignored due to dominance");
STATISTIC(NumCoveredByAllPaths,
          "Number of accesses covered on every path but by no single dominating "
          "check (-tsan-de-all-paths)");
STATISTIC(NumAllPathsGateWithheld,
          "Number of removed accesses withheld from the all-paths facts because "
          "post-dominance removed their cover");
STATISTIC(NumDELoopRangeSites,
          "Accesses checked by a range call on their loop's exit edges");
STATISTIC(NumDELoopRangeGroups, "Contiguous streams checked as ranges");
STATISTIC(NumDEMergedAway, "Accesses checked by a neighbour's wider call");
STATISTIC(NumDEWidened, "Accesses whose call was widened to cover neighbours");
STATISTIC(NumOmittedByPostDominance,
          "Number of accesses ignored due to post-dominance");
STATISTIC(NumLoObjWrapped,
          "LO-OBJ-G: checks skipped while the owner's lock is held");
STATISTIC(NumLoObjGuards, "LO-OBJ-G: run-time lock tests emitted");
STATISTIC(NumLoObjCacheClears,
          "LO-OBJ-G: cached-owner clears after lock-field writes");
STATISTIC(NumLoObjSpecUnresolved,
          "LO-OBJ-G: functions whose unit's debug info does not resolve the "
          "spec");
STATISTIC(NumLoObjVersioned,
          "LO-OBJ-G: functions given a plain copy for lock-free runs");

const char kTsanModuleCtorName[] = "tsan.module_ctor";
const char kTsanInitName[] = "__tsan_init";
const char kTsanLoObjPrivateCtorName[] = "tsan.loobj.private_ctor";
const char kTsanLoObjPrivateEnableName[] = "__tsan_lo_obj_private_enable";
const char kTsanLoObjCtorName[] = "tsan.loobj.ctor";
const char kTsanLoObjEnableName[] = "__tsan_lo_obj_enable";

//===----------------------------------------------------------------------===//
// LO-OBJ-G: lock ownership relative to an object, with a run-time lock test
//===----------------------------------------------------------------------===//
//
// A spec file (-tsan-lo-obj-spec) names the objects a lock guards, the way the
// program's own assertions state it (SQLite: sqlite3_mutex_held(
// pPage->pBt->mutex) and about 85 more in btree.c). An access to such an
// object skips its check while the calling thread holds that object's own
// lock, which a test at run time establishes (__tsan_holds_mutex over TSan's
// per-thread mutex set). Grammar, one directive per line, '#' comments:
//
//   lock    <Type> <field>             the lock: <field> of an object of <Type>
//                                      (a pointer to the mutex, or the mutex)
//   root    <Type> owner self          objects of <Type> are guarded by their
//                                      own lock (<Type> is the lock's type)
//   root    <Type> owner <field>       ... by the lock of the object <field>
//                                      points to
//   bytes   <Type> <field[.field]>     the bytes this pointer field points to
//                                      are guarded as the object itself is
//   exclude <Type> <field[.field]>     accesses to this member are not guarded
//                                      by the lock (keep their checks)
//   param   <Function> <p> owner <r>   during a call of <Function>, the bytes
//                                      its pointer parameter <p> points to are
//                                      guarded as the object its parameter <r>
//                                      (of a root type) is
//
// Types, fields and parameters are resolved through the unit's debug info
// (types by name, at file scope, one layout per name); a unit whose debug
// info does not resolve every directive elides nothing. A param directive
// whose function the unit does not define is not this unit's.
//
// Premises, stated as the results must label them (audit A24):
//   R3    every access to an annotated object that conflicts with another
//         thread's access holds the annotated lock, or happens before the
//         object's publication by a release. An elided access leaves no
//         shadow record, so a race with an access that breaks the discipline
//         is lost whichever runs first.
//   P-OWN the annotation names the lock that guards the object; an object's
//         owner field is set before the object is published and names its
//         guarding lock until the object is freed; a bytes pointer's target is
//         owned by the same owner for as long as the pointer is used, and a
//         param directive's pointer's target by its root parameter's owner
//         for the duration of the call, or else private to the calling thread
//         (no other thread's access conflicts with it: SQLite's balance
//         scratch buffers, audit A25).
//   (P-OWN, lock field) the owner's lock field is set before the owner is
//         published and stays fixed until the owner is freed.
// Conditions, labelled with them (audits A24, A24b): DE's path-scan model
// (sync-free summaries, nosync attributes, signal handlers that do not
// synchronize, shape 41); no ignore-sync region touches an annotated lock,
// neither the acquire nor another thread's release; the debug-typing premise
// (one definition per root type name, member and array accesses in bounds and
// well typed, and a value a record or a member types as a root points to an
// object of that root wherever it is dereferenced: a record that binds it to
// another struct or a union vetoes the typing, a view as void * or as a
// pointer to scalars does not); no mutex bug leaves a stale "held" entry (destroy or free
// while held, unlock by a non-owner, a recursive unlock too many); no owner is
// freed while any thread holds its lock; one spec per process.
// What the run-time test checks: that this thread holds the lock reached from
// the object's current owner field (so "the lock held is this object's own
// owner's" is checked once the owner field is set; before that the premises
// carry it), and the locking mode (a NULL lock answers "not held"). A write of
// the owner field or of the lock field keeps its check and ends the reuse of
// earlier answers.

namespace {

/// One parsed directive of the spec file.
struct LoObjDirective {
  enum Kind { Lock, Root, Bytes, Exclude, Param, Private, NoCopy, Latch } K;
  std::string Type; // the function, for a param directive; the global, for a
                    // private directive
  std::string Path; // the field (path); "self" for a root owning itself; the
                    // pointer parameter, for a param directive
  std::string Owner; // a param directive's root parameter
  unsigned Line;
};

/// The spec file, parsed once per process. A malformed file is a user error
/// and stops the compilation.
static const std::vector<LoObjDirective> &loObjDirectives() {
  static const std::vector<LoObjDirective> Directives = [] {
    std::vector<LoObjDirective> Out;
    auto Fail = [](unsigned Line, const Twine &Msg) {
      report_fatal_error("-tsan-lo-obj-spec=" + Twine(ClLoObjSpec.getValue()) + ":" +
                             Twine(Line) + ": " + Msg,
                         /*gen_crash_diag=*/false);
    };
    auto Buf = MemoryBuffer::getFile(ClLoObjSpec.getValue());
    if (!Buf)
      Fail(0, Buf.getError().message());
    SmallVector<StringRef, 0> Lines;
    (*Buf)->getBuffer().split(Lines, '\n');
    unsigned NumLocks = 0;
    for (unsigned I = 0; I < Lines.size(); ++I) {
      StringRef L = Lines[I].split('#').first.trim();
      if (L.empty())
        continue;
      SmallVector<StringRef, 4> W;
      L.split(W, ' ', -1, /*KeepEmpty=*/false);
      for (StringRef &S : W)
        S = S.trim("\t");
      LoObjDirective D;
      D.Line = I + 1;
      if (W[0] == "lock" && W.size() == 3) {
        D.K = LoObjDirective::Lock;
        ++NumLocks;
      } else if (W[0] == "root" && W.size() == 4 && W[2] == "owner") {
        D.K = LoObjDirective::Root;
        W.erase(W.begin() + 2);
      } else if (W[0] == "bytes" && W.size() == 3) {
        D.K = LoObjDirective::Bytes;
      } else if (W[0] == "exclude" && W.size() == 3) {
        D.K = LoObjDirective::Exclude;
      } else if (W[0] == "param" && W.size() == 5 && W[3] == "owner" &&
                 W[2] != W[4]) {
        D.K = LoObjDirective::Param;
        D.Owner = W[4].str();
      } else if (W[0] == "nocopy" && W.size() == 2) {
        // nocopy <function>: it takes the lock itself after entry, so the
        // plain copy (chosen when no mutex is held on entry) would check the
        // accesses it makes under that lock; it keeps the guarded one only.
        D.K = LoObjDirective::NoCopy;
        W.push_back("");
      } else if (W[0] == "latch" && W.size() == 2) {
        // latch <function>: it reads guarded objects without their lock
        // (SQLite's sqlite3_serialize copies page images), so from its first
        // call on no test may answer "held" (__tsan_lo_obj_latch).
        D.K = LoObjDirective::Latch;
        W.push_back("");
      } else if (W[0] == "private" &&
                 ((W.size() == 4 && W[1] == "nonzero") ||
                  (W.size() == 3 && W[1] == "null"))) {
        // private nonzero <global> <field>: a write-once condition;
        // private null <global>: one that may change, tested at every test.
        D.K = LoObjDirective::Private;
        D.Owner = W[1].str();
        W.erase(W.begin() + 1);
        if (W.size() == 2)
          W.push_back("");
      } else {
        Fail(D.Line, "cannot read '" + L + "'");
      }
      D.Type = W[1].str();
      D.Path = W[2].str();
      Out.push_back(D);
    }
    if (NumLocks != 1)
      Fail(0, "exactly one 'lock' directive is required");
    if (llvm::count_if(Out, [](const LoObjDirective &D) {
          return D.K == LoObjDirective::Private;
        }) > 4)
      Fail(0, "at most four 'private' directives");
    const std::string LockType =
        llvm::find_if(Out, [](const LoObjDirective &D) {
          return D.K == LoObjDirective::Lock;
        })->Type;
    for (const LoObjDirective &D : Out) {
      if (D.K == LoObjDirective::Root && D.Path == "self" &&
          D.Type != LockType)
        Fail(D.Line, "only the lock's own type can own itself");
      if ((D.K == LoObjDirective::Bytes || D.K == LoObjDirective::Exclude) &&
          llvm::none_of(Out, [&D](const LoObjDirective &R) {
            return R.K == LoObjDirective::Root && R.Type == D.Type;
          }))
        Fail(D.Line, "'" + D.Type + "' is not a root type");
    }
    return Out;
  }();
  return Directives;
}

/// G-EA: the spec has private directives. A BtShared-like owner whose lock
/// pointer is null was never published (the spec's argument, lo-obj-g-design
/// section 7), so, while the directives' conditions hold, its objects are
/// private to the thread that reaches them and their accesses go unchecked;
/// the runtime also requires the owner and the root to come from the calling
/// thread, and reports another thread that touches the owner's objects.
/// Premises A12 (closed world) and no use-after-free for these owners; the
/// held test for owners with a lock stays, with LO-OBJ-G's premises (R3,
/// P-OWN). In this mode the plain copies are not made: a thread that holds no
/// mutex is exactly the thread whose owners are private.
static bool loObjPrivateMode() {
  return !ClLoObjSpec.empty() &&
         llvm::any_of(loObjDirectives(), [](const LoObjDirective &D) {
           return D.K == LoObjDirective::Private;
         });
}

/// typedef, const, volatile, restrict and _Atomic stripped; \p Named gets the
/// last typedef's name on the way (the name of an anonymous struct).
static const DIType *stripDIQualifiers(const DIType *T,
                                       StringRef *Named = nullptr) {
  while (const auto *D = dyn_cast_or_null<DIDerivedType>(T)) {
    const unsigned Tag = D->getTag();
    if (Tag == dwarf::DW_TAG_typedef) {
      if (Named)
        *Named = D->getName();
    } else if (Tag != dwarf::DW_TAG_const_type &&
               Tag != dwarf::DW_TAG_volatile_type &&
               Tag != dwarf::DW_TAG_restrict_type &&
               Tag != dwarf::DW_TAG_atomic_type) {
      break;
    }
    T = D->getBaseType();
  }
  return T;
}

static bool isDIStruct(const DIType *T) {
  const auto *C = dyn_cast_or_null<DICompositeType>(T);
  return C && (C->getTag() == dwarf::DW_TAG_structure_type ||
               C->getTag() == dwarf::DW_TAG_class_type) &&
         !C->isForwardDecl();
}

static bool isDIPointer(const DIType *T) {
  const auto *D = dyn_cast_or_null<DIDerivedType>(T);
  return D && D->getTag() == dwarf::DW_TAG_pointer_type;
}

/// A pointer to a struct, class or union, declared or defined: a record of
/// such a type says what the value points to (audit A39: sqlite3VdbeExec
/// binds one load of the union VdbeCursor.uc to both `BtCursor *pCrsr` and
/// `VdbeSorter *pSorter`).
static bool isDIPointerToAggregate(const DIType *T) {
  T = stripDIQualifiers(T);
  if (!isDIPointer(T))
    return false;
  const auto *C = dyn_cast_or_null<DICompositeType>(
      stripDIQualifiers(cast<DIDerivedType>(T)->getBaseType()));
  return C && (C->getTag() == dwarf::DW_TAG_structure_type ||
               C->getTag() == dwarf::DW_TAG_class_type ||
               C->getTag() == dwarf::DW_TAG_union_type);
}

/// A type declared at file scope: not in a function, a block, a namespace or
/// a class, where another type of the same name may live (audit A24,
/// finding 7).
static bool isFileScopeDI(const DIScope *S) {
  return !S || isa<DIFile>(S) || isa<DICompileUnit>(S);
}

/// Two members' types, compared by what they are rather than by identity (two
/// units of a merged module have their own nodes): through qualifiers,
/// typedefs, pointers and arrays, the same tags, names and sizes (audit A25,
/// finding 6).
static bool sameDIMemberType(const DIType *A, const DIType *B) {
  for (unsigned Depth = 0; Depth < 8; ++Depth) {
    A = stripDIQualifiers(A);
    B = stripDIQualifiers(B);
    if (!A || !B)
      return A == B;
    if (A == B)
      return true;
    if (A->getTag() != B->getTag() || A->getName() != B->getName() ||
        A->getSizeInBits() != B->getSizeInBits())
      return false;
    if (const auto *DA = dyn_cast<DIDerivedType>(A)) {
      A = DA->getBaseType();
      B = cast<DIDerivedType>(B)->getBaseType();
    } else if (const auto *CA = dyn_cast<DICompositeType>(A);
               CA && CA->getTag() == dwarf::DW_TAG_array_type) {
      A = CA->getBaseType();
      B = cast<DICompositeType>(B)->getBaseType();
    } else {
      // A named struct, union or basic type: its name and size decide (a
      // struct's own members are compared where it is itself a root).
      return true;
    }
  }
  return false;
}

/// Two definitions of one struct (the same type seen by two units of a
/// merged module): the same size and the same members, of the same types,
/// at the same offsets.
static bool sameDILayout(const DICompositeType *A, const DICompositeType *B) {
  if (A == B)
    return true;
  if (A->getSizeInBits() != B->getSizeInBits() ||
      A->getElements().size() != B->getElements().size())
    return false;
  for (unsigned I = 0; I < A->getElements().size(); ++I) {
    const auto *MA = dyn_cast<DIDerivedType>(A->getElements()[I]);
    const auto *MB = dyn_cast<DIDerivedType>(B->getElements()[I]);
    if (!MA || !MB || MA->getTag() != MB->getTag() ||
        MA->getName() != MB->getName() ||
        MA->getOffsetInBits() != MB->getOffsetInBits() ||
        MA->getSizeInBits() != MB->getSizeInBits() ||
        !sameDIMemberType(MA->getBaseType(), MB->getBaseType()))
      return false;
  }
  return true;
}

/// The data member named \p Name of \p C, or null.
static const DIDerivedType *findDIMember(const DICompositeType *C,
                                         StringRef Name) {
  for (const DINode *N : C->getElements())
    if (const auto *M = dyn_cast<DIDerivedType>(N))
      if (M->getTag() == dwarf::DW_TAG_member && !M->isStaticMember() &&
          M->getName() == Name)
        return M;
  return nullptr;
}

/// The scalar member that starts exactly at byte \p Off of \p C, looking into
/// nested structs and arrays (\p ViaArray is set when an array was entered:
/// the element is found by the offset modulo its size, so a variable index is
/// allowed there). Null if none, or if \p Off falls inside a scalar member.
static const DIType *diMemberAt(const DICompositeType *C, uint64_t Off,
                                bool &ViaArray, uint64_t &ElemSize) {
  for (const DINode *N : C->getElements()) {
    const auto *M = dyn_cast<DIDerivedType>(N);
    if (!M || M->getTag() != dwarf::DW_TAG_member || M->isStaticMember() ||
        M->isBitField())
      continue;
    const uint64_t MO = M->getOffsetInBits() / 8;
    const uint64_t MS = M->getSizeInBits() / 8;
    if (Off < MO || Off >= MO + MS)
      continue;
    const DIType *T = stripDIQualifiers(M->getBaseType());
    if (isDIStruct(T))
      return diMemberAt(cast<DICompositeType>(T), Off - MO, ViaArray,
                        ElemSize);
    if (const auto *A = dyn_cast_or_null<DICompositeType>(T);
        A && A->getTag() == dwarf::DW_TAG_array_type) {
      const DIType *E = stripDIQualifiers(A->getBaseType());
      const uint64_t ES = E ? E->getSizeInBits() / 8 : 0;
      if (!ES)
        return nullptr;
      ViaArray = true;
      ElemSize = ES;
      const uint64_t R = (Off - MO) % ES;
      if (isDIStruct(E))
        return diMemberAt(cast<DICompositeType>(E), R, ViaArray, ElemSize);
      return R == 0 ? E : nullptr;
    }
    return Off == MO ? T : nullptr;
  }
  return nullptr;
}

/// The spec resolved against one module's debug info.
struct LoObjModel {
  struct RootType {
    std::string Name;
    uint64_t Size = 0;
    const DICompositeType *CT = nullptr;
    bool OwnerIsSelf = false;
    uint64_t OwnerOffset = 0;
    /// [begin, end) byte ranges whose accesses keep their checks.
    SmallVector<std::pair<uint64_t, uint64_t>, 2> Excluded;
    /// Offsets of pointer members whose targets the owner's lock guards.
    SmallDenseSet<uint64_t, 4> BytesFields;
  };
  SmallVector<RootType, 4> Roots;
  /// Param directives: a pointer parameter, and the root parameter (and its
  /// root type) whose owner guards its target.
  DenseMap<const Argument *, std::pair<Argument *, unsigned>> ParamBytes;
  std::string LockTypeName;
  const DICompositeType *LockCT = nullptr;
  uint64_t LockTypeSize = 0;
  uint64_t LockOffset = 0;
  bool LockIsPointer = false;
  /// G-EA (private directives): the conditions under which a null lock
  /// pointer means "private", each a global's field that must be non-zero
  /// (write-once, tested by the runtime) or a global that must be null
  /// (tested at every test). PrivateOk is false when this unit cannot name
  /// one of them: then no owner is private here (fail-closed) and the tests
  /// are LO-OBJ-G's.
  struct PrivateCond {
    GlobalVariable *GV = nullptr;
    uint64_t Offset = 0, Size = 0;
    bool WantNull = false;
  };
  SmallVector<PrivateCond, 4> PrivateConds;
  bool PrivateOk = false;
  bool Valid = false;
  const Module *For = nullptr;
  std::string ForId;

  /// The root type whose objects a pointer of debug type \p T points to.
  std::optional<unsigned> rootOfPointerType(const DIType *T) const {
    T = stripDIQualifiers(T);
    if (!isDIPointer(T))
      return std::nullopt;
    StringRef Named;
    const DIType *P =
        stripDIQualifiers(cast<DIDerivedType>(T)->getBaseType(), &Named);
    if (!isDIStruct(P) || !isFileScopeDI(P->getScope()))
      return std::nullopt;
    const StringRef Name = P->getName().empty() ? Named : P->getName();
    for (unsigned I = 0; I < Roots.size(); ++I)
      if (Roots[I].Name == Name &&
          sameDILayout(cast<DICompositeType>(P), Roots[I].CT))
        return I;
    return std::nullopt;
  }

  void resolve(const Module &M) {
    For = &M;
    ForId = M.getModuleIdentifier();
    Valid = false;
    Roots.clear();
    // Structs at file scope by name; an anonymous struct by its typedef's
    // name. Two definitions of one name with different layouts make the name
    // unusable; a struct declared in a function, a block, a namespace or a
    // class is never a root, whatever its name (audit A24, finding 7).
    StringMap<SmallVector<const DICompositeType *, 1>> ByName;
    DebugInfoFinder DIF;
    DIF.processModule(M);
    for (const DIType *T : DIF.types()) {
      if (isDIStruct(T) && !T->getName().empty()) {
        if (isFileScopeDI(T->getScope()))
          ByName[T->getName()].push_back(cast<DICompositeType>(T));
      } else if (const auto *D = dyn_cast<DIDerivedType>(T);
                 D && D->getTag() == dwarf::DW_TAG_typedef) {
        const DIType *B = stripDIQualifiers(D->getBaseType());
        if (isDIStruct(B) && B->getName().empty() &&
            isFileScopeDI(D->getScope()) && isFileScopeDI(B->getScope()))
          ByName[D->getName()].push_back(cast<DICompositeType>(B));
      }
    }
    auto Find = [&ByName](StringRef N) -> const DICompositeType * {
      const auto It = ByName.find(N);
      if (It == ByName.end())
        return nullptr;
      const DICompositeType *C = It->second.front();
      for (const DICompositeType *O : It->second)
        if (!sameDILayout(O, C))
          return nullptr;
      return C;
    };
    // A member path's offset, size and type.
    struct Member {
      uint64_t Offset = 0, Size = 0;
      const DIType *Ty = nullptr;
    };
    auto Resolve = [](const DICompositeType *C,
                      StringRef Path) -> std::optional<Member> {
      Member Out;
      SmallVector<StringRef, 2> Parts;
      Path.split(Parts, '.');
      for (unsigned I = 0; I < Parts.size(); ++I) {
        if (!C)
          return std::nullopt;
        const DIDerivedType *Mem = findDIMember(C, Parts[I]);
        if (!Mem || Mem->isBitField())
          return std::nullopt;
        Out.Offset += Mem->getOffsetInBits() / 8;
        Out.Size = Mem->getSizeInBits() / 8;
        Out.Ty = stripDIQualifiers(Mem->getBaseType());
        C = isDIStruct(Out.Ty) ? cast<DICompositeType>(Out.Ty) : nullptr;
      }
      return Out;
    };

    const auto &Ds = loObjDirectives();
    for (const LoObjDirective &D : Ds) {
      if (D.K != LoObjDirective::Lock)
        continue;
      const DICompositeType *C = Find(D.Type);
      if (!C)
        return;
      const auto Mem = Resolve(C, D.Path);
      if (!Mem)
        return;
      LockTypeName = D.Type;
      LockCT = C;
      LockTypeSize = C->getSizeInBits() / 8;
      LockOffset = Mem->Offset;
      LockIsPointer = isDIPointer(Mem->Ty);
    }
    // G-EA: the private directives' globals, a nonzero one's field through
    // the global's own debug type. Only a lock held through a pointer can be
    // null.
    PrivateOk = LockIsPointer && loObjPrivateMode();
    for (const LoObjDirective &D : Ds) {
      if (D.K != LoObjDirective::Private || !PrivateOk)
        continue;
      GlobalVariable *GV =
          const_cast<GlobalVariable *>(M.getNamedGlobal(D.Type));
      PrivateCond PC;
      PC.GV = GV;
      PC.WantNull = D.Owner == "null";
      if (!GV) {
        PrivateOk = false;
        continue;
      }
      if (PC.WantNull) {
        Type *T = GV->getValueType();
        if (!T->isPointerTy() && !T->isIntegerTy(64)) {
          PrivateOk = false;
          continue;
        }
        PC.Size = 8;
        PrivateConds.push_back(PC);
        continue;
      }
      SmallVector<DIGlobalVariableExpression *, 1> GVEs;
      GV->getDebugInfo(GVEs);
      const auto *C =
          GVEs.size() == 1 ? dyn_cast_or_null<DICompositeType>(stripDIQualifiers(
                                 GVEs[0]->getVariable()->getType()))
                           : nullptr;
      const auto Mem = isDIStruct(C) ? Resolve(C, D.Path) : std::nullopt;
      if (!Mem || !isa_and_nonnull<DIBasicType>(Mem->Ty) ||
          (Mem->Size != 1 && Mem->Size != 2 && Mem->Size != 4 &&
           Mem->Size != 8)) {
        PrivateOk = false;
        continue;
      }
      PC.Offset = Mem->Offset;
      PC.Size = Mem->Size;
      PrivateConds.push_back(PC);
    }
    for (const LoObjDirective &D : Ds) {
      if (D.K != LoObjDirective::Root)
        continue;
      const DICompositeType *C = Find(D.Type);
      if (!C)
        return;
      RootType R;
      R.Name = D.Type;
      R.Size = C->getSizeInBits() / 8;
      R.CT = C;
      if (D.Path == "self") {
        R.OwnerIsSelf = true;
      } else {
        const auto Mem = Resolve(C, D.Path);
        // The owner field must point to an object of the lock's type.
        StringRef Named;
        const DIType *P =
            Mem && isDIPointer(Mem->Ty)
                ? stripDIQualifiers(cast<DIDerivedType>(Mem->Ty)->getBaseType(),
                                    &Named)
                : nullptr;
        if (!isDIStruct(P) || !isFileScopeDI(P->getScope()) ||
            (P->getName().empty() ? Named : P->getName()) != LockTypeName ||
            !sameDILayout(cast<DICompositeType>(P), LockCT))
          return;
        R.OwnerOffset = Mem->Offset;
      }
      Roots.push_back(std::move(R));
    }
    for (const LoObjDirective &D : Ds) {
      if (D.K != LoObjDirective::Bytes && D.K != LoObjDirective::Exclude)
        continue;
      RootType *R = llvm::find_if(
          Roots, [&D](const RootType &X) { return X.Name == D.Type; });
      const auto Mem = Resolve(R->CT, D.Path);
      if (!Mem)
        return;
      if (D.K == LoObjDirective::Bytes) {
        if (!isDIPointer(Mem->Ty) || Mem->Size != 8)
          return;
        R->BytesFields.insert(Mem->Offset);
      } else {
        R->Excluded.push_back({Mem->Offset, Mem->Offset + Mem->Size});
      }
    }
    for (const LoObjDirective &D : Ds) {
      if (D.K != LoObjDirective::Param)
        continue;
      Function *PF = M.getFunction(D.Type);
      if (!PF || PF->isDeclaration())
        continue; // defined in another unit
      // A parameter's argument (audits A25, finding 5; A25b, findings 1 and
      // 3):
      //  - its first location in the entry block, if that is an argument
      //    itself, with nothing computed on the way (a dbg.value, dbg.assign or
      //    dbg.declare record);
      //  - otherwise its source position, but only for an argument the body
      //    never uses (dead-argument elimination poisons an unused parameter's
      //    record: SQLite's btreeParseCellPtrNoPayload and its pPage), and only
      //    where the signature keeps positions: not variadic, nothing passed
      //    in memory or returned through, as many arguments as the subprogram
      //    has parameters, and no parameter passed by value as an aggregate, a
      //    complex number or anything wider than 8 bytes, which the ABI may
      //    split or drop. An argument promotion (the loaded value at the
      //    pointer's position) leaves the argument with uses; an ABI split
      //    that keeps the count trips the last condition.
      // Every record that binds the variable to an argument must bind that
      // one. Anything else leaves the unit unresolved.
      const DISubprogram *SP = PF->getSubprogram();
      if (!SP)
        return;
      DenseMap<StringRef, const DILocalVariable *> VarOf;
      DenseMap<StringRef, Argument *> FirstInEntry; // null: not an argument
      DenseMap<StringRef, SmallPtrSet<Argument *, 2>> BoundTo;
      for (const DINode *N : SP->getRetainedNodes())
        if (const auto *V = dyn_cast<DILocalVariable>(N);
            V && V->isParameter())
          VarOf.try_emplace(V->getName(), V);
      auto Note = [&](const DILocalVariable *V, Value *Loc,
                      const DIExpression *E, bool ArgList, bool InEntry) {
        if (!V || !V->isParameter() || V->getScope() != SP)
          return;
        VarOf.try_emplace(V->getName(), V);
        Argument *A = !ArgList && E && !E->getNumElements()
                          ? dyn_cast_or_null<Argument>(Loc)
                          : nullptr;
        if (A)
          BoundTo[V->getName()].insert(A);
        if (InEntry)
          FirstInEntry.try_emplace(V->getName(), A);
      };
      for (BasicBlock &BB : *PF)
        for (Instruction &I : BB) {
          const bool InEntry = &BB == &PF->getEntryBlock();
          for (DbgVariableRecord &DVR : filterDbgVars(I.getDbgRecordRange()))
            Note(DVR.getVariable(), DVR.getVariableLocationOp(0),
                 DVR.getExpression(), DVR.hasArgList(), InEntry);
          if (auto *DVI = dyn_cast<DbgVariableIntrinsic>(&I))
            Note(DVI->getVariable(), DVI->getVariableLocationOp(0),
                 DVI->getExpression(), DVI->hasArgList(), InEntry);
        }
      bool PositionsHold = !PF->isVarArg();
      if (const DISubroutineType *ST = SP->getType()) {
        const auto Types = ST->getTypeArray();
        PositionsHold &= Types.size() == PF->arg_size() + 1;
        for (unsigned I = 1; I < Types.size(); ++I) {
          const DIType *T = stripDIQualifiers(Types[I]);
          if (!T)
            continue;
          const auto *B = dyn_cast<DIBasicType>(T);
          if (isa<DICompositeType>(T) || T->getSizeInBits() > 64 ||
              (B && B->getEncoding() == dwarf::DW_ATE_complex_float))
            PositionsHold = false;
        }
      } else {
        PositionsHold = false;
      }
      for (const Argument &A : PF->args())
        PositionsHold &= !A.hasStructRetAttr() && !A.hasByValAttr() &&
                         !A.hasInAllocaAttr() && !A.hasPreallocatedAttr();
      auto ArgOf = [&](StringRef Name) -> std::pair<Argument *, const DIType *> {
        const DILocalVariable *Var = VarOf.lookup(Name);
        if (!Var)
          return {nullptr, nullptr};
        Argument *AtPosition =
            PositionsHold && Var->getArg() <= PF->arg_size()
                ? PF->getArg(Var->getArg() - 1)
                : nullptr;
        Argument *A = FirstInEntry.lookup(Name);
        if (!A && AtPosition && AtPosition->use_empty())
          A = AtPosition;
        if (!A || !A->getType()->isPointerTy() ||
            (AtPosition && A != AtPosition))
          return {nullptr, nullptr};
        if (const auto It = BoundTo.find(Name); It != BoundTo.end())
          for (Argument *Other : It->second)
            if (Other != A)
              return {nullptr, nullptr};
        return {A, Var->getType()};
      };
      const auto [Ptr, PtrTy] = ArgOf(D.Path);
      const auto [Root, RootTy] = ArgOf(D.Owner);
      if (!Ptr || !Root)
        return;
      const auto K = rootOfPointerType(RootTy);
      if (!K)
        return;
      ParamBytes[Ptr] = {Root, *K};
    }
    Valid = true;
  }
};

/// The resolved spec of the module being instrumented. The function pass
/// runs one function at a time, so this is kept per thread (ThinLTO backends
/// run modules on several threads) and redone when the module changes.
static const LoObjModel &loObjModel(const Module &M) {
  static thread_local std::unique_ptr<LoObjModel> Cache;
  if (!Cache || Cache->For != &M || Cache->ForId != M.getModuleIdentifier()) {
    Cache = std::make_unique<LoObjModel>();
    Cache->resolve(M);
  }
  return *Cache;
}

/// An access guarded by a root object's lock: the root and its type.
struct LoObjRoot {
  Value *Root;
  unsigned Type;
};

/// Which accesses of one function a spec lock guards. Pointer types come
/// from the debug records of the values (a variable of type MemPage * bound
/// to a value says the value points to a MemPage) and from loads of pointer
/// members of objects whose type is known; nothing is guessed.
class LoObjClassifier {
  const LoObjModel &Model;
  const DataLayout &DL;
  /// Per value: a root type, -1 for none, -2 while being computed (a cycle
  /// through phis reads as "no information").
  DenseMap<const Value *, int> Memo;
  DenseMap<const Value *, int> MemoBase; // typeOfBase's answers for merges

public:
  /// A pointer as base + constant byte offset + variable indices (their
  /// strides in bytes).
  struct Decomposed {
    Value *Base;
    int64_t Off = 0;
    SmallVector<int64_t, 2> Strides;
    bool var() const { return !Strides.empty(); }
  };
  Decomposed decompose(Value *P) const {
    Decomposed D;
    while (auto *GEP = dyn_cast<GEPOperator>(P)) {
      MapVector<Value *, APInt> VarOffs;
      APInt Const(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
      if (!GEP->collectOffset(DL, Const.getBitWidth(), VarOffs, Const))
        break;
      D.Off += Const.getSExtValue();
      for (const auto &VO : VarOffs)
        D.Strides.push_back(VO.second.getSExtValue());
      P = GEP->getPointerOperand();
    }
    D.Base = P;
    return D;
  }

  /// The member of root type \p K that an access of \p Size bytes at \p D
  /// touches is within the object: a constant offset inside [0, sizeof), or
  /// one variable index into an array member whose element size is its
  /// stride. Returns the byte range the access may touch, or nothing.
  std::optional<std::pair<uint64_t, uint64_t>>
  inBounds(unsigned K, const Decomposed &D, uint64_t Size) const {
    const auto &R = Model.Roots[K];
    if (D.Off < 0)
      return std::nullopt;
    const uint64_t Off = D.Off;
    if (!D.var())
      return Off + Size <= R.Size ? std::optional(std::pair(Off, Off + Size))
                                  : std::nullopt;
    if (D.Strides.size() != 1)
      return std::nullopt;
    bool ViaArray = false;
    uint64_t ElemSize = 0;
    diMemberAt(R.CT, Off, ViaArray, ElemSize);
    if (!ViaArray || int64_t(ElemSize) != D.Strides.front())
      return std::nullopt;
    // Somewhere in the array member that holds Off: its top-level range.
    for (const DINode *N : R.CT->getElements())
      if (const auto *M = dyn_cast<DIDerivedType>(N);
          M && M->getTag() == dwarf::DW_TAG_member && !M->isStaticMember()) {
        const uint64_t MO = M->getOffsetInBits() / 8;
        const uint64_t ME = MO + M->getSizeInBits() / 8;
        if (Off >= MO && Off < ME)
          return std::pair(MO, ME);
      }
    return std::nullopt;
  }

private:
  /// The root the debug records of \p V bind it to. \p Vetoed is set when a
  /// record binds it to another root, or to a pointer to another struct or a
  /// union: on some path it points there, and no rule may type it.
  std::optional<unsigned> fromDebugRecords(Value *V, bool &Vetoed) const {
    SmallVector<DbgValueInst *, 2> DVIs;
    SmallVector<DbgVariableRecord *, 2> DVRs;
    findDbgValues(DVIs, V, &DVRs);
    std::optional<unsigned> Out;
    bool Conflict = false;
    auto Consider = [&](const DILocalVariable *Var, const DIExpression *Expr,
                        bool ArgList) {
      if (ArgList || !Var || !Expr || Expr->getNumElements())
        return;
      if (const auto K = Model.rootOfPointerType(Var->getType())) {
        if (Out && *Out != *K)
          Conflict = true;
        Out = K;
      } else if (isDIPointerToAggregate(Var->getType())) {
        // The value is also said to point to another struct or a union: on
        // some path it does, and a root's test would read its owner there.
        Conflict = true;
      }
    };
    for (const DbgValueInst *D : DVIs)
      Consider(D->getVariable(), D->getExpression(), D->hasArgList());
    for (DbgVariableRecord *D : DVRs)
      if (D->isDbgValue())
        Consider(D->getVariable(), D->getExpression(), D->hasArgList());
    Vetoed = Conflict;
    return Conflict ? std::nullopt : Out;
  }

public:
  LoObjClassifier(const LoObjModel &Model, const DataLayout &DL)
      : Model(Model), DL(DL) {}

  /// The root type the pointer \p V points to, if the debug records or the
  /// member it was loaded from say so and nothing says otherwise. Merges are
  /// typeOfBase's: \p V is not a phi or a select.
  std::optional<unsigned> typeOf(Value *V) {
    if (!V->getType()->isPointerTy())
      return std::nullopt;
    const auto It = Memo.find(V);
    if (It != Memo.end())
      return It->second >= 0 ? std::optional<unsigned>(It->second)
                             : std::nullopt;
    Memo[V] = -2;
    SmallVector<unsigned, 2> Found;
    // Debug records bind variables to arguments and instructions; a constant
    // (a global) has none of its own. A veto holds against the member rule
    // too: the value loaded from a K * member is also used as another struct.
    bool Vetoed = false;
    if (isa<Argument>(V) || isa<Instruction>(V))
      if (const auto K = fromDebugRecords(V, Vetoed))
        Found.push_back(*K);
    if (Vetoed) {
      Memo[V] = -1;
      return std::nullopt;
    }
    if (auto *L = dyn_cast<LoadInst>(V); L && L->isSimple()) {
      const Decomposed D = decompose(L->getPointerOperand());
      if (const auto BK = typeOfBase(D.Base); BK && inBounds(*BK, D, 8)) {
        bool ViaArray = false;
        uint64_t ElemSize = 0;
        const DIType *T =
            diMemberAt(Model.Roots[*BK].CT, uint64_t(D.Off), ViaArray, ElemSize);
        if (T)
          if (const auto K = Model.rootOfPointerType(T))
            Found.push_back(*K);
      }
    }
    int Out = -1;
    if (!Found.empty() && llvm::all_equal(Found))
      Out = Found.front();
    Memo[V] = Out;
    return Out >= 0 ? std::optional<unsigned>(Out) : std::nullopt;
  }

  /// The root type of a value accesses are built on. As typeOf, except that a
  /// phi or a select is typed only by the merge rule: every incoming value is
  /// typed K (null, undef and poison carry no object and are skipped), and
  /// the merge's own records may only agree. A record says what a value is
  /// where the record sits; a merge has a different value on each path, so
  /// its record alone does not type it (audit A39, finding 1).
  std::optional<unsigned> typeOfBase(Value *B) {
    if (!B || !B->getType()->isPointerTy())
      return std::nullopt;
    if (!isa<PHINode>(B) && !isa<SelectInst>(B))
      return typeOf(B);
    const auto It = MemoBase.find(B);
    if (It != MemoBase.end())
      return It->second >= 0 ? std::optional<unsigned>(It->second)
                             : std::nullopt;
    MemoBase[B] = -2; // a cycle back to here gives no information
    SmallVector<Value *, 4> Ins;
    if (auto *Phi = dyn_cast<PHINode>(B))
      Ins.append(Phi->incoming_values().begin(), Phi->incoming_values().end());
    else
      Ins = {cast<SelectInst>(B)->getTrueValue(),
             cast<SelectInst>(B)->getFalseValue()};
    std::optional<unsigned> Common;
    bool All = true;
    for (Value *In : Ins) {
      if (In == B || isa<ConstantPointerNull>(In) || isa<UndefValue>(In))
        continue;
      const auto K = typeOfBase(In);
      if (!K || (Common && *Common != *K)) {
        All = false;
        break;
      }
      Common = K;
    }
    int Out = -1;
    if (All && Common) {
      // The merge's own records: absent, or the same root.
      bool Vetoed = false;
      const auto R = fromDebugRecords(B, Vetoed);
      if (!Vetoed && (!R || *R == *Common))
        Out = int(*Common);
    }
    MemoBase[B] = Out;
    return Out >= 0 ? std::optional<unsigned>(Out) : std::nullopt;
  }

  /// The root whose lock guards the plain access \p I, if any: an access
  /// into an object of a root type (outside its excluded members), or into
  /// the bytes a root's `bytes` member points to.
  std::optional<LoObjRoot> classify(Instruction *I) {
    Value *P = getLoadStorePointerOperand(I);
    // The base the address is built on, if its own type is known
    // (typeOfBase): a phi or a select whose incoming values are all of one
    // root type, null aside (GVN's PRE leaves one in a loop that reloads
    // pCur->pPage), is an object of that type at run time, and the test
    // reads its owner from that value. getUnderlyingObjects walks through it
    // to the loads and finds two.
    Value *O = nullptr;
    std::optional<unsigned> OK;
    if (Value *B = decompose(P).Base; B && (OK = typeOfBase(B))) {
      O = B;
    } else {
      SmallVector<const Value *, 4> Objs;
      getUnderlyingObjects(P, Objs, /*LI=*/nullptr, /*MaxLookup=*/12);
      if (Objs.size() != 1)
        return std::nullopt;
      O = const_cast<Value *>(Objs.front());
      OK = typeOfBase(O);
    }
    if (const auto K = OK) {
      const auto &R = Model.Roots[*K];
      // Within the object (a pointer reaching the root through a phi of
      // offsets cannot be bounded, so it is not guarded).
      const Decomposed D = decompose(P);
      const uint64_t Size =
          DL.getTypeStoreSize(getLoadStoreType(I)).getFixedValue();
      if (D.Base != O)
        return std::nullopt;
      const auto Range = inBounds(*K, D, Size);
      if (!Range)
        return std::nullopt;
      auto Overlaps = [&Range](uint64_t B, uint64_t E) {
        return Range->first < E && Range->second > B;
      };
      for (const auto &[B, E] : R.Excluded)
        if (Overlaps(B, E))
          return std::nullopt;
      // A store to the owner field or to the lock field keeps its check:
      // the test's answer is about the old value.
      if (isa<StoreInst>(I) &&
          ((!R.OwnerIsSelf && Overlaps(R.OwnerOffset, R.OwnerOffset + 8)) ||
           (R.Name == Model.LockTypeName &&
            Overlaps(Model.LockOffset, Model.LockOffset + 8))))
        return std::nullopt;
      return LoObjRoot{O, *K};
    }
    if (auto *L = dyn_cast<LoadInst>(O); L && L->isSimple()) {
      const Decomposed D = decompose(L->getPointerOperand());
      if (!D.var() && D.Off >= 0)
        if (const auto K = typeOfBase(D.Base))
          if (Model.Roots[*K].BytesFields.contains(uint64_t(D.Off)))
            return LoObjRoot{D.Base, *K};
    }
    // The bytes a param directive's pointer parameter points to: guarded by
    // the root parameter's owner.
    if (const auto *A = dyn_cast<Argument>(O))
      if (const auto It = Model.ParamBytes.find(A);
          It != Model.ParamBytes.end())
        return LoObjRoot{It->second.first, It->second.second};
    return std::nullopt;
  }
};

} // namespace

namespace {
// -tsan-inline-hot-list, read once per process: "line:column" to the path
// suffixes listed with it. A location matches if its line and column are
// listed with a suffix of its path (directory and file, dots removed) that
// starts at a '/'. A location with line 0 never matches.
struct HotList {
  StringMap<SmallVector<std::string, 1>> ByLineCol;
  bool contains(const DILocation *DL) const {
    if (!DL || !DL->getLine())
      return false;
    auto It = ByLineCol.find(
        (Twine(DL->getLine()) + ":" + Twine(DL->getColumn())).str());
    if (It == ByLineCol.end())
      return false;
    SmallString<256> Full(DL->getFilename());
    if (!sys::path::is_absolute(Full)) {
      Full = DL->getDirectory();
      sys::path::append(Full, DL->getFilename());
    }
    sys::path::remove_dots(Full, /*remove_dot_dot=*/true);
    const StringRef P = Full;
    for (const std::string &S : It->second)
      if (P.ends_with(S) &&
          (P.size() == S.size() || P[P.size() - S.size() - 1] == '/'))
        return true;
    return false;
  }
};
} // namespace

static const HotList *getHotList() {
  if (ClInlineHotList.empty())
    return nullptr;
  static std::optional<HotList> L;
  if (!L) {
    L.emplace();
    auto Buf = MemoryBuffer::getFile(ClInlineHotList);
    if (!Buf)
      report_fatal_error(Twine("-tsan-inline-hot-list: cannot read ") +
                             ClInlineHotList,
                         /*gen_crash_diag=*/false);
    SmallVector<StringRef> Lines;
    (*Buf)->getBuffer().split(Lines, '\n', -1, /*KeepEmpty=*/false);
    for (StringRef Line : Lines) {
      Line = Line.trim();
      if (Line.empty() || Line.starts_with("#"))
        continue;
      auto [Rest, Col] = Line.rsplit(':');
      auto [Path, Ln] = Rest.rsplit(':');
      unsigned LnN, ColN;
      if (Path.empty() || Ln.getAsInteger(10, LnN) ||
          Col.getAsInteger(10, ColN) || !LnN)
        report_fatal_error(Twine("-tsan-inline-hot-list: bad line: ") + Line,
                           /*gen_crash_diag=*/false);
      L->ByLineCol[(Twine(LnN) + ":" + Twine(ColN)).str()].push_back(
          Path.str());
    }
  }
  return &*L;
}

namespace {

//===----------------------------------------------------------------------===//
// Phase guard (-tsan-phase-guard-spec; redis-phase-guard.md). The main thread
// skips its plain checks (the fast state's single bit, tested in front of the
// inline check under -tsan-inline-hit-test-skip-single=fs) while every other
// live thread is parked and acknowledged; the runtime decides that from its
// own clocks. The compiler's part: register the park objects, mark the park
// regions after checking them, keep the checks of excluded objects out of
// the skip, and turn the guard off at run time when a check fails.
//===----------------------------------------------------------------------===//

const char kTsanPhaseCtorName[] = "tsan.phase_ctor";

/// The constructor insertPhaseGuardCtor made, by its mark: a program function
/// may hold the name, and the new one is then renamed (A52 L1).
static Function *phaseCtor(Module &M) {
  if (Function *F = M.getFunction(kTsanPhaseCtorName);
      F && F->getMetadata("tsan.phase.ctor"))
    return F;
  for (Function &F : M)
    if (F.getMetadata("tsan.phase.ctor"))
      return &F;
  return nullptr;
}

struct PhaseSpec {
  /// A global, or a member of one (a dotted path, resolved through debug
  /// info); for an array, every element.
  struct ObjRef {
    std::string Global, Field;
    /// "@OFFSET:SIZE": where the member lies, for modules that only declare the
    /// global (no debug info there); the defining module checks the numbers
    /// against its debug info.
    std::optional<std::pair<uint64_t, uint64_t>> At;
  };
  SmallVector<ObjRef, 4> Atomics, Mutexes;
  SmallVector<std::pair<ObjRef, ObjRef>, 2> Conds; // a cond and its mutex
  StringSet<> LatchFunctions;
  /// Thread start routines whose start-up region (entry to the first release)
  /// may get latches in front of what fails its check, and is then attested
  /// (spec "start-routine"); a start routine the spec does not name is
  /// attested only if its region passes as it stands.
  StringSet<> StartRoutines;
  /// A function that receives a lock-scoped pointer at an argument index; it
  /// must not capture it, other than by returning it (checked where the
  /// function is defined; the caller treats the result as the list).
  StringMap<SmallVector<unsigned, 2>> LockScopedHelpers;
  /// Functions a cond-parking thread's start may call: they touch only their
  /// arguments' pointees (reading) and their stack (checked where defined).
  StringSet<> StartupHelpers;
  /// Functions that return null or a new allocation no other pointer refers
  /// to (a lock-scoped slot's list: listCreate, zmalloc), checked where defined.
  StringSet<> Fresh;
  /// Pointer members whose pointees no module writes through them (a frozen
  /// string a handler reads).
  SmallVector<ObjRef, 2> Frozen;
  /// Globals whose initializers may hold an excluded member's address (the
  /// config table); every access in their module through a pointer loaded
  /// from them keeps its check. The value names the field of an entry that
  /// holds the member pointer (a member path, or @OFFSET); its module checks
  /// that every pointer loaded from that field stays an address there (A45b
  /// R11).
  StringMap<std::string> ConfigTables;
  /// Signal handlers that return: their accesses must be to excluded objects.
  StringSet<> Handlers;
  /// Globals touched only under a mutex (bio's job lists, by index): the
  /// global, and its mutex array.
  StringMap<std::string> LockScoped;
  /// An object whose accesses by the main thread stay checked: all of them
  /// (true), or its writes only, as every region only reads it (false).
  SmallVector<std::pair<ObjRef, bool>, 8> Excluded;
  uint64_t Hash = 0;
  std::string Error;
  /// No line at all, the file's or the record's (phaseInertIfEmpty).
  bool empty() const {
    return Atomics.empty() && Mutexes.empty() && Conds.empty() &&
           LatchFunctions.empty() && StartRoutines.empty() &&
           LockScopedHelpers.empty() && StartupHelpers.empty() &&
           Fresh.empty() && Frozen.empty() && ConfigTables.empty() &&
           Handlers.empty() && LockScoped.empty() && Excluded.empty();
  }
};

/// AUTO-BIO's derivation (phaseDeriveSpec): the candidate spec it is trying,
/// in place of the file's, and what the checks refused or asked for while it
/// tries one, in place of refusing.
static const PhaseSpec *PhaseSpecOverride = nullptr;
struct PhaseDeriveState {
  std::vector<std::string> Refusals;
  /// A lock-scoped list passed to a function at an argument index.
  SmallVector<std::pair<std::string, unsigned>, 4> HelperCands;
  /// A function a fresh check needed as fresh: a slot's value, or a callee
  /// of a fresh function's allocation.
  StringSet<> FreshCands;
  /// A function a startup helper calls that is defined in the program.
  StringSet<> HelperCallCands;
};
static PhaseDeriveState *PhaseDerive = nullptr;

/// The module's assembler text, once per module while AUTO-BIO's derivation
/// runs (it asks for every global, many times over); computed afresh
/// otherwise, as before.
static const std::string &phaseModuleAsm(const Module &M) {
  static const Module *For = nullptr;
  static std::string Asm;
  if (!PhaseDerive || For != &M) {
    Asm = collectModuleAsm(M);
    For = PhaseDerive ? &M : nullptr;
  }
  return Asm;
}

/// Parses a spec's text (the file's, and under AUTO-BIO the derived lines
/// after it).
static PhaseSpec phaseParseSpecText(const std::string &Text) {
  PhaseSpec Out;
  // The runtime compares the modules' hashes; 0 means "no spec".
  Out.Hash = xxh3_64bits(Text) | 1;
  auto Ref = [](StringRef S) {
    auto [G, F] = S.split('.');
    return PhaseSpec::ObjRef{G.str(), F.str(), std::nullopt};
  };
  SmallVector<StringRef, 32> Lines;
  StringRef(Text).split(Lines, '\n');
  for (unsigned N = 0; N < Lines.size(); ++N) {
    StringRef L = Lines[N].split('#').first.trim();
    if (L.empty())
      continue;
    SmallVector<StringRef, 4> W;
    L.split(W, ' ', -1, /*KeepEmpty=*/false);
    if (W[0] == "park-atomic" && W.size() == 2)
      Out.Atomics.push_back(Ref(W[1]));
    else if (W[0] == "park-mutex" && W.size() == 2)
      Out.Mutexes.push_back(Ref(W[1]));
    else if (W[0] == "park-cond" && W.size() == 3)
      Out.Conds.push_back({Ref(W[1]), Ref(W[2])});
    else if (W[0] == "start-routine" && W.size() == 2)
      Out.StartRoutines.insert(W[1]);
    else if (W[0] == "park-function") {
      // The park-region design is retired (audit A43); a spec that still
      // names park functions was written for it.
      Out.Error = (Twine(ClPhaseGuardSpec) + ":" + Twine(N + 1) +
                     ": park-function is retired; name a thread start routine "
                     "the runtime should count from its first release with "
                     "start-routine")
                        .str();
      return Out;
    }
    else if (W[0] == "latch-function" && W.size() == 2)
      Out.LatchFunctions.insert(W[1]);
    else if (W[0] == "lock-scoped-helper" && W.size() == 3) {
      unsigned Idx;
      if (W[2].getAsInteger(10, Idx)) {
        Out.Error = (Twine(ClPhaseGuardSpec) + ":" + Twine(N + 1) +
                       ": expected an argument index, got '" + W[2] + "'")
                          .str();
        return Out;
      }
      Out.LockScopedHelpers[W[1]].push_back(Idx);
    } else if (W[0] == "startup-helper" && W.size() == 2)
      Out.StartupHelpers.insert(W[1]);
    else if (W[0] == "fresh" && W.size() == 2)
      Out.Fresh.insert(W[1]);
    else if (W[0] == "config-table" && (W.size() == 2 || W.size() == 3))
      Out.ConfigTables[W[1]] = W.size() == 3 ? W[2].str() : "";
    else if (W[0] == "frozen" && (W.size() == 2 || W.size() == 3)) {
      PhaseSpec::ObjRef R = Ref(W[1]);
      if (W.size() == 3) {
        auto [O, Z] = W[2].drop_front(W[2].starts_with("@") ? 1 : 0).split(':');
        uint64_t Off, Size;
        if (!W[2].starts_with("@") || O.getAsInteger(0, Off) ||
            Z.getAsInteger(0, Size)) {
          Out.Error = (Twine(ClPhaseGuardSpec) + ":" + Twine(N + 1) +
                         ": expected @OFFSET:SIZE, got '" + W[2] + "'")
                            .str();
          return Out;
        }
        R.At = {Off, Size};
      }
      Out.Frozen.push_back(R);
    }
    else if (W[0] == "handler" && W.size() == 2)
      Out.Handlers.insert(W[1]);
    else if (W[0] == "lock-scoped" && W.size() == 3)
      Out.LockScoped[W[1]] = W[2].str();
    else if ((W[0] == "exclude-all" || W[0] == "exclude-writes") &&
             (W.size() == 2 || W.size() == 3)) {
      PhaseSpec::ObjRef R = Ref(W[1]);
      if (W.size() == 3) {
        auto [O, Z] = W[2].drop_front(W[2].starts_with("@") ? 1 : 0).split(':');
        uint64_t Off, Size;
        if (!W[2].starts_with("@") || O.getAsInteger(0, Off) ||
            Z.getAsInteger(0, Size)) {
          Out.Error = (Twine(ClPhaseGuardSpec) + ":" + Twine(N + 1) +
                         ": expected @OFFSET:SIZE, got '" + W[2] + "'")
                            .str();
          return Out;
        }
        R.At = {Off, Size};
      }
      Out.Excluded.push_back({R, W[0] == "exclude-all"});
    } else {
      Out.Error = (Twine(ClPhaseGuardSpec) + ":" + Twine(N + 1) +
                     ": cannot parse '" + L + "'")
                        .str();
      return Out;
    }
  }
  return Out;
}

/// The spec named by -tsan-phase-guard-spec, read once; nullptr without one.
const PhaseSpec *phaseSpec() {
  if (PhaseSpecOverride)
    return PhaseSpecOverride;
  static std::optional<PhaseSpec> Spec;
  if (ClPhaseGuardSpec.empty())
    return nullptr;
  if (Spec)
    return &*Spec;
  auto Buf = MemoryBuffer::getFile(ClPhaseGuardSpec);
  if (!Buf) {
    Spec.emplace();
    Spec->Error = "cannot read " + ClPhaseGuardSpec;
    return &*Spec;
  }
  // AUTO-BIO: the lines the whole-program pass derived, from the record, after
  // the file's (each checked here as the file's are). Every unit that reads
  // them reads the same lines, and they are part of the hash, so a unit
  // compiled with another spec fails the runtime's hash check.
  std::string Text = (*Buf)->getBuffer().str();
  if (ClPhaseDerive && !ClPhaseConfigTableProof)
    report_fatal_error("tsan phase guard: -tsan-phase-derive needs "
                       "-tsan-phase-config-table-proof",
                       /*gen_crash_diag=*/false);
  if (ClPhaseDerive && !TsanWholeProgram) {
    std::ifstream In;
    std::string Derived, Line;
    std::optional<std::string> Want, WantBase;
    if (TsanUseAnalysisSummaries && openSummary(In, "phase_summary.txt"))
      while (std::getline(In, Line)) {
        if (StringRef(Line).starts_with("phase-derived-spec "))
          Want = Line.substr(19);
        else if (StringRef(Line).starts_with("phase-derived-base "))
          WantBase = Line.substr(19);
        else if (StringRef(Line).starts_with("phase-derived "))
          Derived += Line.substr(14) + "\n";
      }
    // The lines were derived on top of a base spec: this unit's must be it
    // (A60 L3).
    if (WantBase && *WantBase != utohexstr(xxh3_64bits((*Buf)->getBuffer()))) {
      Spec.emplace();
      Spec->Error = "-tsan-phase-derive: the whole-program record was derived "
                    "on top of another spec file";
      return &*Spec;
    }
    if (!Want || !WantBase || *Want != utohexstr(xxh3_64bits(Derived))) {
      Spec.emplace();
      Spec->Error = Want ? "-tsan-phase-derive: the whole-program record's "
                           "derived lines do not match their digest"
                         : "-tsan-phase-derive: no derived spec in the "
                           "whole-program record";
      return &*Spec;
    }
    Text += "\n" + Derived;
  }
  Spec = phaseParseSpecText(Text);
  return &*Spec;
}

/// The empty-record rule (6 Oct): with -tsan-phase-derive, a spec with no
/// line, neither the file's nor the whole-program record's, compiles the
/// module exactly as without the phase line. The phase options are reset to
/// their defaults before either pass reads them, so no __tsan_phase_init is
/// emitted and the runtime latches off at initialization (plain-init) with
/// its hooks off. Every program is compiled with the same options; where the
/// whole-program analysis finds no quiet-thread structure, the compiler emits
/// nothing, and the guard's cost (the hoisted skip-bit reads, the quiet words,
/// a quiet start and end at every blocking release until self-off; FFmpeg's
/// cc leg, 0.978) is not paid.
///
/// Keyed on the derivation, not on the spec alone: without -tsan-phase-derive
/// an empty spec keeps the guard, since the main thread still skips while the
/// others are quiet and acknowledged through synchronization (the empty-spec
/// tests exercise it). Sound by construction: it only removes skips. A spec or
/// record that fails to load keeps its refusal, and the whole-program pass,
/// which derives the record, is left alone. -tsan-phase-empty-inert=false
/// turns the rule off.
///
/// A module the guard is active in gets skip-single=fs unless it was given,
/// and calls the phase entries (R3) where it does not inline the hit test, so
/// the guard needs no -tsan-inline-hit-test (6 Oct); the phase options alone
/// are then the whole configuration line, and an inert module keeps the
/// program's own line exactly.
/// Set by phaseInertIfEmpty: a phase spec loaded without error and the module
/// not inert (R3's phase entries are emitted only then).
static bool PhaseGuardActive = false;
static void phaseInertIfEmpty() {
  static bool Done = false;
  if (Done)
    return;
  Done = true;
  if (ClPhaseGuardSpec.empty() || PhaseSpecOverride || TsanWholeProgram)
    return;
  const PhaseSpec *S = phaseSpec();
  if (!S || !S->Error.empty())
    return;
  if (ClPhaseEmptyInert && ClPhaseDerive && S->empty()) {
    ClPhaseGuardSpec = "";
    ClPhaseQuietWords = false;
    ClPhaseHoistFront = false;
    ClPhaseDerive = false;
    ClPhaseRegisterExcluded = false;
    ClPhaseConfigTableProof = false;
    return;
  }
  // The guard is active in this module. The main thread's skip is the fast
  // state's single bit, which the runtime's plain entries do not obey; the
  // inline =fs test obeys it, and so do the phase entries (R3), which the
  // module calls where it does not inline the test. So skip-single=fs is
  // implied unless given, and the inline hit test is left to the module's own
  // line: one the guard is inert in keeps that line exactly.
  PhaseGuardActive = true;
  if (!ClInlineHitTestSkipSingle.getNumOccurrences())
    ClInlineHitTestSkipSingle = SkipSingle::Fs;
}

/// Where a spec object lies: Count copies, Stride apart, of Size bytes at
/// G + Offset.
struct PhaseLoc {
  GlobalVariable *G = nullptr;
  uint64_t Offset = 0, Size = 0, Count = 1, Stride = 0;
  /// The top-level member that holds it (the whole element for a global
  /// named without a member), when known: from debug info, or the member
  /// itself for a one-level path.
  uint64_t TopOffset = 0, TopSize = 0;
  bool TopKnown = false;
  /// A reference to the whole object (no member path): every byte of every
  /// element (phaseOnlyExcluded).
  bool Whole = false;
};

DIType *stripPhaseDIType(DIType *T) {
  while (auto *D = dyn_cast_or_null<DIDerivedType>(T)) {
    const unsigned Tag = D->getTag();
    if (Tag != dwarf::DW_TAG_typedef && Tag != dwarf::DW_TAG_const_type &&
        Tag != dwarf::DW_TAG_volatile_type && Tag != dwarf::DW_TAG_atomic_type)
      break;
    T = D->getBaseType();
  }
  return T;
}

/// How a global divides into entries: Count entries, Stride bytes apart. An
/// IR array says so itself. A defined global whose IR type is a literal
/// struct may be a C array whose entries the IR types differently (a table of
/// unions initialized per entry, Redis's static_configs): then only the debug
/// info tells, and a global without it, or whose debug info disagrees with
/// its size, is refused rather than taken for one object.
static bool phaseTableLayout(const GlobalVariable &G, uint64_t &Stride,
                             uint64_t &Count, std::string &Why) {
  const DataLayout &DL = G.getParent()->getDataLayout();
  Type *Ty = G.getValueType();
  if (auto *AT = dyn_cast<ArrayType>(Ty)) {
    Stride = DL.getTypeAllocSize(AT->getElementType());
    Count = AT->getNumElements();
    return true;
  }
  const uint64_t Size = DL.getTypeAllocSize(Ty);
  Stride = Size;
  Count = 1;
  const auto *ST = dyn_cast<StructType>(Ty);
  if (!ST || !ST->isLiteral() || G.isDeclaration())
    return true; // a named type: one object
  SmallVector<DIGlobalVariableExpression *, 1> GVEs;
  G.getDebugInfo(GVEs);
  if (GVEs.empty()) {
    Why = (G.getName() + " has a literal struct type and no debug info to "
                         "tell whether it is a table")
              .str();
    return false;
  }
  const auto *CT = dyn_cast_or_null<DICompositeType>(
      stripPhaseDIType(GVEs[0]->getVariable()->getType()));
  if (!CT || CT->getTag() != dwarf::DW_TAG_array_type)
    return true; // a struct after all
  const DIType *ET = stripPhaseDIType(CT->getBaseType());
  const uint64_t ESize = ET ? ET->getSizeInBits() / 8 : 0;
  if (!ESize || Size % ESize != 0 || (CT->getSizeInBits() &&
                                      CT->getSizeInBits() / 8 != Size)) {
    Why = (G.getName() + "'s debug info disagrees with its size").str();
    return false;
  }
  Stride = ESize;
  Count = Size / ESize;
  return true;
}

/// Resolves R in M. No global of that name in M: G stays null and Why empty
/// (the object lives in another module). A member that cannot be found: Why.
PhaseLoc resolvePhaseRef(Module &M, const PhaseSpec::ObjRef &R,
                         std::string &Why, bool OwnExtent = false) {
  PhaseLoc Loc;
  GlobalVariable *G = M.getGlobalVariable(R.Global, /*AllowInternal=*/true);
  if (!G)
    return Loc;
  // A declaration's IR type may understate the object: an incomplete struct
  // (opaque, unsized), a flexible array member ({ i32, [0 x i64] } here, 24
  // bytes where it is defined), an array declared with a smaller bound. So a
  // declaration never bounds the object (A52 H1, as phaseAutoAdmitted has it):
  // a whole-object reference covers every offset; a member path keeps its
  // place, from the spec, with the object's extent unknown; and a member path
  // on a declared array refuses, as its elements cannot be counted here.
  // A definition the linker may replace (weak, common) is the same: another
  // unit's strong definition may be the larger object that is linked (A53
  // M1). Registration alone asks for the definition's own extent (OwnExtent):
  // when it is the copy linked, that is right, and otherwise the strong
  // definer registers its own.
  const uint64_t Unbounded = uint64_t(1) << 62;
  // A member of no bytes, or one ending above the unbounded extent, covers
  // nothing or wraps the signed compares (A53 L3).
  auto BadMember = [&]() {
    if (R.Field.empty() || (Loc.Size && Loc.Offset <= Unbounded &&
                            Loc.Size <= Unbounded - Loc.Offset))
      return false;
    Why = (Twine(R.Global) + "." + R.Field + " at @" + Twine(Loc.Offset) + ":" +
           Twine(Loc.Size) + " is empty or ends above 2^62")
              .str();
    return true;
  };
  if (G->isDeclaration() || (!OwnExtent && G->isInterposable())) {
    Loc.Count = 1;
    Loc.Stride = Unbounded;
    if (R.Field.empty()) {
      Loc.Size = Loc.TopSize = Unbounded;
      Loc.TopKnown = true;
      Loc.Whole = true;
      Loc.G = G;
      return Loc;
    }
    if (isa<ArrayType>(G->getValueType())) {
      Why = R.Global + " is an array this unit does not bound, so its " +
            "elements' ." + R.Field + " cannot be counted here";
      return Loc;
    }
    if (!R.At) {
      Why = R.Global +
            (G->isDeclaration() ? " is only declared here"
                                : " may be replaced at link time") +
            ", so ." + R.Field + " needs @OFFSET:SIZE";
      return Loc;
    }
    Loc.Offset = R.At->first;
    Loc.Size = R.At->second;
    Loc.TopOffset = Loc.Offset;
    Loc.TopSize = Loc.Size;
    Loc.TopKnown = !StringRef(R.Field).contains('.');
    if (BadMember())
      return Loc;
    Loc.G = G;
    return Loc;
  }
  if (!phaseTableLayout(*G, Loc.Stride, Loc.Count, Why))
    return Loc;
  // A zero-length array defined here ([0 x T], a GNU extension): its element
  // count is unknown. A whole-object reference covers every offset, as an
  // admitted declaration does (phaseAutoAdmitted); a member path names a
  // member of each element, and the elements cannot be counted (A51 H1).
  if (const auto *AT = dyn_cast<ArrayType>(G->getValueType());
      AT && AT->getNumElements() == 0) {
    if (!R.Field.empty()) {
      Why = R.Global + " is an array without a bound in this unit, so its " +
            "elements' ." + R.Field + " cannot be counted";
      return Loc;
    }
    Loc.Count = 1;
    Loc.Stride = Loc.Size = Loc.TopSize = uint64_t(1) << 62;
    Loc.TopKnown = true;
    Loc.Whole = true;
    Loc.G = G;
    return Loc;
  }
  {
    const DataLayout &DL = M.getDataLayout();
    Type *Ty = G->getValueType();
    if (auto *AT = dyn_cast<ArrayType>(Ty))
      Loc.Size = DL.getTypeStoreSize(AT->getElementType());
    else
      Loc.Size = Loc.Count == 1 ? uint64_t(DL.getTypeStoreSize(Ty)) : Loc.Stride;
  }
  Loc.TopSize = Loc.Size;
  Loc.TopKnown = true;
  if (!R.Field.empty()) {
    SmallVector<DIGlobalVariableExpression *, 1> GVEs;
    G->getDebugInfo(GVEs);
    if (GVEs.empty()) {
      if (!R.At) {
        Why = "no debug info for " + R.Global + ", needed for ." + R.Field +
              " (give @OFFSET:SIZE)";
        return Loc;
      }
      Loc.Offset = R.At->first;
      Loc.Size = R.At->second;
      Loc.TopOffset = Loc.Offset;
      Loc.TopSize = Loc.Size;
      Loc.TopKnown = !StringRef(R.Field).contains('.');
      if (BadMember())
        return Loc;
      Loc.G = G;
      return Loc;
    }
    DIType *T = stripPhaseDIType(GVEs[0]->getVariable()->getType());
    if (auto *CT = dyn_cast_or_null<DICompositeType>(T);
        CT && CT->getTag() == dwarf::DW_TAG_array_type)
      T = stripPhaseDIType(CT->getBaseType());
    SmallVector<StringRef, 4> Path;
    StringRef(R.Field).split(Path, '.');
    for (StringRef Name : Path) {
      auto *CT = dyn_cast_or_null<DICompositeType>(T);
      DIDerivedType *Member = nullptr;
      if (CT)
        for (DINode *E : CT->getElements())
          if (auto *D = dyn_cast<DIDerivedType>(E);
              D && D->getTag() == dwarf::DW_TAG_member && D->getName() == Name)
            Member = D;
      if (!Member) {
        Why = "no member " + R.Field + " in " + R.Global;
        return Loc;
      }
      Loc.Offset += Member->getOffsetInBits() / 8;
      Loc.Size = divideCeil(Member->getSizeInBits(), 8);
      if (Name.data() == Path.front().data()) {
        Loc.TopOffset = Loc.Offset;
        Loc.TopSize = Loc.Size;
      }
      T = stripPhaseDIType(Member->getBaseType());
    }
    if (R.At && (R.At->first != Loc.Offset || R.At->second != Loc.Size)) {
      Why = (Twine(R.Global) + "." + R.Field + " lies at @" +
             Twine(Loc.Offset) + ":" + Twine(Loc.Size) + ", the spec says @" +
             Twine(R.At->first) + ":" + Twine(R.At->second))
                .str();
      return Loc;
    }
    if (BadMember())
      return Loc;
  }
  Loc.Whole = R.Field.empty();
  // A whole reference covers every byte of each element, its padding too: a
  // long double's store size is 10 of its 16 bytes, and bytes 10-15 must lie
  // in a copy as the unbounded declaration and phaseOnlyExcluded have it
  // (A55 L1; phaseAutoAdmitted already uses the alloc size).
  if (Loc.Whole)
    Loc.Size = Loc.Stride;
  Loc.G = G;
  return Loc;
}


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
  /// -tsan-evconf-ranges: guard memory intrinsic \p I, whose destination is
  /// \p Dst (and source \p Src, or null for a memset), by event-loop
  /// confinement. True when it did, having replaced \p I.
  bool evconfGuardRange(Instruction *I, Value *Dst, Value *Src,
                        InstrumentationIRBuilder &IRB);
  /// -tsan-evconf-intercept: guard call \p CI to the C library's memchr,
  /// strlen, bcmp or memcmp by event-loop confinement. True when it did,
  /// having replaced \p CI.
  bool evconfGuardCall(CallInst *CI, const TargetLibraryInfo &TLI);
  bool instrumentInterceptedCalls(
      CallInst *CI, const TargetLibraryInfo &TLI,
      EscapeAnalysisGlobalInfo *EAIGlobal);
  bool
  instrumentMemIntrinsic(Instruction *I, const TargetLibraryInfo &TLI,
                         EscapeAnalysisGlobalInfo *EAIGlobal);
  /// Whether EA lets memory intrinsic \p I run with the interceptors toggled
  /// off: the program leaves the libc function to libc and no pointer
  /// argument has escaped.
  bool memIntrinsicToggleOK(Instruction *I, const TargetLibraryInfo &TLI,
                            EscapeAnalysisGlobalInfo *EAIGlobal);
  /// memIntrinsicToggleOK for each of the function's intrinsics, taken before
  /// any is instrumented: -tsan-evconf-ranges splits blocks, and EA keeps its
  /// per-block states for the original blocks only (audit A46b DL2).
  DenseMap<const Instruction *, bool> MemIntrinToggle;
  /// The calls EA's interceptor toggle took in the current function.
  SmallPtrSet<const CallInst *, 8> EAToggledCalls;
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
  /// -tsan-de-all-paths: after dominance, cover an access whose location every
  /// path has checked since the last instruction that may release.
  void eliminateInstrByAllPaths(SmallVectorImpl<InstructionInfo> &AllInstr,
                                const TargetLibraryInfo &TLI);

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
  /// Removal mode: the accesses dominance removed, each with the root of its
  /// cover chain. While the root's check stays, the location is checked at the
  /// removed access's own point with nothing between that may release, so the
  /// all-paths dataflow may take it as a check there (-tsan-de-all-paths).
  SmallVector<std::pair<Instruction *, Instruction *>, 16> DERemovedByDom;
  /// Covers whose covered checks removal mode deleted: if a write, its check
  /// keeps its record when it reports (audit A38, F1).
  SmallPtrSet<const Instruction *, 16> DEKeepCover;
  /// Phase guard: the excluded objects of the current module, and whether all
  /// accesses (true) or only writes (false) to each stay checked.
  SmallVector<std::pair<PhaseLoc, bool>, 8> PhaseExcl;
  bool phaseExcluded(Value *Addr, uint64_t Size, bool IsWrite);
  bool phaseOnlyExcluded(Value *Addr, uint64_t Size, bool NeedAll);
  /// Phase guard: the registered mutexes of the current module (park-mutex,
  /// and each park cond's mutex), which a start routine may lock.
  SmallVector<PhaseLoc, 4> PhaseMutexLocs;
  /// Phase guard: accesses whose checks stay in front of the skip for a reason
  /// found per instruction (a lock-scoped access outside its lock); and, in the
  /// module of a config table, every access through a loaded pointer.
  SmallPtrSet<const Instruction *, 16> PhaseNoSkipInsts;
  /// Phase guard: accesses to a lock-scoped object that the must-held lockset
  /// proves are under the object's mutex of the same index (the global itself,
  /// or through a header loaded from it). They go to __tsan_phase_ls_read/
  /// write: recorded as usual, and never ending a quiet thread's quiet period
  /// (every access to the object is under its mutex, so it is ordered with the
  /// main thread's either way).
  SmallPtrSet<const Instruction *, 16> PhaseLsInsts;
  /// -tsan-phase-hoist-front: per access, the single bit as read at the last
  /// point before it that may follow a change (the function's entry, or the
  /// last call or atomic operation); and the reads and phis inserted for it,
  /// erased when nothing uses them.
  DenseMap<const Instruction *, Value *> PhaseSingleAt;
  SmallVector<Instruction *, 16> PhaseSingleInserted;
  void phaseHoistSingle(Function &F, ArrayRef<InstructionInfo> Accesses);
  void phaseHoistCleanup();
  bool PhaseConfigModule = false;
  /// Latch calls guarded by a pointer being non-null, inserted at the end like
  /// the unparks (they need a branch).
  SmallVector<std::pair<Instruction *, Value *>, 2> PhaseCondLatches;
  void phaseLockScope(Function &F);
  void phaseCheckHelpers(Function &F);
  bool phaseCheckHandler(Function &F);
  void phaseCheckFrozen(Function &F);
  unsigned phaseStartRegion(Function &F, bool Latches);
  /// The instructions that ended the last start region walked.
  SmallVector<Instruction *, 4> PhaseRegionEnds;
  /// AUTO-BIO's derivation: each instruction of a start region that fails its
  /// check, and whether it is a startup helper's argument (a latch only when
  /// the argument is not null).
  std::vector<std::pair<Instruction *, bool>> *PhaseFailsOut = nullptr;
  void phaseStartRoutine(Function &F);
  void phaseInsertCondLatches();

public:
  /// AUTO-BIO: the spec lines a whole-program rule derives for the linked
  /// module Mod, on top of the spec given (phaseDeriveSpec).
  std::vector<std::string> phaseDeriveSpec(Module &Mod);
  std::vector<std::string>
  phaseDeriveRound(Module &Mod, StringSet<> &NoRoutine,
                   std::set<std::pair<std::string, std::string>> &NoLs,
                   StringSet<> &NoExcl, bool &Again);

private:
  /// -tsan-de-no-assumed-finite, post-dominance: the current function's loop
  /// counts computed without assumed finiteness.
  DenseMap<const Loop *, std::pair<bool, bool>> NoAssumedFiniteCounts;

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
  /// -tsan-lo-obj-spec, the current function: the run-time lock tests, each
  /// placed in front of the first access it serves, and the test that serves
  /// each guarded access.
  struct LoObjGuard {
    Instruction *At;
    Value *Root;
    unsigned Type;
    Value *Elide = nullptr; // "the owner's lock is held", once emitted
  };
  SmallVector<LoObjGuard, 8> LoObjGuards;
  DenseMap<const Instruction *, unsigned> LoObjGuardOf;
  FunctionCallee TsanLoObjHeld;
  FunctionCallee TsanLoObjHeldOrPrivate;
  void planLoObj(Function &F, ArrayRef<InstructionInfo> Accesses,
                 const TargetLibraryInfo &TLI, DominatorTree *DT,
                 LoopInfo *LI, ScalarEvolution *SE);
  void emitLoObjGuards(Function &F, ArrayRef<InstructionInfo> Accesses);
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
  /// R3: __tsan_phase_read/write{1,2,4,8}, the plain entries the runtime skips
  /// while the fast state's single bit is set; declared and called only where
  /// PhaseEntryTarget holds.
  FunctionCallee TsanPhaseRead[kNumberOfAccessSizes - 1];
  FunctionCallee TsanPhaseWrite[kNumberOfAccessSizes - 1];
  bool PhaseEntryTarget = false;
  GlobalVariable *TsanThreadPlaceholder = nullptr;
  /// -tsan-inline-thr-cse: the function's ThreadState, a stack slot until
  /// finishThrCache promotes it.
  AllocaInst *ThrCache = nullptr;
  Value *emitThrLoad(IRBuilder<> &IRB, bool Volatile);
  Value *loadThr(IRBuilder<> &IRB, bool Volatile);
  void finishThrCache(Function &F);
  bool InlineHitTestTarget = false;
  // -tsan-inline-func-entry-exit on a target whose runtime layout the inline
  // form hard-codes.
  bool InlineFuncEntryExitTarget = false;
  /// EA's interceptor toggle goes through __tsan_thread_placeholder, which the
  /// runtime defines everywhere but on Darwin; there the interceptor stays.
  bool InterceptorToggleTarget = false;
  GlobalVariable *threadPlaceholder(Module &M);
  bool programLeavesLibcall(const Module &M, StringRef Name);
  void inlineFuncEntryExit(CallInst *Call, Value *PC);
  void feSinkCensus(Function &F, ArrayRef<WeakTrackingVH> Accesses,
                    ArrayRef<bool> InEntryBlock);
  int sinkFuncEntryExit(Function &F, bool InlineHere);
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
  // -tsan-inline-hit-test-skip-single-unsound-control: the single-mode flag
  // read at the current function's entry.
  Value *SingleAtEntry = nullptr;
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
  FunctionCallee MemmoveNoSrcFn, MemcpyNoSrcFn;
  FunctionCallee TsanReadRangeAll, TsanWriteRangeAll;
  /// -tsan-evconf-ranges: a covered copy's source, when it is not covered.
  FunctionCallee TsanReadRange;
  // -tsan-de-merge's checks, by log2 of the run's size (1-3).
  FunctionCallee TsanReadMerged[kNumberOfAccessSizes];
  FunctionCallee TsanWriteMerged[kNumberOfAccessSizes];

  // Instrinsics for disabling/enabling instrumentation
  // for specific code section
  FunctionCallee TsanDisableFn, TsanEnableFn;
};

static uint64_t phaseProgramHash();

void insertModuleCtor(Module &M) {
  // Phase guard: a module built for it initializes the runtime through
  // __tsan_phase_init, which reports its word format and spec hash in the same
  // call. Any other module calls __tsan_init, and the runtime refuses the quiet
  // mode for the process when one does: a module that does not report keeps
  // the ignore bit in its inline words. Other modules' code is unchanged.
  if (ClPhaseQuietWords || !ClPhaseGuardSpec.empty()) {
    LLVMContext &C = M.getContext();
    Type *I64 = Type::getInt64Ty(C), *I32 = Type::getInt32Ty(C);
    // Features: bit 0, the inline words drop the ignore bit, which the quiet
    // mode needs of every module; bit 1, the module skips on the front test,
    // so its spec hash must be the program's.
    // Bit 0 only where every word drops the ignore bit: the _pm and batch
    // entries build theirs from the full fast state (A45a M3).
    // Bit 2: the module registered the objects the range skip must keep
    // checked (excluded and lock-scoped ones, kinds 4 and 5); the runtime
    // skips ranges only if every module says so (A47a M2).
    unsigned Features =
        (ClPhaseQuietWords && !ClPreserveMostEntries && !ClBatchChecks ? 1 : 0) |
        (ClInlineHitTestSkipSingle == SkipSingle::Fs ? 2 : 0) |
        (ClPhaseRegisterExcluded ? 4 : 0);
    getOrCreateSanitizerCtorAndInitFunctions(
        M, kTsanModuleCtorName, "__tsan_phase_init", {I64, I32},
        {ConstantInt::get(I64, phaseProgramHash()),
         ConstantInt::get(I32, Features)},
        [&](Function *Ctor, FunctionCallee) {
          appendToGlobalCtors(M, Ctor, 0);
        });
    return;
  }
  getOrCreateSanitizerCtorAndInitFunctions(
      M, kTsanModuleCtorName, kTsanInitName, /*InitArgTypes=*/{},
      /*InitArgs=*/{},
      // This callback is invoked when the functions are created the first
      // time. Hook them into the global ctors list in that case:
      [&](Function *Ctor, FunctionCallee) { appendToGlobalCtors(M, Ctor, 0); });
}

/// LO-OBJ-G: tell the runtime that this program tests owners' locks, so that
/// it runs the lock, unlock and free hooks behind those tests; a program
/// without such a module pays one load for each.
void insertLoObjCtor(Module &M) {
  getOrCreateSanitizerCtorAndInitFunctions(
      M, kTsanLoObjCtorName, kTsanLoObjEnableName,
      /*InitArgTypes=*/{}, /*InitArgs=*/{},
      [&](Function *Ctor, FunctionCallee) { appendToGlobalCtors(M, Ctor, 0); });
}

/// G-EA: tell the runtime, before any thread starts, that private answers may
/// be given, so that every free from then on is fenced against them.
void insertLoObjPrivateCtor(Module &M) {
  getOrCreateSanitizerCtorAndInitFunctions(
      M, kTsanLoObjPrivateCtorName, kTsanLoObjPrivateEnableName,
      /*InitArgTypes=*/{}, /*InitArgs=*/{},
      [&](Function *Ctor, FunctionCallee) { appendToGlobalCtors(M, Ctor, 0); });
}

/// A __tsan_phase_* entry: it neither throws nor unwinds, so calls to it stay
/// calls (instrumentation turns a call that may unwind into an invoke).
FunctionCallee phaseEntry(Module &M, StringRef Name, Type *Ret,
                          ArrayRef<Type *> Params = {}) {
  FunctionCallee FC =
      M.getOrInsertFunction(Name, FunctionType::get(Ret, Params, false));
  if (auto *Fn = dyn_cast<Function>(FC.getCallee()))
    Fn->addFnAttr(Attribute::NoUnwind);
  return FC;
}

/// A failed phase-guard check: an error under -tsan-phase-guard-strict; else a
/// warning and a call to __tsan_phase_latch_off in the module's phase
/// constructor, which turns the guard off for the whole process.
void phaseRefuse(Module &M, const Twine &Why) {
  if (PhaseDerive) {
    PhaseDerive->Refusals.push_back(Why.str());
    return;
  }
  if (ClPhaseGuardStrict)
    report_fatal_error("tsan phase guard refused: " + Why,
                       /*gen_crash_diag=*/false);
  errs() << "warning: tsan phase guard refused: " << Why
         << "; the guard is turned off at run time\n";
  Function *Ctor = phaseCtor(M);
  if (!Ctor || Ctor->getMetadata("tsan.phase.refused"))
    return;
  Ctor->setMetadata("tsan.phase.refused", MDNode::get(M.getContext(), {}));
  IRBuilder<> IRB(Ctor->getEntryBlock().getTerminator());
  IRB.CreateCall(phaseEntry(M, "__tsan_phase_latch_off", IRB.getVoidTy()));
}

/// A call to the config-table compare's helper (phaseInsertConfigCompares): it
/// touches nothing of the program and either returns or turns the guard off,
/// so the region checks pass over it as over a latch.
static bool phaseLatchIfCall(const CallBase *CB) {
  const Function *Callee = CB->getCalledFunction();
  return Callee && Callee->hasLocalLinkage() &&
         Callee->getName() == "tsan.phase_latch_if" &&
         Callee->getMetadata("tsan.phase.helper"); // the pass's own (A51 L3)
}

/// A function this module checked for the spec (kind 1, a start routine whose
/// start-up region is safe; kind 2, a returning signal handler): a call to
/// __tsan_phase_attest in the module's phase constructor, which the runtime
/// counts only for the spec of the same hash.
void phaseAttest(Module &M, unsigned Kind, Function &F, uint64_t Hash) {
  Function *Ctor = phaseCtor(M);
  if (!Ctor)
    return;
  IRBuilder<> IRB(Ctor->getEntryBlock().getTerminator());
  IRB.CreateCall(phaseEntry(M, "__tsan_phase_attest", IRB.getVoidTy(),
                            {IRB.getInt32Ty(), IRB.getPtrTy(),
                             IRB.getInt64Ty()}),
                 {IRB.getInt32(Kind), &F, IRB.getInt64(Hash)});
}

/// A config table's member-pointer field: its offset in an entry and the entry
/// size, or nothing if the spec names none or it cannot be resolved here.
static std::optional<std::pair<uint64_t, uint64_t>>
phaseConfigField(Module &M, const PhaseSpec &Spec, StringRef Table) {
  const auto It = Spec.ConfigTables.find(Table);
  GlobalVariable *G = M.getGlobalVariable(Table, true);
  if (It == Spec.ConfigTables.end() || !G || It->getValue().empty())
    return std::nullopt;
  const StringRef Field = It->getValue();
  if (Field.starts_with("@")) {
    uint64_t D, S, N;
    std::string Why;
    if (Field.drop_front().getAsInteger(0, D) ||
        !phaseTableLayout(*G, S, N, Why))
      return std::nullopt;
    return std::make_pair(D, S);
  }
  std::string Why;
  const PhaseLoc L = resolvePhaseRef(
      M, PhaseSpec::ObjRef{Table.str(), Field.str(), std::nullopt}, Why);
  if (!L.G)
    return std::nullopt;
  return std::make_pair(L.Offset, L.Stride);
}

/// The source file a function or global was compiled in, by its debug info
/// (null without any). On the linked program it tells the units apart:
/// nothing is inlined across units before the link, and a file node is its
/// directory, name and checksum, so two files of one name differ (A57 L2).
static const DIFile *phaseUnitOf(const Function &F) {
  if (const DISubprogram *SP = F.getSubprogram())
    return SP->getFile();
  return nullptr;
}
static const DIFile *phaseUnitOf(const GlobalVariable &G) {
  SmallVector<DIGlobalVariableExpression *, 1> GVEs;
  G.getDebugInfo(GVEs);
  return GVEs.empty() ? nullptr : GVEs[0]->getVariable()->getFile();
}
/// A unit's name in messages.
static StringRef phaseUnitName(const DIFile *U) {
  return U ? sys::path::filename(U->getFilename()) : StringRef("no debug info");
}
/// The directory a unit's source is in.
static std::string phaseUnitDir(const DIFile *U) {
  SmallString<128> P(U->getFilename());
  if (!sys::path::is_absolute(P)) {
    P = U->getDirectory();
    sys::path::append(P, U->getFilename());
  }
  return sys::path::parent_path(P).str();
}
/// A unit's source checksum ("" without one).
static StringRef phaseUnitSum(const DIFile *U) {
  return U && U->getChecksum() ? U->getChecksum()->Value : StringRef();
}
/// The linked program's sources and how they were compiled: a digest of every
/// source file its debug info names (headers included) by name and checksum,
/// and of every compile unit's producer and recorded flags, so a record names
/// the program it was proved on (A57 L3, A57c L3b).
static std::string phaseProgramSum(const Module &M) {
  DebugInfoFinder DIF;
  DIF.processModule(M);
  std::set<std::string> Items;
  auto File = [&](const DIFile *F) {
    if (F)
      Items.insert(("file " + sys::path::filename(F->getFilename()) + " " +
                    phaseUnitSum(F))
                       .str());
  };
  for (const DICompileUnit *CU : DIF.compile_units()) {
    File(CU->getFile());
    Items.insert(("unit " + sys::path::filename(CU->getFilename()) + " " +
                  CU->getProducer() + " " + CU->getFlags())
                     .str());
  }
  for (const DISubprogram *SP : DIF.subprograms())
    File(SP->getFile());
  for (const DIGlobalVariableExpression *GVE : DIF.global_variables())
    File(GVE->getVariable()->getFile());
  for (const DIType *T : DIF.types())
    File(T->getFile());
  for (const DIScope *Sc : DIF.scopes())
    File(Sc->getFile());
  std::string All;
  for (const std::string &I : Items)
    All += I + "\n";
  return utohexstr(xxh3_64bits(All));
}

/// The whole-program record's line for a config table the CFG-TABLE check
/// proved: the table, a digest of the spec's field and the layout the proof
/// used, so a record written for another spec or layout proves nothing; the
/// checksum of the table's source, which the table's own compile must match,
/// so the record proves only that source's table (A57 L2); and the program's
/// digest (phaseProgramSum), reported where the record is used (A57 L3).
/// The proof's version, in the digest: raised with every change to what
/// phaseProveConfigTable checks, so a record from older code proves nothing
/// (A57b L3). The code before it: 1 1ecdb893a521, 2 77c73e9c8698, 3
/// 35e636e6b1d3, 4 f26257f8b4b6, 5 8a0dcef4839b (roles alone, unsound: A63).
static constexpr unsigned PhaseConfigProofVersion = 6;
static std::string phaseConfigProofLine(StringRef Table, StringRef Field,
                                        uint64_t D, uint64_t S,
                                        StringRef UnitSum, StringRef ProgSum) {
  return ("config-table " + Table + " proved " +
          utohexstr(xxh3_64bits((Table + " " + Field + " " + Twine(D) + " " +
                                 Twine(S) + " v" + Twine(PhaseConfigProofVersion))
                                    .str())) +
          " unit " + UnitSum + " program " + ProgSum)
      .str();
}

/// Whether every use of the constant C, which holds the address at byte Pos
/// of itself, ends in a config table's initializer at the member-pointer field's offset
/// modulo the entry: an address the table holds anywhere else, or in another
/// global's initializer too, could reach the module unchecked (A48b M3, and
/// every chain rather than the first: A47b L2).
static bool phaseInConfigTableAt(const Constant *C, uint64_t Pos, Module &M,
                                 const PhaseSpec &Spec, unsigned Depth = 0) {
  if (Depth > 16 || C->use_empty())
    return false;
  const DataLayout &DL = M.getDataLayout();
  for (const User *U : C->users()) {
    if (const auto *GV = dyn_cast<GlobalVariable>(U)) {
      const auto F = phaseConfigField(M, Spec, GV->getName());
      if (!F || !F->second || Pos % F->second != F->first)
        return false;
      continue;
    }
    bool Seen = false;
    for (unsigned I = 0; I < U->getNumOperands(); ++I) {
      if (U->getOperand(I) != C)
        continue;
      Seen = true;
      uint64_t At;
      if (const auto *CS = dyn_cast<ConstantStruct>(U))
        At = DL.getStructLayout(CS->getType())->getElementOffset(I);
      else if (isa<ConstantArray>(U) || isa<ConstantVector>(U))
        At = I * DL.getTypeAllocSize(C->getType());
      else
        return false; // a constant expression over the address: not a slot
      if (!phaseInConfigTableAt(cast<Constant>(U), At + Pos, M, Spec,
                                Depth + 1))
        return false;
    }
    if (!Seen)
      return false;
  }
  return true;
}

/// An excluded or frozen member is reached only by direct loads and stores
/// (and memory intrinsics): its address escapes nowhere a pointer could be
/// loaded from, except into a config table, whose module keeps every access
/// through a loaded pointer checked. Followed through GEPs and casts with
/// their constant offsets; an escape that may cover such a member refuses.
void phaseCheckEscapes(Module &M, const PhaseSpec &Spec) {
  const DataLayout &DL = M.getDataLayout();
  // Kind: 0 an excluded or frozen member; for a registered object, whose
  // atomic and sync accesses keep a quiet thread quiet, 1 a park atomic, 2 a
  // park mutex, 3 a park cond. A registered object may also be handed to the
  // atomic library calls or the pthread calls of its kind.
  struct Member {
    GlobalVariable *G;
    uint64_t Lo, Hi; // one copy; the rest are Stride apart
    uint64_t Count, Stride;
    std::string Name;
    unsigned Kind;
    uint64_t TopLo, TopHi; // the top-level member that holds it
    bool TopKnown;
    // Where the object is known to end for an escape: its whole extent where
    // it is defined; for a declaration, or a definition the linker may
    // replace, the size its IR type states (0 if unsized), past which nothing
    // is known (A53 L1: &X + 1 from a declaring unit).
    uint64_t End;
  };
  SmallVector<Member, 8> Members;
  auto Add = [&](const PhaseSpec::ObjRef &R, unsigned Kind) {
    std::string Why;
    const PhaseLoc L = resolvePhaseRef(M, R, Why);
    if (!Why.empty())
      return phaseRefuse(M, Why); // an object it cannot place is not checked
    if (!L.G)
      return;
    const bool Open = L.G->isDeclaration() || L.G->isInterposable();
    const uint64_t End =
        !Open ? L.Count * L.Stride
        : L.G->getValueType()->isSized()
            ? uint64_t(DL.getTypeAllocSize(L.G->getValueType()).getFixedValue())
            : 0;
    Members.push_back({L.G, L.Offset, L.Offset + L.Size, L.Count, L.Stride,
                       R.Global + (R.Field.empty() ? "" : "." + R.Field), Kind,
                       L.TopOffset, L.TopOffset + L.TopSize, L.TopKnown, End});
  };
  for (const auto &[R, All] : Spec.Excluded)
    Add(R, 0);
  for (const PhaseSpec::ObjRef &R : Spec.Frozen)
    Add(R, 0);
  for (const PhaseSpec::ObjRef &R : Spec.Atomics)
    Add(R, 1);
  for (const PhaseSpec::ObjRef &R : Spec.Mutexes)
    Add(R, 2);
  for (const auto &[Cond, Mutex] : Spec.Conds) {
    Add(Cond, 3);
    Add(Mutex, 2);
  }
  // Kind 4: a lock-scoped global, whose accesses must all be loads and stores
  // the lock-scope dataflow sees (A45b R4): no call, memory intrinsics
  // included, and no phi or select may take its address.
  // Its mutex as a park mutex: the lock set below assumes no pointer to it
  // reaches anything but the pthread calls.
  for (const auto &E : Spec.LockScoped) {
    Add(PhaseSpec::ObjRef{E.getKey().str(), "", std::nullopt}, 4);
    Add(PhaseSpec::ObjRef{E.getValue(), "", std::nullopt}, 2);
  }
  auto SyncCallOk = [](unsigned Kind, const CallBase *CB, unsigned ArgNo) {
    const Function *Callee = CB->getCalledFunction();
    if (!Callee)
      return false;
    const StringRef N = Callee->getName();
    switch (Kind) {
    case 1:
      return N.starts_with("__atomic_") || N.starts_with("__sync_");
    case 2:
      return (N.starts_with("pthread_mutex_") && ArgNo == 0) ||
             ((N == "pthread_cond_wait" || N == "pthread_cond_timedwait" ||
               N == "pthread_cond_clockwait") &&
              ArgNo == 1);
    case 3:
      return N.starts_with("pthread_cond_") && ArgNo == 0;
    }
    return false;
  };
  // Whether an address at Off into the global may reach the member. Under the
  // field-addressing premise (redis-phase-guard.md 4, restated after A45b M7:
  // no member's address is used to reach another member of the same object),
  // only an address inside the top-level member that holds it, or the
  // object's (an element's) own address, can. Where that member is not known
  // (a nested path in a module without debug info), any address at or below
  // the member may.
  auto Covers = [&](const Member &Mb, std::optional<int64_t> Off) {
    if (!Off)
      return true; // unknown offset: may be the member
    if (*Off < 0 || *Off >= int64_t(Mb.End))
      return true; // outside the object: nothing is known
    for (uint64_t K = 0; K < Mb.Count; ++K) {
      const int64_t Base = int64_t(K * Mb.Stride);
      if (*Off >= Base + int64_t(Mb.Lo) && *Off < Base + int64_t(Mb.Hi))
        return true;
      if (Mb.TopKnown &&
          (*Off == Base || (*Off >= Base + int64_t(Mb.TopLo) &&
                            *Off < Base + int64_t(Mb.TopHi))))
        return true;
    }
    // Without the top-level member, any address at or below the member in
    // its own element may reach it (A51 L5: every element, not the first).
    if (Mb.TopKnown)
      return false;
    if (!Mb.Stride)
      return true;
    return *Off - int64_t(uint64_t(*Off) / Mb.Stride * Mb.Stride) <=
           int64_t(Mb.Lo);
  };
  // Whether the address, as operand OpNo of the constant aggregate Usr, sits
  // only in config tables at their member-pointer field.
  auto InConfigTable = [&](const User *Usr, unsigned OpNo) {
    const auto *C = dyn_cast<Constant>(Usr);
    if (!C)
      return false;
    uint64_t At;
    if (const auto *CS = dyn_cast<ConstantStruct>(Usr))
      At = DL.getStructLayout(CS->getType())->getElementOffset(OpNo);
    else if (isa<ConstantArray>(Usr) || isa<ConstantVector>(Usr))
      At = OpNo * DL.getTypeAllocSize(Usr->getOperand(OpNo)->getType());
    else
      return false;
    return phaseInConfigTableAt(C, At, M, Spec);
  };
  const std::string &Asm = phaseModuleAsm(M);
  for (const Member &Mb : Members) {
    // A spec object in a named section or named by module asm has uses the
    // IR does not show (A48b L2, as A47b M5 for admitted ones).
    if (!Mb.G->isDeclaration() &&
        (Mb.G->hasSection() || isReachableOutsideIR(*Mb.G, Asm)))
      phaseRefuse(M, "the spec object " + Mb.Name +
                         " is reachable outside this module's IR");
    SmallVector<std::pair<const Value *, std::optional<int64_t>>, 16> Work{
        {Mb.G, 0}};
    SmallPtrSet<const Value *, 32> Seen;
    while (!Work.empty()) {
      const auto Item = Work.pop_back_val();
      const Value *V = Item.first;
      const std::optional<int64_t> Off = Item.second;
      if (!Seen.insert(V).second)
        continue;
      for (const Use &U : V->uses()) {
        const User *Usr = U.getUser();
        auto Escape = [&](const Twine &How) {
          static const char *What[] = {"excluded", "park atomic", "park mutex",
                                       "park cond", "lock-scoped"};
          if (Covers(Mb, Off))
            phaseRefuse(M, Twine("the address of ") + What[Mb.Kind] + " " +
                               Mb.Name + " " + How);
        };
        if (auto *LI = dyn_cast<LoadInst>(Usr)) {
          (void)LI;
          continue;
        }
        if (auto *SI = dyn_cast<StoreInst>(Usr)) {
          if (U.getOperandNo() == SI->getPointerOperandIndex())
            continue;
          Escape("is stored to memory");
          continue;
        }
        if (auto *GEP = dyn_cast<GEPOperator>(Usr)) {
          APInt GOff(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
          std::optional<int64_t> NOff;
          if (Off && GEP->accumulateConstantOffset(DL, GOff))
            NOff = *Off + GOff.getSExtValue();
          Work.push_back({GEP, NOff});
          continue;
        }
        if (isa<BitCastOperator>(Usr) || isa<AddrSpaceCastOperator>(Usr)) {
          Work.push_back({Usr, Off});
          continue;
        }
        // An atomic read-modify-write through the address is an access. On a
        // lock-scoped slot it would hand back the list pointer and store a new
        // one, neither of which the lock scope checks (A48b H2).
        if ((isa<AtomicRMWInst>(Usr) || isa<AtomicCmpXchgInst>(Usr)) &&
            U.getOperandNo() == 0) {
          if (Mb.Kind == 4)
            Escape("is the address of an atomic read-modify-write");
          continue;
        }
        if (isa<ICmpInst>(Usr) ||
            (isa<ConstantExpr>(Usr) &&
             cast<ConstantExpr>(Usr)->getOpcode() == Instruction::ICmp))
          continue;
        if (auto *CB = dyn_cast<CallBase>(Usr)) {
          // The guard's own entries (the registrations of the module's
          // phase constructor) take the address on purpose.
          const Function *Callee = CB->getCalledFunction();
          if ((isa<MemIntrinsic>(CB) && Mb.Kind != 4) ||
              CB->isLifetimeStartOrEnd() || isa<DbgInfoIntrinsic>(CB) ||
              (Callee && Callee->getName().starts_with("__tsan_phase_")) ||
              (Mb.Kind && CB->isArgOperand(&U) &&
               SyncCallOk(Mb.Kind, CB, CB->getArgOperandNo(&U))))
            continue;
          Escape("is passed to " + (CB->getCalledFunction()
                                        ? CB->getCalledFunction()->getName()
                                        : StringRef("a call through a pointer")));
          continue;
        }
        if (isa<Constant>(Usr) && !isa<GlobalValue>(Usr)) {
          // Only an excluded member's address may sit in a config table: a
          // registered or lock-scoped object's would give config.c an alias
          // its own rules never see (A51 H2).
          if (InConfigTable(Usr, U.getOperandNo())) {
            if (Mb.Kind == 0)
              continue;
            Escape("is in a config table, where only an excluded member's "
                   "address may be");
            continue;
          }
          Escape("is in a global's initializer");
          continue;
        }
        if (isa<PHINode>(Usr) || isa<SelectInst>(Usr)) {
          if (Mb.Kind == 4) {
            Escape("flows into a phi or select");
            continue;
          }
          Work.push_back({Usr, std::nullopt});
          continue;
        }
        Escape("escapes through " + Usr->getName());
      }
    }
  }
}

/// The automatic admission's test of one global (the AUTO arm, and the
/// ANNOTATED one beside its spec): its address, in the module at hand, reaches
/// only atomic operations, the pthread mutex and cond calls, plain loads and
/// stores through it (which keep their checks, as for an object excluded for
/// every access) and the address arithmetic that leads to them, and has at
/// least one atomic or sync use. Its kind: 1 atomic, 2 mutex, 3 cond.
enum { PhaseUseAtomic = 1, PhaseUseMutex = 2, PhaseUseCond = 4 };

/// The uses of G's address in its module: Bad when one is none of those
/// phaseAdmissible accepts; else the kinds of its atomic and sync uses.
static unsigned phaseAddressUses(const GlobalVariable &G, bool &Bad);

static std::optional<unsigned> phaseAdmissible(const GlobalVariable &G) {
  // A global in a named section (__start_/__stop_) or named by module asm
  // has uses the IR does not show (A47b M5).
  if (G.hasSection() ||
      isReachableOutsideIR(G, phaseModuleAsm(*G.getParent())))
    return std::nullopt;
  bool Bad = false;
  const unsigned Uses = phaseAddressUses(G, Bad);
  if (Bad || !Uses)
    return std::nullopt;
  return (Uses & PhaseUseAtomic) ? 1u : (Uses & PhaseUseMutex) ? 2u : 3u;
}

static unsigned phaseAddressUses(const GlobalVariable &G, bool &Bad) {
  enum { Atomic = PhaseUseAtomic, Mutex = PhaseUseMutex, Cond = PhaseUseCond };
  unsigned Uses = 0;
  Bad = false;
  SmallVector<const Value *, 8> Work{&G};
  SmallPtrSet<const Value *, 16> Seen;
  while (!Work.empty() && !Bad) {
    const Value *V = Work.pop_back_val();
    if (!Seen.insert(V).second)
      continue;
    for (const Use &U : V->uses()) {
      const User *Usr = U.getUser();
      if (const auto *LI = dyn_cast<LoadInst>(Usr)) {
        Uses |= LI->isAtomic() ? Atomic : 0;
        continue;
      }
      if (const auto *SI = dyn_cast<StoreInst>(Usr)) {
        if (U.getOperandNo() != SI->getPointerOperandIndex()) {
          Bad = true;
          break;
        }
        Uses |= SI->isAtomic() ? Atomic : 0;
        continue;
      }
      if ((isa<AtomicRMWInst>(Usr) || isa<AtomicCmpXchgInst>(Usr)) &&
          U.getOperandNo() == 0) {
        Uses |= Atomic;
        continue;
      }
      if (isa<GEPOperator>(Usr) || isa<BitCastOperator>(Usr) ||
          isa<AddrSpaceCastOperator>(Usr)) {
        Work.push_back(Usr);
        continue;
      }
      if (isa<ICmpInst>(Usr))
        continue;
      if (const auto *CB = dyn_cast<CallBase>(Usr)) {
        if (isa<DbgInfoIntrinsic>(CB) || CB->isLifetimeStartOrEnd() ||
            isa<MemIntrinsic>(CB))
          continue;
        const Function *Callee = CB->getCalledFunction();
        const StringRef N = Callee ? Callee->getName() : "";
        const unsigned ArgNo =
            CB->isArgOperand(&U) ? CB->getArgOperandNo(&U) : ~0u;
        if (N.starts_with("pthread_mutex_") && ArgNo == 0)
          Uses |= Mutex;
        else if ((N == "pthread_cond_wait" || N == "pthread_cond_timedwait" ||
                  N == "pthread_cond_clockwait") &&
                 ArgNo == 1)
          Uses |= Mutex;
        else if (N.starts_with("pthread_cond_") && ArgNo == 0)
          Uses |= Cond;
        else if ((N.starts_with("__atomic_") || N.starts_with("__sync_")) &&
                 ArgNo != ~0u)
          Uses |= Atomic;
        else
          Bad = true;
        if (Bad)
          break;
        continue;
      }
      Bad = true;
      break;
    }
  }
  return Uses;
}

static constexpr const char *PhaseSummaryFileName = "phase_summary.txt";

/// The hash every module of the program reports (and attests under): the
/// spec's, with the whole-program record the unit read folded in, or "none"
/// when it read none. Units that read different records, or one and none,
/// then report different hashes and the runtime keeps the mode off (A45b R6).
static uint64_t phaseProgramHash() {
  static std::optional<uint64_t> H;
  if (H)
    return *H;
  const PhaseSpec *Spec = phaseSpec();
  if (!Spec || !Spec->Error.empty())
    return *(H = 0);
  // The record as phaseAutoAdmitted reads it: through openSummary, which
  // drops one written for another build (summary id, rules, external
  // symbols); then this unit took none, and says so (A47b M6).
  uint64_t Rec = xxh3_64bits(StringRef("none"));
  std::ifstream In;
  if (TsanUseAnalysisSummaries && !TsanWholeProgram &&
      openSummary(In, PhaseSummaryFileName)) {
    std::string Body, Line;
    while (std::getline(In, Line))
      Body += Line + "\n";
    Rec = xxh3_64bits(StringRef(Body));
  }
  return *(H = (Spec->Hash ^ Rec) | 1);
}

/// The objects whose atomic and sync accesses keep a quiet thread quiet, for
/// the module at hand, computed once per module:
/// - a static global this module defines that passes phaseAdmissible (its
///   module sees every use);
/// - an extern global the whole-program record admits (phase_summary.txt,
///   written by tsan-phase-summary on the linked program, read under
///   -tsan-use-analysis-summaries), whether this module defines it or only
///   declares it: every unit that reads the record keeps its plain accesses to
///   the global checked, and only the defining one registers it. Without the
///   record an extern global is not admitted (fail closed).
/// Objects the spec declares are its own (park-*), not repeated here.
/// Refresh: compute again (the module pass, before any of the module's
/// functions is instrumented). A module at the address of an earlier, freed
/// one would otherwise inherit its list (A45b L2).
ArrayRef<std::pair<PhaseLoc, unsigned>> phaseAutoAdmitted(Module &M,
                                                          bool Refresh = false) {
  static const Module *For = nullptr;
  static SmallVector<std::pair<PhaseLoc, unsigned>, 8> Admitted;
  if (For == &M && !Refresh)
    return Admitted;
  For = &M;
  Admitted.clear();
  const PhaseSpec *Spec = phaseSpec();
  if (!Spec || !Spec->Error.empty())
    return Admitted;
  StringSet<> Declared;
  for (const auto &R : Spec->Atomics)
    Declared.insert(R.Global);
  for (const auto &R : Spec->Mutexes)
    Declared.insert(R.Global);
  for (const auto &[Cond, Mutex] : Spec->Conds)
    Declared.insert(Cond.Global), Declared.insert(Mutex.Global);
  const DataLayout &DL = M.getDataLayout();
  auto Admit = [&](GlobalVariable &G, unsigned Kind) {
    PhaseLoc L;
    L.G = &G;
    L.Offset = 0;
    L.Count = 1;
    // A declaration may have an incomplete type: there the object covers
    // every offset (the exclusion only; registration is the definer's).
    // So may a definition the linker may replace (A53 M1).
    L.Size = G.isDeclaration() || G.isInterposable() ||
                     !G.getValueType()->isSized()
                 ? (uint64_t(1) << 62)
                 : DL.getTypeAllocSize(G.getValueType()).getFixedValue();
    L.Stride = L.Size;
    L.Whole = true;
    Admitted.push_back({L, Kind});
  };
  for (GlobalVariable &G : M.globals()) {
    if (G.isDeclaration() || !G.hasLocalLinkage() || G.isConstant() ||
        Declared.contains(G.getName()))
      continue;
    if (std::optional<unsigned> K = phaseAdmissible(G))
      Admit(G, *K);
  }
  std::ifstream In;
  if (TsanUseAnalysisSummaries && !TsanWholeProgram &&
      openSummary(In, PhaseSummaryFileName)) {
    std::string Line;
    while (std::getline(In, Line)) {
      SmallVector<StringRef, 2> W;
      StringRef(Line).split(W, ' ', -1, /*KeepEmpty=*/false);
      unsigned Kind;
      if (W.size() != 2 || W[1].getAsInteger(10, Kind) || Kind < 1 || Kind > 3)
        continue;
      GlobalVariable *G = M.getGlobalVariable(W[0]);
      if (!G || G->hasLocalLinkage() || Declared.contains(G->getName()))
        continue;
      // This unit's own uses, checked again: a unit is not necessarily the IR
      // the whole-program pass judged (A45b R6).
      bool Bad = false;
      (void)phaseAddressUses(*G, Bad);
      if (Bad) {
        phaseRefuse(M, "the whole-program record lists " + G->getName() +
                           ", but this unit hands its address to something "
                           "other than atomics, its kind's pthread calls and "
                           "loads and stores");
        continue;
      }
      Admit(*G, Kind);
    }
  }
  return Admitted;
}

/// Every module whose checks may be skipped (=fs) tells the runtime which spec
/// it was built with (0: none), and registers the park objects it defines.
/// Why a member pointer V (loaded from a config table's member-pointer field)
/// fails to stay an address in its module, or nothing: it may be loaded from,
/// stored through, compared, followed through GEPs, phis and selects, and
/// passed to a function of the module whose parameter obeys the same
/// (Params: the parameters judged so far, or being judged).
static std::optional<std::string>
phaseMemberPtrUses(const Value *V0, SmallPtrSetImpl<const Argument *> &Params,
                   SmallPtrSetImpl<const Value *> *Judged = nullptr) {
  SmallVector<const Value *, 8> Work{V0};
  SmallPtrSet<const Value *, 16> Seen;
  while (!Work.empty()) {
    const Value *V = Work.pop_back_val();
    if (!Seen.insert(V).second)
      continue;
    if (Judged)
      Judged->insert(V);
    for (const Use &U : V->uses()) {
      const User *Usr = U.getUser();
      if (isa<LoadInst>(Usr) || isa<ICmpInst>(Usr))
        continue;
      if (const auto *SI = dyn_cast<StoreInst>(Usr)) {
        if (U.getOperandNo() == SI->getPointerOperandIndex())
          continue;
        return std::string("is stored to memory");
      }
      if (isa<GetElementPtrInst>(Usr) || isa<BitCastInst>(Usr) ||
          isa<PHINode>(Usr) || isa<SelectInst>(Usr)) {
        Work.push_back(Usr);
        continue;
      }
      if (const auto *CB = dyn_cast<CallBase>(Usr)) {
        if (isa<DbgInfoIntrinsic>(CB) || CB->isLifetimeStartOrEnd())
          continue;
        const Function *Callee = CB->getCalledFunction();
        if (Callee && !Callee->isDeclaration() && CB->isArgOperand(&U)) {
          // A body the linker may replace says nothing about the one that
          // runs (A49b M2).
          if (Callee->isInterposable() || !Callee->hasExactDefinition())
            return "is passed to a replaceable definition, " +
                   Callee->getName().str();
          // A variadic or mismatched callee has no parameter to judge for
          // the argument (A48b M2).
          if (Callee->isVarArg() ||
              CB->getFunctionType() != Callee->getFunctionType() ||
              CB->getArgOperandNo(&U) >= Callee->arg_size())
            return "is passed to a function without a matching parameter, " +
                   Callee->getName().str();
          const Argument *A = Callee->getArg(CB->getArgOperandNo(&U));
          if (!Params.insert(A).second)
            continue; // judged, or being judged
          if (auto Bad = phaseMemberPtrUses(A, Params, Judged))
            return Bad;
          continue;
        }
        return "is passed to " + (Callee ? Callee->getName().str()
                                         : std::string("a call through a pointer"));
      }
      if (isa<ReturnInst>(Usr))
        return std::string("is returned");
      return "escapes through " +
             std::string(cast<Instruction>(Usr)->getOpcodeName());
    }
  }
  return std::nullopt;
}

/// A45b R11, the config table's own module. The table's entries hold member
/// pointers (standardConfig.data's first word holds &server.X); the excluded
/// members are reached through them. Every pointer loaded from that field (at
/// its offset from any base that is not another global, so a heap copy of an
/// entry counts too) must stay an address in this module: loaded from or
/// stored through, compared, or passed to a function of this module whose
/// parameter obeys the same. A pointer to the field itself may only be loaded
/// from or stored through. Stores through a member pointer keep their checks
/// (phaseExcluded's config-module rule). Anything else refuses. On a linked
/// module (the derivation), OnlyUnit: the table's own unit's functions only, as
/// its own compile sees them.
void phaseCheckConfigTable(Module &M, const PhaseSpec &Spec,
                           SmallPtrSetImpl<const Value *> &Checked,
                           bool OnlyUnit = false) {
  const DataLayout &DL = M.getDataLayout();
  for (const auto &E : Spec.ConfigTables) {
    GlobalVariable *G = M.getGlobalVariable(E.getKey(), true);
    if (!G || G->isDeclaration())
      continue;
    // A table in a named section, or one module asm names, has uses the IR
    // does not show (A53 M2, as for the spec's other objects).
    if (G->hasSection() || isReachableOutsideIR(*G, phaseModuleAsm(M)))
      return phaseRefuse(M, "config-table " + E.getKey() +
                                " is reachable outside this module's IR");
    const StringRef Field = E.getValue();
    if (Field.empty())
      return phaseRefuse(M, "config-table " + E.getKey() +
                                " names no member-pointer field");
    uint64_t D = 0, S = 0;
    if (Field.starts_with("@")) {
      if (Field.drop_front().getAsInteger(0, D))
        return phaseRefuse(M, "config-table " + E.getKey() +
                                  ": cannot read the field offset " + Field);
      uint64_t N;
      std::string Why;
      if (!phaseTableLayout(*G, S, N, Why))
        return phaseRefuse(M, "config-table " + E.getKey() + ": " + Why);
    } else {
      std::string Why;
      const PhaseLoc L = resolvePhaseRef(
          M, PhaseSpec::ObjRef{E.getKey().str(), Field.str(), std::nullopt}, Why);
      if (!L.G)
        return phaseRefuse(M, "config-table " + E.getKey() + ": " +
                                  (Why.empty() ? "no field " + Field.str() : Why));
      D = L.Offset;
      S = L.Stride;
    }
    // CFG-TABLE (no other unit reads entries or copies, or gets a member
    // pointer): proved by the whole-program record, or a premise. Under
    // -tsan-phase-config-table-proof only the record will do.
    // The record's line must name this table's own source by its checksum
    // (A57 L2), so a definition without one cannot be matched. The
    // derivation (OnlyUnit) runs the proof itself.
    if (!OnlyUnit) {
      bool Proved = false;
      std::string Program;
      const StringRef Own = phaseUnitSum(phaseUnitOf(*G));
      std::ifstream In;
      if (!Own.empty() && TsanUseAnalysisSummaries && !TsanWholeProgram &&
          openSummary(In, PhaseSummaryFileName)) {
        const std::string Want =
            phaseConfigProofLine(E.getKey(), Field, D, S, Own, "");
        for (std::string Line; std::getline(In, Line);)
          if (StringRef(Line).starts_with(Want)) {
            Proved = true;
            Program = Line.substr(Want.size());
          }
      }
      // The record must name the program this build is (A57c L3b).
      if (ClPhaseConfigTableProof && ClPhaseProgramDigest.empty())
        report_fatal_error("tsan phase guard: -tsan-phase-config-table-proof "
                           "needs -tsan-phase-program-digest",
                           /*gen_crash_diag=*/false);
      // The digest, or "@file" holding it (as printed).
      std::string Expected = ClPhaseProgramDigest;
      if (StringRef(Expected).starts_with("@")) {
        std::ifstream DF(Expected.substr(1));
        Expected.clear();
        if (!(DF >> Expected))
          report_fatal_error("tsan phase guard: cannot read the program digest "
                             "from " + Twine(ClPhaseProgramDigest.getValue()),
                             /*gen_crash_diag=*/false);
      }
      const bool OtherProgram = Proved && !Expected.empty() && Program != Expected;
      Proved &= !OtherProgram;
      const char *Missing =
          Own.empty()    ? "its definition has no source checksum to match the "
                           "whole-program record"
          : OtherProgram ? "the whole-program record is for another program"
                         : "no line for it and this source in the whole-program "
                           "record";
      if (!Proved && ClPhaseConfigTableProof)
        return phaseRefuse(M, "config-table " + E.getKey() +
                                  " is not proved over the whole program (" +
                                  Missing + ")");
      errs() << "remark: tsan phase guard: config-table " << E.getKey() << ": "
             << (Proved ? "read only by its own unit (proved over the whole "
                          "program, sources " +
                              Program + ")"
                        : "rests on CFG-TABLE (" + std::string(Missing) + ")")
             << "\n";
    }
    // Whether an address is the field of some entry: through GEPs, the
    // constant offset from the base is the field's, modulo whole entries, and
    // every variable index steps whole entries. A variable step inside an
    // entry reaching the field is pointer arithmetic from one member to
    // another, which the field-addressing premise excludes. Another global as
    // the base is never an entry: copies of entries into other globals are
    // refused below.
    // The constant offset of an address from its base modulo the entry, when
    // every variable index steps whole entries and the base may be an entry.
    auto EntryOffset = [&](const Value *Ptr) -> std::optional<int64_t> {
      int64_t C = 0;
      const Value *V = Ptr->stripPointerCasts();
      while (const auto *GEP = dyn_cast<GEPOperator>(V)) {
        const unsigned Bits = DL.getIndexTypeSizeInBits(GEP->getType());
        MapVector<Value *, APInt> Vars;
        APInt Const(Bits, 0);
        if (!GEP->collectOffset(DL, Bits, Vars, Const))
          return std::nullopt;
        for (const auto &[Var, Scale] : Vars)
          if (!S || Scale.getSExtValue() % int64_t(S) != 0)
            return std::nullopt;
        C += Const.getSExtValue();
        V = GEP->getPointerOperand()->stripPointerCasts();
      }
      if (V != G && isa<GlobalVariable>(V))
        return std::nullopt;
      return S ? ((C % int64_t(S)) + int64_t(S)) % int64_t(S) : C;
    };
    // The module's parameters already judged (or being judged) to obey the
    // rule.
    SmallPtrSet<const Argument *, 16> Params;
    // From an address of the field: a load of it holds a member pointer, and
    // its uses are checked (one of another type could carry one unchecked); a
    // store through it writes the field; GEPs staying on the field, casts,
    // phis and selects are followed (a phi of the field and another address
    // counts as the field). A GEP moving off the field is another member's
    // address. Anything else refuses (A48b H1).
    const DIScope *CU = nullptr;
    if (OnlyUnit) {
      SmallVector<DIGlobalVariableExpression *, 1> GVEs;
      G->getDebugInfo(GVEs);
      if (!GVEs.empty())
        CU = GVEs[0]->getVariable()->getScope();
    }
    // Whether an instruction lies outside the unit the check stands for.
    auto Elsewhere = [&](const User *Usr) {
      const auto *I = dyn_cast<Instruction>(Usr);
      if (!OnlyUnit || !I)
        return false;
      const DISubprogram *SP = I->getFunction()->getSubprogram();
      return !CU || !SP || SP->getUnit() != CU;
    };
    auto FieldUses = [&](const Value *FP) -> std::optional<std::string> {
      SmallVector<const Value *, 8> Work{FP};
      SmallPtrSet<const Value *, 16> Seen;
      while (!Work.empty()) {
        const Value *V = Work.pop_back_val();
        if (!Seen.insert(V).second)
          continue;
        for (const Use &U : V->uses()) {
          const User *Usr = U.getUser();
          if (Elsewhere(Usr))
            continue;
          if (const auto *LI = dyn_cast<LoadInst>(Usr)) {
            if (!LI->getType()->isPointerTy())
              return std::string("is loaded as something other than a "
                                 "pointer");
            if (auto Bad = phaseMemberPtrUses(LI, Params, &Checked))
              return "holds a member pointer that " + *Bad;
            continue;
          }
          if (const auto *SI = dyn_cast<StoreInst>(Usr)) {
            if (U.getOperandNo() == SI->getPointerOperandIndex())
              continue;
            return std::string("has its address stored");
          }
          if (isa<GEPOperator>(Usr)) {
            const std::optional<int64_t> Off = EntryOffset(Usr);
            if (Off && *Off == int64_t(D))
              Work.push_back(Usr);
            continue;
          }
          if (isa<BitCastOperator>(Usr) || isa<PHINode>(Usr) ||
              isa<SelectInst>(Usr)) {
            Work.push_back(Usr);
            continue;
          }
          if (isa<ICmpInst>(Usr))
            continue;
          return std::string("has its address used other than to load or "
                             "store");
        }
      }
      return std::nullopt;
    };
    auto IsField = [&](const Value *Ptr) {
      const std::optional<int64_t> Off = EntryOffset(Ptr);
      return Off && *Off == int64_t(D);
    };
    // The table itself (a field at offset 0), and every constant expression
    // that addresses the field, are field addresses as well.
    {
      SmallVector<const Value *, 8> Work{G};
      SmallPtrSet<const Value *, 16> Seen;
      while (!Work.empty()) {
        const Value *V = Work.pop_back_val();
        if (!Seen.insert(V).second)
          continue;
        if (IsField(V))
          if (auto Bad = FieldUses(V))
            return phaseRefuse(M, "the member-pointer field of " + E.getKey() +
                                      " " + *Bad);
        for (const User *U : V->users())
          if (isa<ConstantExpr>(U))
            Work.push_back(U);
      }
    }
    // Whether the bytes at Ptr, Size long, may be an entry's and cover the
    // field without starting at it (an integer or vector load spanning it).
    auto Spans = [&](const Value *Ptr, uint64_t Size) {
      const std::optional<int64_t> Off = EntryOffset(Ptr);
      return Off && *Off != int64_t(D) && *Off < int64_t(D) + 8 &&
             *Off + int64_t(Size) > int64_t(D);
    };
    // An object that may be an entry: the table, or one the module cannot
    // name (an argument, a loaded or returned pointer: a heap copy).
    auto MayBeEntry = [&](const Value *Ptr) {
      SmallVector<const Value *, 4> Objs;
      getUnderlyingObjects(Ptr, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
      return llvm::any_of(Objs, [&](const Value *O) {
        return O == G || (!isa<GlobalVariable>(O) && !isa<AllocaInst>(O) &&
                          !isa<ConstantPointerNull>(O));
      });
    };
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      if (OnlyUnit && (!CU || !F.getSubprogram() ||
                       F.getSubprogram()->getUnit() != CU))
        continue; // as Elsewhere
      for (Instruction &I : instructions(F)) {
        if (auto *GEP = dyn_cast<GetElementPtrInst>(&I); GEP && IsField(GEP)) {
          if (auto Bad = FieldUses(GEP))
            return phaseRefuse(M, F.getName() + ": the member-pointer field "
                                                "of " +
                                      E.getKey() + " " + *Bad);
          continue;
        }
        if (auto *LI = dyn_cast<LoadInst>(&I)) {
          const uint64_t Size = DL.getTypeStoreSize(LI->getType());
          if (LI->getType()->isAggregateType() &&
              MayBeEntry(LI->getPointerOperand()))
            return phaseRefuse(M, F.getName() + ": an aggregate load may copy "
                                                "an entry of " +
                                      E.getKey());
          if (Spans(LI->getPointerOperand(), Size))
            return phaseRefuse(M, F.getName() + ": a load spans the member-"
                                                "pointer field of " +
                                      E.getKey());
          if (!LI->getType()->isPointerTy() || !IsField(LI->getPointerOperand()))
            continue;
          if (auto Bad = phaseMemberPtrUses(LI, Params, &Checked))
            return phaseRefuse(M, F.getName() + ": a member pointer loaded from " +
                                      E.getKey() + " " + *Bad);
          continue;
        }
        // An entry copied into another global: its field there is no longer
        // at an address the check can tell from that global's own members.
        if (auto *MT = dyn_cast<MemTransferInst>(&I)) {
          SmallVector<const Value *, 4> Dst;
          getUnderlyingObjects(MT->getDest(), Dst, /*LI=*/nullptr,
                               /*MaxLookup=*/0);
          if (MayBeEntry(MT->getSource()) &&
              llvm::any_of(Dst, [&](const Value *O) {
                return isa<GlobalVariable>(O) && O != G;
              }))
            return phaseRefuse(M, F.getName() + ": a copy into a global may "
                                                "carry an entry of " +
                                      E.getKey());
        }
      }
    }
  }
}

/// R11 in the table's own module, by value rather than by shape (A49b H1, H2,
/// M1). A member pointer can be loaded by routes the static check does not
/// see: an offset computed at run time, integer arithmetic on an entry's
/// address, a copy at another offset, a phi or select of offsets the compiler
/// made. Whatever the route, the module has to load or rebuild the pointer
/// before it can use it. So in a module that defines or declares a config
/// table, every 8-byte value it loads or rebuilds is compared at run time with
/// the addresses that may reach an excluded member, except the field loads
/// phaseCheckConfigTable judged (Checked). Those are the addresses Covers
/// allows in phaseCheckEscapes: an element's own address, or one inside the
/// top-level member that holds the excluded one. A match calls
/// __tsan_phase_latch_off, and the guard goes off. A pointer derived by GEP
/// from any other loaded pointer reaches the member only by arithmetic from
/// another member or object, which the field-addressing premise excludes
/// (redis-phase-guard.md 4). Pieces narrower than a pointer that leave the
/// module one by one, and encodings, are R11 (2)'s. A vector, aggregate or
/// wider value loaded, an intrinsic that reads memory into a value, any inline
/// asm and a naked function are refused. Reads of entries by other units are
/// R11 (2), a premise.
static void
phaseInsertConfigCompares(Module &M, const PhaseSpec &Spec,
                          const SmallPtrSetImpl<const Value *> &Checked) {
  std::string Table;
  for (const auto &E : Spec.ConfigTables)
    if (M.getGlobalVariable(E.getKey(), true)) {
      Table = E.getKey().str();
      break;
    }
  if (Table.empty())
    return;
  // Module-level asm can read an entry and store what it holds with no IR the
  // compare sees (A53 M2).
  if (!M.getModuleInlineAsm().empty())
    return phaseRefuse(M, "config-table " + Table + ": the module has "
                       "module-level asm, which the run-time compare cannot see");
  LLVMContext &C = M.getContext();
  const DataLayout &DL = M.getDataLayout();
  Type *I64 = Type::getInt64Ty(C);
  struct Target {
    GlobalVariable *G;
    uint64_t Lo, Hi, Count, Stride, TopLo, TopHi;
    bool TopKnown;
  };
  SmallVector<Target, 4> Targets;
  for (const auto &[R, All] : Spec.Excluded) {
    std::string Why;
    const PhaseLoc L = resolvePhaseRef(M, R, Why);
    if (!Why.empty())
      return phaseRefuse(M, Why);
    if (!L.G || !L.Stride || !L.Count)
      return phaseRefuse(M, "config-table " + Table + ": the excluded " +
                                R.Global +
                                " is not placed in this module, so its "
                                "address cannot be compared");
    Targets.push_back({L.G, L.Offset, L.Offset + L.Size, L.Count, L.Stride,
                       L.TopOffset, L.TopOffset + L.TopSize, L.TopKnown});
  }
  if (Targets.empty())
    return;
  // A member pointer moved in pieces narrower than itself and put together
  // in registers reaches a store, a call or a return without ever being
  // loaded or rebuilt whole. Where every excluded holder lies at or above
  // 4 GiB (checked at run time in the constructor below), an address needs
  // more than 32 bits: two or more pieces shifted together, or one piece wider
  // than 32 bits. The module may build neither, and holds no vector value (a
  // lane is a piece too). Pieces that leave the module separately are for
  // the other units, R11 (2).
  auto Pieces = [](const Value *V) {
    unsigned N = 0;
    bool Shifted = false, Wide = false;
    SmallVector<const Value *, 8> Work{V};
    SmallPtrSet<const Value *, 16> Seen;
    while (!Work.empty()) {
      const Value *X = Work.pop_back_val();
      if (!Seen.insert(X).second)
        continue;
      if (isa<ZExtInst>(X) || isa<SExtInst>(X)) {
        const unsigned W =
            cast<CastInst>(X)->getSrcTy()->getScalarSizeInBits();
        if (W < 64) {
          ++N;
          Wide |= W > 32;
        }
        continue;
      }
      if (const auto *II = dyn_cast<IntrinsicInst>(X);
          II && (II->getIntrinsicID() == Intrinsic::fshl ||
                 II->getIntrinsicID() == Intrinsic::fshr)) {
        Shifted = true;
        Work.push_back(II->getArgOperand(0));
        Work.push_back(II->getArgOperand(1));
        continue;
      }
      const auto *BO = dyn_cast<BinaryOperator>(X);
      if (!BO)
        continue;
      switch (BO->getOpcode()) {
      case Instruction::Shl:
      case Instruction::Mul:
        Shifted = true;
        [[fallthrough]];
      case Instruction::Or:
      case Instruction::Add:
      case Instruction::Sub:
      case Instruction::Xor:
      case Instruction::And:
      case Instruction::LShr:
      case Instruction::AShr:
        Work.push_back(BO->getOperand(0));
        Work.push_back(BO->getOperand(1));
        break;
      default:
        break;
      }
    }
    return (N >= 2 && Shifted) || Wide;
  };
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    // An x86_mmx value can be built from a scalar (bitcast i64 to x86_mmx)
    // and is neither an 8-byte scalar the compare sees nor a vector (A53 L2).
    auto MMX = [&](Type *T) { return T->isX86_MMXTy(); };
    if (MMX(F.getReturnType()) ||
        llvm::any_of(F.args(), [&](Argument &A) { return MMX(A.getType()); }))
      return phaseRefuse(M, F.getName() + ": an x86_mmx value in the module "
                                          "of config-table " +
                                Table);
    for (Instruction &I : instructions(F)) {
      if (MMX(I.getType()))
        return phaseRefuse(M, F.getName() + ": an x86_mmx value in the module "
                                            "of config-table " +
                                  Table);
      if (I.getType()->isVectorTy())
        return phaseRefuse(M, F.getName() + ": a vector value in the module "
                                            "of config-table " +
                                  Table +
                                  " may carry a member pointer in pieces");
      // Pieces are put together by or, add, sub, xor or a funnel shift; a
      // wide extension is one piece that may hold an address by itself.
      const auto *BO = dyn_cast<BinaryOperator>(&I);
      const auto *II = dyn_cast<IntrinsicInst>(&I);
      const bool Root =
          I.getType()->isIntegerTy() &&
          I.getType()->getIntegerBitWidth() >= 64 &&
          ((BO && (BO->getOpcode() == Instruction::Or ||
                   BO->getOpcode() == Instruction::Add ||
                   BO->getOpcode() == Instruction::Sub ||
                   BO->getOpcode() == Instruction::Xor)) ||
           isa<ZExtInst>(I) || isa<SExtInst>(I) ||
           (II && (II->getIntrinsicID() == Intrinsic::fshl ||
                   II->getIntrinsicID() == Intrinsic::fshr)));
      if (Root && Pieces(&I))
        return phaseRefuse(M, F.getName() + ": a pointer-sized integer is "
                                            "assembled from narrower pieces in "
                                            "the module of config-table " +
                                  Table);
    }
  }
  // The branch and the latch call live in a helper. A block added to a
  // function here would be unknown to the module analyses that the function
  // pass reuses (EscapeAnalysisGlobal asserts on one), so the functions get
  // only the compare and a call. The helper is not sanitize_thread: the
  // function pass leaves it alone, and DE takes a call to it for one that may
  // synchronize.
  Function *LatchIf = M.getFunction("tsan.phase_latch_if");
  if (LatchIf && !LatchIf->getMetadata("tsan.phase.helper"))
    return phaseRefuse(M, "the name tsan.phase_latch_if is taken by the "
                          "program; the config-table compare needs it");
  if (!LatchIf) {
    LatchIf = Function::createWithDefaultAttr(
        FunctionType::get(Type::getVoidTy(C), {Type::getInt1Ty(C)}, false),
        GlobalValue::InternalLinkage, DL.getProgramAddressSpace(),
        "tsan.phase_latch_if", &M);
    LatchIf->addFnAttr(Attribute::NoUnwind);
    LatchIf->setMetadata("tsan.phase.helper", MDNode::get(C, {}));
    BasicBlock *Entry = BasicBlock::Create(C, "", LatchIf);
    BasicBlock *Off = BasicBlock::Create(C, "off", LatchIf);
    BasicBlock *Done = BasicBlock::Create(C, "done", LatchIf);
    IRBuilder<>(Entry).CreateCondBr(LatchIf->getArg(0), Off, Done,
                                    MDBuilder(C).createUnlikelyBranchWeights());
    IRBuilder<> OB(Off);
    OB.CreateCall(phaseEntry(M, "__tsan_phase_latch_off", Type::getVoidTy(C)));
    OB.CreateBr(Done);
    IRBuilder<>(Done).CreateRetVoid();
  }
  // The rule above holds only where no address that may reach an excluded
  // member fits in 32 bits: a holder below 4 GiB (a binary that is not
  // position-independent) turns the guard off at start-up.
  if (Function *Ctor = phaseCtor(M)) {
    IRBuilder<> IRB(Ctor->getEntryBlock().getTerminator());
    Value *Low = IRB.getFalse();
    for (const Target &Tg : Targets)
      Low = IRB.CreateOr(
          Low, IRB.CreateICmpULT(ConstantExpr::getPtrToInt(Tg.G, I64),
                                 ConstantInt::get(I64, uint64_t(1) << 32)));
    IRB.CreateCall(LatchIf, {Low});
  }
  // The sites: a value to compare, the instruction the compare goes in front
  // of, and, for an aggregate (a cmpxchg pair, an aggregate call result), the
  // index path of the 8-byte member compared. Values are compared where they
  // are loaded or rebuilt, and again where they leave the code: stored, passed
  // to a call, returned, put into an aggregate, or returned by a call, and
  // the value an atomic stores. So every 8-byte value config.c loads, stores,
  // passes or returns as such is compared; inline asm and naked functions
  // refuse, as does a non-constant scalar wider than 8 bytes leaving the code.
  // A value transformed before it leaves (an encoding such as v ^ K, or pieces
  // that leave one by one) cannot be caught by a compare: that is R11 (2)'s
  // (A51 M1, A52 M1). The values phaseMemberPtrUses judged
  // (Checked: a field load and what it flows into) are exempt: their uses are
  // checked statically, and a setter passing its member pointer to a helper
  // of the module would otherwise latch.
  struct Site {
    Value *V;
    Instruction *Pos;
    SmallVector<unsigned, 2> Idx;
  };
  auto Is8 = [&](Type *T) {
    return !T->isVectorTy() && !T->isAggregateType() &&
           (T->isPointerTy() || T->isIntegerTy() || T->isFloatingPointTy()) &&
           DL.getTypeStoreSize(T) == 8;
  };
  // The 8-byte scalar members of an aggregate type, as index paths; false for
  // a vector or a wider scalar inside it.
  std::function<bool(Type *, SmallVector<unsigned, 2> &,
                     SmallVectorImpl<SmallVector<unsigned, 2>> &)>
      Leaves = [&](Type *T, SmallVector<unsigned, 2> &Path,
                   SmallVectorImpl<SmallVector<unsigned, 2>> &Out) {
        if (auto *ST = dyn_cast<StructType>(T)) {
          for (unsigned E = 0; E < ST->getNumElements(); ++E) {
            Path.push_back(E);
            if (!Leaves(ST->getElementType(E), Path, Out))
              return false;
            Path.pop_back();
          }
          return true;
        }
        if (auto *AT = dyn_cast<ArrayType>(T)) {
          if (AT->getNumElements() > 64)
            return false;
          for (unsigned E = 0; E < AT->getNumElements(); ++E) {
            Path.push_back(E);
            if (!Leaves(AT->getElementType(), Path, Out))
              return false;
            Path.pop_back();
          }
          return true;
        }
        if (T->isVectorTy() || DL.getTypeStoreSize(T) > 8)
          return false;
        if (Is8(T))
          Out.push_back(Path);
        return true;
      };
  auto Refuse = [&](Function &F, const Twine &What) {
    phaseRefuse(M, F.getName() + ": " + What + " in the module of config-table " +
                       Table + " (the run-time compare cannot see it)");
  };
  unsigned N = 0, NSinks = 0;
  for (Function &F : M) {
    if (F.isDeclaration() || F.hasAvailableExternallyLinkage() ||
        F.getMetadata("tsan.phase.ctor") || &F == LatchIf)
      continue;
    // A naked function's body is asm the compare cannot see (A52 M1).
    if (F.hasFnAttribute(Attribute::Naked))
      return Refuse(F, "a naked function");
    SmallVector<Site, 32> Sites;
    // A value leaving through operand Op of I. A scalar wider than 8 bytes
    // could carry a whole one past the compare (an i128 zext'ed from it, an
    // x86_fp80 from a double); it refuses unless constant (A52 M1).
    bool Wide = false;
    auto Sink = [&](Value *Op, Instruction *I) {
      if (isa<Constant>(Op) || Checked.contains(Op))
        return;
      Type *OT = Op->getType();
      if ((OT->isIntegerTy() || OT->isFloatingPointTy()) &&
          DL.getTypeStoreSize(OT) > 8) {
        Wide = true;
        return;
      }
      if (!Is8(OT))
        return;
      Sites.push_back({Op, I, {}});
      ++NSinks;
    };
    for (Instruction &I : instructions(F)) {
      Type *T = nullptr;
      if (const auto *LI = dyn_cast<LoadInst>(&I)) {
        if (Checked.contains(LI))
          continue;
        T = LI->getType();
      } else if (isa<IntToPtrInst>(I)) {
        T = I.getType();
      } else if (auto *RMW = dyn_cast<AtomicRMWInst>(&I)) {
        // What it stores leaves the code as a store's value does (A52 M1).
        Sink(RMW->getValOperand(), RMW);
        T = I.getType();
      } else if (auto *CX = dyn_cast<AtomicCmpXchgInst>(&I)) {
        if (DL.getTypeStoreSize(CX->getNewValOperand()->getType()) > 8)
          return Refuse(F, "a wide compare-exchange");
        Sink(CX->getNewValOperand(), CX);
        if (Is8(CX->getNewValOperand()->getType()))
          Sites.push_back({&I, I.getNextNode(), {0}});
        continue;
      } else if (auto *SI = dyn_cast<StoreInst>(&I)) {
        Sink(SI->getValueOperand(), SI);
        continue;
      } else if (auto *RI = dyn_cast<ReturnInst>(&I)) {
        if (Value *RV = RI->getReturnValue())
          Sink(RV, RI);
        continue;
      } else if (auto *IV = dyn_cast<InsertValueInst>(&I)) {
        Sink(IV->getInsertedValueOperand(), IV);
        continue;
      } else if (auto *CB = dyn_cast<CallBase>(&I)) {
        if (isa<DbgInfoIntrinsic>(CB) || CB->isLifetimeStartOrEnd() ||
            phaseLatchIfCall(CB))
          continue;
        // Any inline asm: one without a result can still store a value it
        // was handed, or copy memory, past the compare (A52 M1).
        if (CB->isInlineAsm())
          return Refuse(F, "inline asm");
        if (const auto *II = dyn_cast<IntrinsicInst>(CB))
          switch (II->getIntrinsicID()) {
          case Intrinsic::masked_load:
          case Intrinsic::masked_gather:
          case Intrinsic::masked_expandload:
          case Intrinsic::vp_load:
          case Intrinsic::vp_gather:
          case Intrinsic::experimental_vp_strided_load:
          case Intrinsic::load_relative:
          case Intrinsic::matrix_column_major_load:
            return Refuse(F, "an intrinsic that reads memory into a value");
          default:
            break;
          }
        if (auto *CI = dyn_cast<CallInst>(CB); CI && CI->isMustTailCall())
          return Refuse(F, "a musttail call");
        if (isa<CallBrInst>(CB))
          return Refuse(F, "a callbr");
        for (Use &A : CB->args())
          Sink(A.get(), CB);
        Type *RT = CB->getType();
        if (RT->isVoidTy())
          continue;
        Instruction *Pos = CB->getNextNode();
        if (auto *Inv = dyn_cast<InvokeInst>(CB)) {
          BasicBlock *ND = Inv->getNormalDest();
          if (!ND->getSinglePredecessor())
            return Refuse(F, "an invoke whose result reaches a shared block");
          Pos = &*ND->getFirstInsertionPt();
        }
        if (Is8(RT)) {
          Sites.push_back({CB, Pos, {}});
          continue;
        }
        if (RT->isAggregateType()) {
          SmallVector<unsigned, 2> Path;
          SmallVector<SmallVector<unsigned, 2>, 4> Out;
          if (!Leaves(RT, Path, Out))
            return Refuse(F, "a call returning an aggregate with a vector or "
                             "a wide member");
          for (auto &P : Out)
            Sites.push_back({CB, Pos, P});
          continue;
        }
        if (!RT->isVectorTy() && DL.getTypeStoreSize(RT) > 8)
          return Refuse(F, "a call returning a wide value");
        continue;
      } else {
        continue;
      }
      const uint64_t Size = DL.getTypeStoreSize(T);
      if (Size >= 8 && (T->isVectorTy() || T->isAggregateType() || Size > 8))
        return Refuse(F, Twine(T->isVectorTy()          ? "a vector"
                               : T->isAggregateType() ? "an aggregate"
                                                      : "a wide") +
                             " load");
      if (Is8(T))
        Sites.push_back({&I, I.getNextNode(), {}});
    }
    if (Wide)
      return Refuse(F, "a value wider than 8 bytes stored, passed or returned");
    for (const Site &S : Sites) {
      IRBuilder<> IRB(S.Pos);
      if (auto *I = dyn_cast<Instruction>(S.V))
        IRB.SetCurrentDebugLocation(I->getDebugLoc());
      Value *V = S.V;
      if (!S.Idx.empty())
        V = IRB.CreateExtractValue(V, S.Idx);
      if (V->getType()->isPointerTy())
        V = IRB.CreatePtrToInt(V, I64);
      else if (V->getType()->isIntegerTy())
        V = IRB.CreateZExtOrTrunc(V, I64);
      else
        V = IRB.CreateBitCast(V, I64);
      Value *Hit = IRB.getFalse();
      for (const Target &Tg : Targets) {
        auto K = [&](uint64_t X) { return ConstantInt::get(I64, X); };
        Value *Off = IRB.CreateSub(V, ConstantExpr::getPtrToInt(Tg.G, I64));
        Value *In = IRB.CreateICmpULT(Off, K(Tg.Count * Tg.Stride));
        Value *R = Tg.Count > 1 ? IRB.CreateURem(Off, K(Tg.Stride)) : Off;
        Value *Reach = IRB.CreateOr(
            IRB.CreateICmpEQ(R, K(0)),
            IRB.CreateICmpULT(IRB.CreateSub(R, K(Tg.Lo)), K(Tg.Hi - Tg.Lo)));
        Reach = IRB.CreateOr(
            Reach, Tg.TopKnown
                       ? IRB.CreateICmpULT(IRB.CreateSub(R, K(Tg.TopLo)),
                                           K(Tg.TopHi - Tg.TopLo))
                       : IRB.CreateICmpULE(R, K(Tg.Lo)));
        Hit = IRB.CreateOr(Hit, IRB.CreateAnd(In, Reach));
      }
      IRB.CreateCall(LatchIf, {Hit});
      ++N;
    }
  }
  if (N)
    errs() << "remark: tsan phase guard: config-table " << Table << ": "
           << N - NSinks
           << " loaded or rebuilt values compared with the excluded addresses "
              "at run time, and "
           << NSinks << " where they leave (stores, calls, returns)\n";
}

void insertPhaseGuardCtor(Module &M) {
  // The module's report is its runtime init (insertModuleCtor); this one
  // registers the spec's objects.
  const PhaseSpec *Spec = phaseSpec();
  if (!Spec)
    return;
  LLVMContext &C = M.getContext();
  const bool NameTaken = M.getFunction(kTsanPhaseCtorName) != nullptr;
  Function *Ctor = Function::createWithDefaultAttr(
      FunctionType::get(Type::getVoidTy(C), false), GlobalValue::InternalLinkage,
      M.getDataLayout().getProgramAddressSpace(), kTsanPhaseCtorName, &M);
  Ctor->setMetadata("tsan.phase.ctor", MDNode::get(C, {}));
  BasicBlock *BB = BasicBlock::Create(C, "", Ctor);
  ReturnInst::Create(C, BB);
  appendToGlobalCtors(M, Ctor, 0);
  IRBuilder<> IRB(BB->getTerminator());
  Type *I64 = IRB.getInt64Ty();
  if (!Spec->Error.empty()) {
    phaseRefuse(M, Spec->Error);
    return;
  }
  if (NameTaken) {
    phaseRefuse(M, "the name tsan.phase_ctor is taken by the program");
    return;
  }
  FunctionCallee Register =
      phaseEntry(M, "__tsan_phase_register", IRB.getVoidTy(),
                 {IRB.getPtrTy(), I64, I64, I64, IRB.getInt32Ty()});
  auto Emit = [&](const PhaseSpec::ObjRef &R, unsigned Kind) {
    std::string Why;
    const PhaseLoc L = resolvePhaseRef(M, R, Why, /*OwnExtent=*/true);
    if (!Why.empty())
      return phaseRefuse(M, Why);
    if (!L.G || L.G->isDeclaration())
      return; // registered by the module that defines it
    IRB.CreateCall(Register,
                   {IRB.CreateConstInBoundsGEP1_64(IRB.getInt8Ty(), L.G,
                                                   L.Offset),
                    ConstantInt::get(I64, L.Count),
                    ConstantInt::get(I64, L.Stride),
                    ConstantInt::get(I64, L.Size), IRB.getInt32(Kind)});
  };
  for (const auto &R : Spec->Atomics)
    Emit(R, 1);
  for (const auto &R : Spec->Mutexes)
    Emit(R, 2);
  for (const auto &[Cond, Mutex] : Spec->Conds) {
    Emit(Cond, 3);
    Emit(Mutex, 2);
  }
  // Excluded objects (kinds 4 and 5) for the runtime's range skip only, and
  // lock-scoped globals (kind 4): an access of M outside the mutex keeps its
  // check inline, and a range the runtime sees (a DE loop range, an
  // interceptor, M's own lock-scoped entries) must keep it too (A47a M2).
  if (ClPhaseRegisterExcluded) {
    for (const auto &[R, All] : Spec->Excluded)
      Emit(R, All ? 4 : 5);
    for (const auto &E : Spec->LockScoped)
      Emit(PhaseSpec::ObjRef{E.getKey().str(), "", std::nullopt}, 4);
  }
  for (const auto &[L, Kind] : phaseAutoAdmitted(M, /*Refresh=*/true)) {
    if (L.G->isDeclaration())
      continue;
    // A definition the linker may replace registers its own extent; the
    // exclusion above is unbounded (A53 M1).
    uint64_t Size = L.Size;
    if (L.G->isInterposable()) {
      if (!L.G->getValueType()->isSized())
        continue;
      Size = M.getDataLayout().getTypeAllocSize(L.G->getValueType()).getFixedValue();
    }
    IRB.CreateCall(Register,
                   {L.G, ConstantInt::get(I64, 1), ConstantInt::get(I64, Size),
                    ConstantInt::get(I64, Size), IRB.getInt32(Kind)});
  }
  // A frozen pointee is not checked through selects, copies or returns, and
  // the range skip cannot keep it checked: refused until R10 exists (A48b L1).
  if (!Spec->Frozen.empty())
    phaseRefuse(M, "the spec names frozen pointees, which the guard does not "
                   "accept");
  // After the registrations, so that a refusal's latch call comes last.
  phaseCheckEscapes(M, *Spec);
  SmallPtrSet<const Value *, 32> Checked;
  phaseCheckConfigTable(M, *Spec, Checked);
  // Last, after every check has looked at the module as compiled: a refused
  // module is off already.
  if (!Ctor->getMetadata("tsan.phase.refused"))
    phaseInsertConfigCompares(M, *Spec, Checked);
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
  refuseUnallowedUnsoundControls();
  phaseInertIfEmpty();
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
      ClUseDominanceAnalysisPostDom || !ClLoObjSpec.empty())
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
  // LO-OBJ-G places its tests by dominance.
  if (!ClLoObjSpec.empty() && !DT)
    DT = &FAM.getResult<DominatorTreeAnalysis>(F);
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

static bool versionLoObjFunctions(Module &M, ModuleAnalysisManager &MAM);
static bool insertEvConfArgs(Module &M);
static bool checkEvConfSummaryCalls(Module &M);
static bool insertLoObjLatches(Module &M);
static bool prepareLoObjParamRoots(Module &M);

PreservedAnalyses ModuleThreadSanitizerPass::run(Module &M,
                                                 ModuleAnalysisManager &MAM) {
  refuseUnallowedUnsoundControls();
  phaseInertIfEmpty();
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

  // LO-OBJ-G's latches, before the plain copies are made, so that both copies
  // have them.
  if (!ClLoObjSpec.empty() && insertLoObjLatches(M))
    MAM.invalidate(M, PreservedAnalyses::none());
  // LO-OBJ-G's plain copies, before any analysis sees the functions, so that
  // both copies are analysed and instrumented as any code is.
  if (!ClLoObjSpec.empty() && ClLoObjVersion && !loObjPrivateMode() &&
      versionLoObjFunctions(M, MAM))
    MAM.invalidate(M, PreservedAnalyses::none());
  if (!ClLoObjSpec.empty() && prepareLoObjParamRoots(M))
    MAM.invalidate(M, PreservedAnalyses::none());
  // EVCONF-ARGS' clones and calls, before any analysis sees the functions, so
  // that both are analysed and instrumented as any code is.
  if (ClEvConfArgs && !ClEvConfSpec.empty() && insertEvConfArgs(M))
    MAM.invalidate(M, PreservedAnalyses::none());
  if (!ClEvConfSpec.empty() && checkEvConfSummaryCalls(M))
    MAM.invalidate(M, PreservedAnalyses::none());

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
      ClUseDominanceAnalysisPostDom || !ClLoObjSpec.empty()) {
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
  if (!ClLoObjSpec.empty())
    insertLoObjCtor(M);
  if (loObjPrivateMode())
    insertLoObjPrivateCtor(M);
  insertPhaseGuardCtor(M);

  return PreservedAnalyses::none();
}

void ThreadSanitizer::initialize(Module &M, const TargetLibraryInfo &TLI) {
  // The loop guard skipped a re-check while __tsan_shadow_generation was
  // unchanged. The runtime keeps no such counter any more (its bump on every
  // eviction of a race report's marker cost the stock path), so the guard is
  // rejected rather than left unsound; an object built by an older compiler
  // with the guard fails to link against the symbol.
  if (ClLoopGuard)
    report_fatal_error("-tsan-loop-guard is not supported: the runtime keeps "
                       "no shadow generation",
                       /*gen_crash_diag=*/false);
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
  // R3: phase entries where the guard is active and the inline =fs test
  // would apply: x86-64 Linux (the only platform the quiet mode has run on),
  // skip-single=fs (the module's features then report bit 1), and stock-
  // convention, unbatched entries (-tsan-preserve-most-entries and
  // -tsan-batch-checks clear features bit 0, which latches the mode).
  PhaseEntryTarget = PhaseGuardActive && TT.getArch() == Triple::x86_64 &&
                     TT.isOSLinux() &&
                     ClInlineHitTestSkipSingle == SkipSingle::Fs &&
                     !ClPreserveMostEntries && !ClBatchChecks;
  // Android never sets placeholder->current, which the toggle reads.
  InterceptorToggleTarget = !TT.isOSDarwin() && !TT.isAndroid();
  TsanThreadPlaceholder = nullptr;
  if (InlineHitTestTarget || InlineFuncEntryExitTarget)
    threadPlaceholder(M);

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
    if (PhaseEntryTarget && i + 1 < kNumberOfAccessSizes) {
      TsanPhaseRead[i] = M.getOrInsertFunction(
          "__tsan_phase_read" + ByteSizeStr, Attr, IRB.getVoidTy(),
          IRB.getPtrTy());
      TsanPhaseWrite[i] = M.getOrInsertFunction(
          "__tsan_phase_write" + ByteSizeStr, Attr, IRB.getVoidTy(),
          IRB.getPtrTy());
    }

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
  if (!ClLoObjSpec.empty()) {
    // Reads the thread's runtime state and the owner's lock field, and
    // updates the thread's cached owner: no memory attribute.
    AttributeList HoldsAttr = Attr.addFnAttribute(Ctx, Attribute::WillReturn);
    TsanLoObjHeld = M.getOrInsertFunction("__tsan_lo_obj_held", HoldsAttr,
                                          IRB.getInt32Ty(), IRB.getPtrTy(),
                                          IRB.getInt64Ty(), IRB.getInt32Ty());
    // G-EA: held, or private (the lock pointer is null, the private
    // directives' conditions hold, and owner and root come from the calling
    // thread). Declared only with a private directive, so that a spec
    // without one is compiled as before.
    if (loObjPrivateMode())
      TsanLoObjHeldOrPrivate = M.getOrInsertFunction(
          "__tsan_lo_obj_held_or_private", HoldsAttr, IRB.getInt32Ty(),
          IRB.getPtrTy(), IRB.getInt64Ty(), IRB.getInt32Ty(), IRB.getPtrTy(),
          IRB.getInt64Ty(), IRB.getPtrTy(), IRB.getInt64Ty());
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
  // Declared only under the flag, so that without it every module stays as it
  // was.
  if (ClMemIntrinOneSide) {
    MemmoveNoSrcFn =
        M.getOrInsertFunction("__tsan_memmove_nosrc", Attr, IRB.getPtrTy(),
                              IRB.getPtrTy(), IRB.getPtrTy(), IntptrTy);
    MemcpyNoSrcFn =
        M.getOrInsertFunction("__tsan_memcpy_nosrc", Attr, IRB.getPtrTy(),
                              IRB.getPtrTy(), IRB.getPtrTy(), IntptrTy);
  }
  // Declared only with the flag, so that every other module stays as it was.
  if ((ClEvConfRanges || ClEvConfIntercept) && !ClEvConfSpec.empty())
    TsanReadRange = M.getOrInsertFunction("__tsan_read_range", Attr,
                                          IRB.getVoidTy(), IRB.getPtrTy(),
                                          IntptrTy);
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
  // A merged check keeps its record when it reports a race, as the separate
  // checks it replaces would (audit A26, H2): its own entries, declared only
  // when merging can happen.
  if (ClDEMerge &&
      (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
       ClUseDominanceAnalysisPostDom)) {
    for (size_t i = 1; i <= 3; ++i) {
      const std::string ByteSizeStr = utostr(1U << i);
      TsanReadMerged[i] = M.getOrInsertFunction(
          "__tsan_read" + ByteSizeStr + "_merged", Attr, IRB.getVoidTy(),
          IRB.getPtrTy());
      TsanWriteMerged[i] = M.getOrInsertFunction(
          "__tsan_write" + ByteSizeStr + "_merged", Attr, IRB.getVoidTy(),
          IRB.getPtrTy());
    }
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
  return !isReachableOutsideIR(*G, phaseModuleAsm(*G->getParent()));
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
    // Upstream fixed the same defect in 59b26abbbe89 (April 2025) by asking
    // about the alloca, found with findAllocaForValue as the earlier
    // bf6986f9f09f it builds on does, which resolves an address built
    // through phis and selects to its single alloca; this baseline predates
    // both commits, so the form is taken from there.
    // A function with LO-OBJ-G copies has each alloca's uses once per copy
    // (the copies share the entry block's allocas); the limit on the uses
    // explored scales with them, so that the answer is at least as precise as
    // the one-copy answer (running out of uses still answers "captured").
    const AllocaInst *AI = findAllocaForValue(Addr);
    if (AI && ClOmitNonCaptured &&
        !PointerMayBeCaptured(
            AI, true, true,
            AI->getFunction()->getFnAttributeAsParsedInteger(
                "tsan-lo-obj-copies", 1) *
                getDefaultMaxUsesToExploreForCaptureTracking())) {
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

static bool isTsanAtomic(const Instruction *I);

// A range defers a loop's checks to its exit, and a merged check runs its
// group's checks at the leader. Every runtime entry delivers pending signals,
// and a delivery acquires the handler's sync object. -tsan-de-relaxed-atomic-
// nosync and -tsan-de-fence-nosync let dominance cross a relaxed atomic or a
// fence on that account (shape 41); ranges and merges do not (audit A38, F8).
// A ranged loop holds no call at all. A merge window may still hold a call
// that returns and does not synchronize, and an intercepted one delivers
// signals too: that loses nothing, as the merged check ran with the smaller
// clock and its record keeps that epoch, but it may report a race that stock's
// later member check would find ordered (shape 41; audit A38b, N3).
static bool entersRuntime(const Instruction *I) {
  return isTsanAtomic(I) || isa<FenceInst>(I);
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
      if (classifySyncEffect(I, TLI, SFI) != SYNC_NONE || entersRuntime(I) ||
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

/// -tsan-de-no-assumed-finite: for each loop of \p F, whether scalar evolution
/// computes its symbolic maximum and its exact backedge-taken count without
/// the finiteness it may assume under mustprogress, where a plain store is no
/// side effect (audit A38, F2). The function's mustprogress attribute and every
/// loop's metadata are dropped for a fresh scalar evolution to answer, and put
/// back.
static DenseMap<const Loop *, std::pair<bool, bool>>
countsWithoutAssumedFiniteness(Function &F, const TargetLibraryInfo &TLI,
                               DominatorTree &DT, LoopInfo &LI) {
  const bool HadAttr = F.hasFnAttribute(Attribute::MustProgress);
  if (HadAttr)
    F.removeFnAttr(Attribute::MustProgress);
  SmallVector<std::pair<Instruction *, MDNode *>, 8> LoopIDs;
  for (BasicBlock &BB : F)
    if (Instruction *Term = BB.getTerminator())
      if (MDNode *MD = Term->getMetadata(LLVMContext::MD_loop)) {
        LoopIDs.push_back({Term, MD});
        Term->setMetadata(LLVMContext::MD_loop, nullptr);
      }
  DenseMap<const Loop *, std::pair<bool, bool>> Counts;
  {
    AssumptionCache AC(F);
    ScalarEvolution SE2(F, const_cast<TargetLibraryInfo &>(TLI), AC, DT, LI);
    for (Loop *L : LI.getLoopsInPreorder())
      Counts[L] = {
          !isa<SCEVCouldNotCompute>(SE2.getSymbolicMaxBackedgeTakenCount(L)),
          !isa<SCEVCouldNotCompute>(SE2.getBackedgeTakenCount(L))};
  }
  for (const auto &[Term, MD] : LoopIDs)
    Term->setMetadata(LLVMContext::MD_loop, MD);
  if (HadAttr)
    F.addFnAttr(Attribute::MustProgress);
  return Counts;
}

/// A loop's accesses to one array, each at a fixed offset in a stream that
/// advances by a constant step, can be checked after the loop in one call:
/// every byte the loop touched, at the epoch it touched it. That holds when
///   - the loop is innermost, counted (some exit's count is computable; under
///     mustprogress that count may assume the loop finite, which
///     -tsan-de-no-assumed-finite refuses), has a preheader, leaves only by
///     branches, and contains no call but intrinsics that touch no memory,
///     nothing that synchronizes and no atomic or fence (each a runtime entry)
///     -- one epoch, one clock, from the first iteration to the exit edge;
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
  std::optional<DenseMap<const Loop *, std::pair<bool, bool>>> NoAssumed;
  auto eligible = [&](Loop *L) {
    auto [It, Inserted] = Eligible.try_emplace(L, false);
    if (!Inserted)
      return It->second;
    // Some exit whose count scalar evolution can compute bounds the loop, so
    // the exit is reached; the exact count may depend on the data. Under
    // mustprogress the count may rest on the loop being assumed finite
    // (audit A38, F2); -tsan-de-no-assumed-finite refuses such a count.
    if (!L->isInnermost() || !L->getLoopPreheader() || !L->getLoopLatch() ||
        isa<SCEVCouldNotCompute>(SE.getSymbolicMaxBackedgeTakenCount(L)))
      return false;
    if (ClDENoAssumedFinite) {
      if (!NoAssumed)
        NoAssumed = countsWithoutAssumedFiniteness(
            *L->getHeader()->getParent(), TLI, DT, LI);
      if (!NoAssumed->lookup(L).first)
        return false;
    }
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
        if (classifySyncEffect(&I, TLI, SFI) != SYNC_NONE || entersRuntime(&I))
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
      // Report at the stream's lowest-offset access, not at whatever the exit
      // block starts with (audit A38, F4).
      IRB.SetCurrentDebugLocation(LoInst->getDebugLoc());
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
  // delivery's acquire and a handler that synchronizes or does not return to
  // the interrupted code are outside the model (shape 41), which is what lets
  // post-dominance cross it. Ranges and merges do not (entersRuntime).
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
  // A plain call that may unwind leaves the function without reaching the
  // covering access just as a call that never returns does: the unwind is not
  // an edge of the CFG post-dominance was computed on. (An invoke's unwind
  // edge is, so post-dominance already accounts for it.) C code is nounwind
  // throughout; this is for C++ (MySQL).
  const bool MayUnwind = isa<CallInst>(CB) && !CB->doesNotThrow();
  const bool MayNotReturn =
      MayUnwind ||
      (!(AttrsTrusted && CB->hasFnAttr(Attribute::WillReturn)) &&
       !(SFI && SFI->isLoopFree(Callee)));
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
          SE && !isa<SCEVCouldNotCompute>(SE->getBackedgeTakenCount(L)) &&
          (!ClDENoAssumedFinite || NoAssumedFiniteCounts.lookup(L).second);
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
  if (IsPostDom && ClDENoAssumedFinite && LI && DT)
    NoAssumedFiniteCounts = countsWithoutAssumedFiniteness(
        *AllInstr.front().Inst->getFunction(), TLI,
        const_cast<DominatorTree &>(*DT), const_cast<LoopInfo &>(*LI));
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

  // The covered checks go; a cover that reports a race must keep its record,
  // as they would have been stored after it (audit A38, F1).
  for (size_t k = 0; k < AllInstr.size(); ++k)
    if (ToRemove[k]) {
      DEKeepCover.insert(AllInstr[CoverRoot[k]].Inst);
      // A dominance cover runs before, so the location is checked at the
      // removed access's own point; a post-dominance cover runs after.
      if (!IsPostDom)
        DERemovedByDom.push_back({AllInstr[k].Inst, AllInstr[findRoot(k)].Inst});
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

/// -tsan-de-all-paths. Dominance covers an access with one check that runs
/// before it on every path. A location can be checked on every path by
/// different checks, none of which dominates the access: the two arms of a
/// diamond, or a check before a loop and a re-check inside it after a call that
/// may release (a condition-variable wait), with the access after the loop. A
/// forward must-dataflow over the CFG finds those. A fact says "this address
/// was checked, at least this wide, as a read or a write, since the last
/// instruction that may release"; a block starts with the facts every
/// predecessor leaves (meet = intersection), iterated to a fixed point from
/// "everything", which is how loops are handled.
///
/// - Generate: every instrumented access still listed, whose check runs at its
///   point (in verified mode a covered access keeps the hit test, which is
///   stock's check); and in removal mode every access dominance removed, whose
///   cover runs before it with nothing that may release in between, so the
///   location is checked at its point too: a removed check generates only
///   because its own cover is still valid there. That needs the cover's check
///   to have stayed: post-dominance may have removed it for a later one, and
///   then the removed access generates nothing.
/// - An access this pass covers generates too. It is sound by induction along
///   any run: at the entry nothing is assumed; if every fact reaching an
///   access holds, a covered access finds its location checked by a fact at
///   least as strong as its own, which still holds after it, check or no
///   check. Starting from "everything" and intersecting at joins never lets a
///   loop justify its own check: the entry edge brings only what was checked
///   before the loop.
/// - Kill: an instruction dominance may not cross (SYNC_BLOCKS_DOM) kills
///   everything. A base defined in a loop names a new instance each time its
///   block runs, and no kill is needed for that: some path reaches the
///   definition for the first time, before any check of the base, and the meet
///   intersects over every path, so no fact about a base reaches the block that
///   defines it. The fixed point is asserted to say so; a kill there would hide
///   a meet that drops an edge (audit A41, L2).
/// - Cover: condition (2) of dominance, with the address taken as an SSA base
///   and a constant offset (alias analysis answers for values evaluated
///   together, and a fact carried around a loop is not): the same start, at
///   least as wide, one granule each; a write only by a write. Volatile
///   accesses under -tsan-distinguish-volatile and vtable-pointer stores do
///   not generate, as they cover nothing under dominance either.
///
/// Covered accesses are verified or removed as dominance's are. In removal mode
/// every remaining check of the same address may be the cover on some path, so
/// each keeps its record on a race (audit A38, F1) and stays out of merging
/// and loop ranges, which would move it. A function that calls setjmp is left
/// alone: its second return enters a block by no edge of the CFG.
void ThreadSanitizer::eliminateInstrByAllPaths(
    SmallVectorImpl<InstructionInfo> &AllInstr, const TargetLibraryInfo &TLI) {
  if (AllInstr.empty())
    return;
  Function &F = *AllInstr.front().Inst->getFunction();
  if (functionCallsReturnsTwice(F))
    return;
  const DataLayout &DL = F.getParent()->getDataLayout();

  auto isVolatileAccess = [](const Instruction *I) {
    if (const auto *L = dyn_cast<LoadInst>(I))
      return L->isVolatile();
    if (const auto *S = dyn_cast<StoreInst>(I))
      return S->isVolatile();
    return false;
  };
  struct Addr {
    const Value *Base;
    int64_t Off;
    uint64_t Size;
  };
  auto addrOf = [&](Instruction *I) -> std::optional<Addr> {
    if (ClDistinguishVolatile && isVolatileAccess(I))
      return std::nullopt;
    // The size first: checksOneGranule asks for a fixed one, and a scalable
    // vector has none (dominance's locationCovers checks in the same order).
    const MemoryLocation Loc = MemoryLocation::get(I);
    if (!Loc.Size.hasValue() || Loc.Size.isScalable())
      return std::nullopt;
    if (!checksOneGranule(I, DL))
      return std::nullopt;
    APInt Off(DL.getIndexTypeSizeInBits(Loc.Ptr->getType()), 0);
    const Value *Base = Loc.Ptr->stripAndAccumulateConstantOffsets(
        DL, Off, /*AllowNonInbounds=*/true);
    if (Off.getSignificantBits() > 64)
      return std::nullopt;
    return Addr{Base, Off.getSExtValue(), Loc.Size.getValue().getFixedValue()};
  };

  // The facts: one per address, width and kind some check generates.
  using FactKey = std::tuple<const Value *, int64_t, uint64_t, unsigned>;
  DenseMap<FactKey, unsigned> FactIndex;
  SmallVector<FactKey, 32> Facts;
  DenseMap<const Instruction *, unsigned> GenAt;
  auto generate = [&](Instruction *I, bool IsWrite) {
    if (isa<StoreInst>(I) && isVtableAccess(I))
      return;
    if (const std::optional<Addr> A = addrOf(I)) {
      const FactKey K{A->Base, A->Off, A->Size, unsigned(IsWrite)};
      auto [It, New] = FactIndex.try_emplace(K, Facts.size());
      if (New)
        Facts.push_back(K);
      GenAt[I] = It->second;
    }
  };
  SmallPtrSet<const Instruction *, 32> Listed;
  for (const InstructionInfo &II : AllInstr) {
    Listed.insert(II.Inst);
    generate(II.Inst, II.isWriteOperation());
  }
  for (const auto &[Removed, Root] : DERemovedByDom) {
    if (Listed.contains(Root))
      generate(Removed, isa<StoreInst>(Removed));
    else
      ++NumAllPathsGateWithheld;
  }
  if (Facts.empty())
    return;
  const unsigned N = Facts.size();

  // The accesses that may be covered, each with the facts that would cover it.
  DenseMap<const Instruction *, size_t> Candidate;
  SmallVector<BitVector, 16> CoveredBy;
  for (size_t k = 0; k < AllInstr.size(); ++k) {
    const InstructionInfo &II = AllInstr[k];
    if (II.Flags & InstructionInfo::kDEVerified)
      continue; // covered by dominance already
    const std::optional<Addr> A = addrOf(II.Inst);
    if (!A)
      continue;
    BitVector By(N);
    for (unsigned f = 0; f < N; ++f) {
      const auto &[Base, Off, Size, IsWrite] = Facts[f];
      if (Base == A->Base && Off == A->Off && Size >= A->Size &&
          (IsWrite || !II.isWriteOperation()))
        By.set(f);
    }
    if (By.none())
      continue;
    Candidate[II.Inst] = CoveredBy.size();
    CoveredBy.push_back(std::move(By));
  }
  if (Candidate.empty())
    return;

  // An instruction dominance may not cross ends every fact.
  DenseMap<const Instruction *, bool> Barrier;
  auto isBarrier = [&](const Instruction &I) {
    auto [It, New] = Barrier.try_emplace(&I, false);
    if (New)
      It->second = classifySyncEffect(&I, TLI, SFI) & SYNC_BLOCKS_DOM;
    return It->second;
  };
  // The facts a block leaves, given those it starts with; with Found, the
  // candidates that every path reaches with a covering fact.
  auto transfer = [&](const BasicBlock &BB, BitVector Cur,
                      SmallPtrSetImpl<const Instruction *> *Found) {
    for (const Instruction &I : BB) {
      if (isBarrier(I)) {
        Cur.reset();
        continue;
      }
      if (Found)
        if (const auto C = Candidate.find(&I); C != Candidate.end())
          if (Cur.anyCommon(CoveredBy[C->second]))
            Found->insert(&I);
      if (const auto G = GenAt.find(&I); G != GenAt.end())
        Cur.set(G->second);
    }
    return Cur;
  };

  ReversePostOrderTraversal<Function *> RPOT(&F);
  DenseMap<const BasicBlock *, BitVector> Out;
  for (const BasicBlock *BB : RPOT)
    Out[BB] = BitVector(N, true);
  auto inOf = [&](const BasicBlock *BB) {
    if (BB->isEntryBlock())
      return BitVector(N);
    BitVector In(N, true);
    for (const BasicBlock *P : predecessors(BB))
      if (const auto It = Out.find(P); It != Out.end())
        In &= It->second; // an unreachable predecessor brings nothing
    return In;
  };
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const BasicBlock *BB : RPOT) {
      BitVector New = transfer(*BB, inOf(BB), nullptr);
      if (New != Out[BB]) {
        Out[BB] = std::move(New);
        Changed = true;
      }
    }
  }
#ifndef NDEBUG
  // The facts about bases each block defines: none may reach its entry.
  DenseMap<const BasicBlock *, BitVector> DefinedHere;
  for (unsigned f = 0; f < N; ++f)
    if (const auto *Def = dyn_cast<Instruction>(std::get<0>(Facts[f]))) {
      BitVector &D = DefinedHere[Def->getParent()];
      if (D.empty())
        D.resize(N);
      D.set(f);
    }
#endif
  SmallPtrSet<const Instruction *, 16> Covered;
  for (const BasicBlock *BB : RPOT) {
    BitVector In = inOf(BB);
#ifndef NDEBUG
    if (const auto It = DefinedHere.find(BB); It != DefinedHere.end())
      assert(!In.anyCommon(It->second) &&
             "a fact about a base reached the block that defines it");
#endif
    transfer(*BB, std::move(In), &Covered);
  }
  if (Covered.empty())
    return;
  NumCoveredByAllPaths += Covered.size();
  LLVM_DEBUG(for (const Instruction *I : Covered) dbgs()
             << "TSAN: all paths check the location of " << *I << "\n");

  // Every remaining check of a covered access's address may be its cover on
  // some path. Like dominance's covers, they stay where they are (no loop
  // range, no merging into an earlier check); in removal mode they also keep
  // their record on a race.
  DenseMap<std::pair<const Value *, int64_t>, SmallVector<Instruction *, 4>>
      Remaining;
  for (const InstructionInfo &II : AllInstr)
    if (!Covered.contains(II.Inst))
      if (const std::optional<Addr> A = addrOf(II.Inst))
        Remaining[{A->Base, A->Off}].push_back(II.Inst);
  for (const Instruction *I : Covered)
    if (const std::optional<Addr> A = addrOf(const_cast<Instruction *>(I)))
      for (Instruction *Cover : Remaining.lookup({A->Base, A->Off})) {
        DECoverUsed.insert(Cover);
        if (!ClDEVerified)
          DEKeepCover.insert(Cover);
      }
  if (ClDEVerified) {
    for (InstructionInfo &II : AllInstr)
      if (Covered.contains(II.Inst))
        II.Flags |= InstructionInfo::kDEVerified;
    return;
  }
  SmallVector<InstructionInfo, 8> Kept;
  Kept.reserve(AllInstr.size() - Covered.size());
  for (const InstructionInfo &II : AllInstr)
    if (!Covered.contains(II.Inst))
      Kept.push_back(II);
  AllInstr.swap(Kept);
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
//   checked-field <offset>    a pointer field of the named struct above that
//                             is covered only where the whole-program pass
//                             found every store to it storing NULL or a
//                             covered pointer, into stack objects nothing else
//                             writes (A50 M2); the summary carries the verdict
//   covered-arg <function> <n>  with -tsan-evconf-args: a function whose
//                             argument n is covered in a clone that the calls
//                             passing a covered pointer there call instead
// ---------------------------------------------------------------------------
namespace {
struct EvConfSpec {
  bool Valid = false;
  struct StructFields {
    std::string Name;               // empty for an anonymous struct
    SmallVector<uint64_t, 0> Shape; // an anonymous struct's member offsets
    SmallVector<std::string, 0> Types; // and their TBAA type names
    SmallVector<uint64_t, 4> Fields;
    SmallVector<uint64_t, 2> Checked; // checked-field: verified, see A50 M2
    SmallVector<uint64_t, 8> OwnerReads; // owner-reads: the field's loads only
  };
  SmallVector<StructFields, 4> Structs;
  SmallVector<std::string, 2> PtrIntoArg0;
  struct ZeroTerm { std::string Global; uint64_t Offset; unsigned Bytes; };
  SmallVector<ZeroTerm, 2> Zero;
  SmallVector<std::string, 2> Null;
  SmallVector<std::string, 4> Latch;
  struct CoveredArg { std::string Fn; unsigned ArgNo; };
  SmallVector<CoveredArg, 2> CoveredArgs;
  /// EVCONF-FIELDS: the functions that read fields of an object their thread
  /// does not own; their loads, and those of every function they reach, stay
  /// checked.
  SmallVector<std::string, 4> ForeignReaders;
  /// EVCONF-FIELDS: external functions the target library does not know that
  /// call no function of the program (the library's contract, A2-LIB); a
  /// foreign reader's call to any other unknown external may call back every
  /// address-taken function.
  SmallVector<std::string, 8> CallbackFree;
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
    else if (W[0] == "checked-field" && W.size() == 2 &&
             !W[1].getAsInteger(10, N) && !Spec.Structs.empty() &&
             !Spec.Structs.back().Name.empty())
      Spec.Structs.back().Checked.push_back(N);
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
    else if (W[0] == "owner-reads" && W.size() == 2 &&
             !W[1].getAsInteger(10, N) && !Spec.Structs.empty())
      Spec.Structs.back().OwnerReads.push_back(N);
    else if (W[0] == "foreign-reader" && W.size() == 2)
      Spec.ForeignReaders.push_back(W[1].str());
    else if (W[0] == "callback-free" && W.size() == 2)
      Spec.CallbackFree.push_back(W[1].str());
    else if (W[0] == "covered-arg" && W.size() == 3 &&
             !W[2].getAsInteger(10, N) && N < 64 &&
             !W[1].contains(".evconf"))
      Spec.CoveredArgs.push_back({W[1].str(), unsigned(N)});
    else
      Bad();
  }
  // Fail closed: without a struct, a field and a latch the spec covers
  // nothing safely, so it covers nothing; an anonymous struct needs its
  // members.
  Spec.Valid = !Spec.Structs.empty() && !Spec.Latch.empty() &&
               llvm::all_of(Spec.Structs, [](const auto &St) {
                 return (!St.Fields.empty() || !St.Checked.empty()) &&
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
// EVCONF-FIELDS: "evconf-foreign-set <n>", then one "evconf-foreign <name>" per
// member of the foreign set; without the first line a unit skips no load.
static const std::string EvConfForeignSetPrefix = "evconf-foreign-set ";
static const std::string EvConfForeignPrefix = "evconf-foreign ";
// The first line after the summary header (openSummary skips every '#' line).
static const std::string EvConfSpecPrefix = "evconf-spec ";
// A checked field the whole-program pass verified: "<struct> <offset>", then
// the counts the build's gate pins (A50 M2).
static const std::string EvConfFieldPrefix = "evconf-field ";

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

/// The checked fields taken as covered for the module whose info was computed
/// last, as (index of the struct in the spec, offset): verified on the whole
/// program, or verified there according to the summary (A50 M2).
static DenseSet<std::pair<unsigned, uint64_t>> EvConfVerified;

/// The struct-path TBAA tag of \p I: its base type node, that type's name and
/// the offset.
static bool evconfTag(const Instruction &I, const MDNode *&Base,
                      StringRef &Name, uint64_t &Off) {
  const MDNode *Tag = I.getMetadata(LLVMContext::MD_tbaa);
  if (!Tag || Tag->getNumOperands() < 3 || !isa<MDNode>(Tag->getOperand(0)))
    return false;
  Base = cast<MDNode>(Tag->getOperand(0));
  const auto *N =
      Base->getNumOperands() ? dyn_cast<MDString>(Base->getOperand(0)) : nullptr;
  const auto *O = mdconst::dyn_extract<ConstantInt>(Tag->getOperand(2));
  if (!N || !O)
    return false;
  Name = N->getString();
  Off = O->getZExtValue();
  return true;
}

/// A load of an owner-memory field: its TBAA struct-path tag names one of the
/// spec's structs as the base type, at one of that struct's field offsets, or
/// at a checked field verified for this program.
static bool isEvConfFieldLoad(const LoadInst *LI, const EvConfSpec &S) {
  if (!LI->getType()->isPointerTy())
    return false;
  const MDNode *Base;
  StringRef Name;
  uint64_t Off;
  if (!evconfTag(*LI, Base, Name, Off))
    return false;
  for (unsigned I = 0, E = S.Structs.size(); I != E; ++I) {
    const EvConfSpec::StructFields &St = S.Structs[I];
    if (evconfBaseIs(Base, Name, St) &&
        (llvm::is_contained(St.Fields, Off) ||
         (llvm::is_contained(St.Checked, Off) &&
          EvConfVerified.contains({I, Off}))))
      return true;
  }
  return false;
}

static constexpr const char *EvConfCloneAttr = "tsan-evconf-clone";

/// The clone's name carries the argument and the spec's digest (A50 L3): a unit
/// built under another spec, whose guard may have other terms, finds no clone
/// of that name, and its call stays as it was.
static std::string evconfCloneName(StringRef Fn, unsigned ArgNo) {
  static const std::string Digest = evconfSpecDigest();
  return (Fn + ".evconf" + Twine(ArgNo) + "." + Digest).str();
}

/// The covered argument of a covered-arg clone (-tsan-evconf-args), or null
/// for any other function.
static const Argument *evconfCloneArg(const Function &F) {
  const Attribute A = F.getFnAttribute(EvConfCloneAttr);
  unsigned N;
  if (!A.isStringAttribute() || A.getValueAsString().getAsInteger(10, N) ||
      N >= F.arg_size())
    return nullptr;
  return F.getArg(N);
}

/// Whether \p I may set the latch: a call (other than an intrinsic without side
/// effects), or a latch store inlined from a lend function's body (A35b).
static bool evconfMayLend(const Instruction &I) {
  if (isEvConfLatchStore(I))
    return true;
  if (const auto *CB = dyn_cast<CallBase>(&I))
    return !isa<IntrinsicInst>(CB) ||
           (CB->mayHaveSideEffects() && !isa<DbgInfoIntrinsic>(CB) &&
            !CB->isLifetimeStartOrEnd());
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
  /// The summary's lines that carry a source checksum, as "<function> <n>":
  /// the parameters some unit may trust, which this unit's calls must pass a
  /// covered pointer, and whose functions it must not take the address of
  /// (A50 L1, A54 L1).
  StringSet<> Claims;
  /// EVCONF-FIELDS: the foreign set (plain names), and whether it is known:
  /// computed on the whole program, or read from its summary.
  StringSet<> Foreign;
  bool ForeignKnown = false;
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

/// Whether every call of \p F is a direct call in this module: \p F has local
/// linkage, or under -tsan-whole-program nothing outside the program names it,
/// and nothing takes its address.
static bool evconfAllCallsHere(const Function &F) {
  if (F.isDeclaration() || F.use_empty() ||
      !(F.hasLocalLinkage() ||
        (TsanWholeProgram && !isNamedOutsideProgram(F))))
    return false;
  for (const Use &U : F.uses()) {
    const auto *CB = dyn_cast<CallBase>(U.getUser());
    if (!CB || !CB->isCallee(&U))
      return false;
  }
  return true;
}

/// A value a checked field may hold: NULL, a covered pointer, or a phi or
/// select of such values. NULL is no object's address, so a field holding it
/// gives no access the in-bounds premise allows.
static bool evconfStoredOK(const Value *V, const EvConfSpec &S,
                           const DenseSet<const Argument *> &Args,
                           SmallPtrSetImpl<const Value *> &Visited) {
  V = V->stripPointerCasts();
  if (isa<ConstantPointerNull>(V))
    return true;
  if (isa<PHINode>(V) || isa<SelectInst>(V)) {
    if (!Visited.insert(V).second)
      return true; // a cycle adds no new source
    if (const auto *Sel = dyn_cast<SelectInst>(V))
      return evconfStoredOK(Sel->getTrueValue(), S, Args, Visited) &&
             evconfStoredOK(Sel->getFalseValue(), S, Args, Visited);
    return llvm::all_of(cast<PHINode>(V)->incoming_values(),
                        [&](const Value *In) {
                          return evconfStoredOK(In, S, Args, Visited);
                        });
  }
  SmallPtrSet<const Value *, 16> CoveredVisited;
  return evconfCovered(V, S, Args, CoveredVisited);
}

/// A50 M2: whether the whole program \p M keeps checked field \p Off of the
/// spec's struct \p StIdx as the spec says, with \p Args the covered
/// arguments under the assumption that it does.
///  1. Every store tagged with the field stores NULL or a covered pointer. The
///     field's own loads count as covered: by induction over the stores, as a
///     slot's first value comes from elsewhere.
///  2. Every object an access tagged with the struct reaches is a stack
///     object, reached through GEPs, phis, selects and the parameters of
///     functions whose every call is here; and nothing writes such an object
///     but stores tagged with the struct: no memory intrinsic, no other store,
///     no callee outside that set, and its address is never stored.
/// The objects are found from the tagged accesses, not from IR types, which
/// llvm-link may merge with an identical struct type.
static bool evconfFieldVerified(const Module &M, const EvConfSpec &S,
                                unsigned StIdx, uint64_t Off,
                                const DenseSet<const Argument *> &Args,
                                unsigned &NStores, unsigned &NObjects,
                                std::string &Why) {
  const EvConfSpec::StructFields &St = S.Structs[StIdx];
  auto isSt = [&](const Instruction &I, uint64_t &O) {
    const MDNode *Base;
    StringRef Name;
    return evconfTag(I, Base, Name, O) && evconfBaseIs(Base, Name, St);
  };
  NStores = NObjects = 0;
  SmallVector<const Value *, 16> Back;
  for (const Function &F : M)
    for (const Instruction &I : instructions(F)) {
      uint64_t O;
      if (!(isa<LoadInst>(I) || isa<StoreInst>(I)) || !isSt(I, O))
        continue;
      Back.push_back(getLoadStorePointerOperand(&I));
      const auto *SI = dyn_cast<StoreInst>(&I);
      if (!SI || O != Off)
        continue;
      ++NStores;
      SmallPtrSet<const Value *, 16> Visited;
      if (!evconfStoredOK(SI->getValueOperand(), S, Args, Visited)) {
        Why = ("a store in " + F.getName() + " stores a pointer that is not "
               "covered").str();
        return false;
      }
    }
  // 2, backwards: the objects.
  SmallPtrSet<const Value *, 8> Roots;
  SmallPtrSet<const Value *, 32> SeenBack;
  while (!Back.empty()) {
    const Value *V = Back.pop_back_val()->stripPointerCasts();
    if (!SeenBack.insert(V).second)
      continue;
    if (isa<AllocaInst>(V)) {
      Roots.insert(V);
    } else if (const auto *GEP = dyn_cast<GetElementPtrInst>(V)) {
      Back.push_back(GEP->getPointerOperand());
    } else if (const auto *PN = dyn_cast<PHINode>(V)) {
      for (const Value *In : PN->incoming_values())
        Back.push_back(In);
    } else if (const auto *Sel = dyn_cast<SelectInst>(V)) {
      Back.push_back(Sel->getTrueValue());
      Back.push_back(Sel->getFalseValue());
    } else if (const auto *A = dyn_cast<Argument>(V);
               A && evconfAllCallsHere(*A->getParent())) {
      for (const User *U : A->getParent()->users()) {
        const auto *CB = cast<CallBase>(U);
        if (A->getArgNo() >= CB->arg_size()) {
          Why = "a call passes too few arguments";
          return false;
        }
        Back.push_back(CB->getArgOperand(A->getArgNo()));
      }
    } else {
      Why = "an object holding the struct is not a stack object";
      return false;
    }
  }
  // 2, forwards: nothing else writes them.
  SmallVector<const Value *, 32> Fwd(Roots.begin(), Roots.end());
  SmallPtrSet<const Value *, 32> SeenFwd;
  while (!Fwd.empty()) {
    const Value *V = Fwd.pop_back_val();
    if (!SeenFwd.insert(V).second)
      continue;
    for (const Use &U : V->uses()) {
      const auto *I = dyn_cast<Instruction>(U.getUser());
      uint64_t O;
      if (!I) {
        Why = "an object holding the struct is used by a constant";
        return false;
      }
      if (isa<GetElementPtrInst>(I) || isa<PHINode>(I) || isa<SelectInst>(I) ||
          isa<BitCastInst>(I) || isa<AddrSpaceCastInst>(I)) {
        Fwd.push_back(I);
        continue;
      }
      if (isa<LoadInst>(I) || isa<ICmpInst>(I))
        continue;
      if (const auto *SI = dyn_cast<StoreInst>(I)) {
        if (U.getOperandNo() == SI->getPointerOperandIndex() && isSt(*SI, O))
          continue;
        Why = ("in " + I->getFunction()->getName() +
               ", a store not tagged with the struct writes an object holding "
               "it, or its address is stored")
                  .str();
        return false;
      }
      if (const auto *CB = dyn_cast<CallBase>(I)) {
        if (CB->isLifetimeStartOrEnd())
          continue;
        const Function *Callee = CB->getCalledFunction();
        if (Callee && CB->isArgOperand(&U) && evconfAllCallsHere(*Callee) &&
            CB->getArgOperandNo(&U) < Callee->arg_size()) {
          Fwd.push_back(Callee->getArg(CB->getArgOperandNo(&U)));
          continue;
        }
        Why = ("in " + I->getFunction()->getName() +
               ", an object holding the struct is passed to a call that may "
               "write it")
                  .str();
        return false;
      }
      Why = ("in " + I->getFunction()->getName() + ", an object holding the "
             "struct is used by an instruction that may let it be written")
                .str();
      return false;
    }
  }
  NObjects = Roots.size();
  return true;
}

/// -tsan-evconf-fields, with verified dominance elimination whenever DE runs
/// (audit A58 L8): in removal mode a guarded owner-read could cover a load the
/// owner-read test does not take (one with no debug location, a scalar tag or
/// a foreign frame), which would go unchecked whenever the owner-read is
/// skipped. Verified DE keeps the covered load's own hit test.
static bool evconfFieldsOn() {
  if (!ClEvConfFields)
    return false;
  if ((ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
       ClUseDominanceAnalysisPostDom) &&
      !ClDEVerified) {
    static bool Warned = false;
    if (!Warned) {
      Warned = true;
      errs() << "warning: -tsan-evconf-fields needs -tsan-de-verified with the "
                "dominance analysis; no owner-reads load is guarded\n";
    }
    return false;
  }
  return true;
}

/// A function's name without the suffixes the whole-program link and
/// EVCONF-ARGS add (".<n>" to a renamed local, ".evconf<n>.<digest>" to a
/// clone): the name a unit's compile knows it by.
static StringRef evconfPlainName(StringRef N) {
  N = N.split(".evconf").first;
  auto [Head, Tail] = N.rsplit('.');
  if (!Tail.empty() && Head != N && llvm::all_of(Tail, isDigit))
    return Head;
  return N;
}

/// The names of the functions whose code \p F holds: its own, and the
/// DISubprogram of every frame of its instructions' inlining chains.
static void evconfCodeNames(const Function &F, StringSet<> &Names) {
  Names.insert(evconfPlainName(F.getName()));
  for (const Instruction &I : instructions(F))
    for (const DILocation *L = I.getDebugLoc().get(); L; L = L->getInlinedAt())
      if (const DISubprogram *SP = L->getScope()->getSubprogram()) {
        Names.insert(SP->getName());
        if (!SP->getLinkageName().empty())
          Names.insert(SP->getLinkageName());
      }
}

/// EVCONF-FIELDS: whether \p F holds a member of the foreign set's code (A58
/// M2): the decision is the function's as a whole, so a load whose debug
/// location a merge reduced to the function's own scope is still taken as the
/// member's.
static bool evconfHoldsForeign(const Function &F, const StringSet<> &Foreign) {
  StringSet<> Names;
  evconfCodeNames(F, Names);
  return llvm::any_of(Names.keys(),
                      [&](StringRef N) { return Foreign.contains(N); });
}

/// EVCONF-FIELDS, on the whole program: the foreign set, as names. A function
/// is a member when its code holds a member's (its own name, or a frame
/// inlined into it), starting from the foreign readers the spec names; and so
/// is every function a member calls: a direct callee, every address-taken
/// function of an indirect call's type, and every address-taken function after
/// an external call that may call back (one given a function's address, one
/// known to take callbacks, or one the target library does not know, unless
/// the spec calls it callback-free). Every frame inlined into a member is put
/// in the set too, so a unit that keeps such a helper out of line finds it
/// (A58 M2). False, with no set, when a named reader is nowhere in the
/// program.
static bool evconfForeignSet(const Module &M, const EvConfSpec &S,
                             StringSet<> &Out) {
  TargetLibraryInfoImpl TLII(Triple(M.getTargetTriple()));
  TargetLibraryInfo TLI(TLII);
  SmallVector<const Function *, 32> AddrTaken;
  DenseMap<const Function *, StringSet<>> Code;
  for (const Function &F : M) {
    if (F.isDeclaration())
      continue;
    evconfCodeNames(F, Code[&F]);
    if (F.hasAddressTaken())
      AddrTaken.push_back(&F);
  }
  for (const std::string &N : S.ForeignReaders) {
    if (llvm::none_of(Code,
                      [&](const auto &E) { return E.second.contains(N); })) {
      errs() << "warning: -tsan-evconf-spec: foreign-reader " << N
             << " is not in the program; no owner-reads load is guarded\n";
      return false;
    }
    Out.insert(N);
  }
  static const char *const Takers[] = {
      "qsort",  "qsort_r",       "bsearch", "atexit", "at_quick_exit",
      "__cxa_atexit", "on_exit", "pthread_once", "pthread_create", "tsearch",
      "tfind",  "tdelete",       "twalk",   "lfind",  "lsearch"};
  auto mayCallBack = [&](const Function &Callee) {
    const StringRef Name = Callee.getName();
    if (llvm::any_of(Takers, [&](const char *T) { return Name == T; }))
      return true;
    if (llvm::is_contained(S.CallbackFree, Name))
      return false;
    LibFunc LF;
    return !(TLI.getLibFunc(Callee, LF) && TLI.has(LF));
  };
  SmallPtrSet<const Function *, 32> In;
  for (bool Changed = true; Changed;) {
    Changed = false;
    SmallVector<const Function *, 32> Work;
    auto add = [&](const Function *F) {
      if (In.insert(F).second)
        Work.push_back(F);
    };
    for (const auto &E : Code)
      if (!In.contains(E.first) &&
          llvm::any_of(E.second.keys(),
                       [&](StringRef N) { return Out.contains(N); }))
        add(E.first);
    while (!Work.empty()) {
      const Function *F = Work.pop_back_val();
      Changed = true;
      for (const auto &E : Code[F])
        Out.insert(E.getKey());
      for (const Instruction &I : instructions(*F)) {
        const auto *CB = dyn_cast<CallBase>(&I);
        if (!CB || CB->isInlineAsm() || isa<IntrinsicInst>(CB))
          continue;
        const auto *Callee =
            dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
        if (Callee && !Callee->isDeclaration()) {
          add(Callee);
          continue;
        }
        if (Callee) {
          if (mayCallBack(*Callee) || llvm::any_of(CB->args(), [](const Use &A) {
                return isa<Function>(A->stripPointerCasts());
              }))
            for (const Function *G : AddrTaken)
              add(G);
          continue;
        }
        for (const Function *G : AddrTaken)
          if (G->getFunctionType() == CB->getFunctionType())
            add(G);
      }
    }
  }
  return true;
}

/// EVCONF-FIELDS: whether \p LI reads an owner-reads field in code that is no
/// foreign reader's: neither its function nor any function inlined at its
/// position is in \p Foreign. A load without a debug location cannot show
/// what was inlined there, and is not taken.
static bool evconfOwnerRead(const LoadInst &LI, const EvConfSpec &S,
                            const StringSet<> &Foreign) {
  if (!LI.isSimple())
    return false;
  const MDNode *Base;
  StringRef Name;
  uint64_t Off;
  if (!evconfTag(LI, Base, Name, Off) ||
      llvm::none_of(S.Structs, [&](const EvConfSpec::StructFields &St) {
        return llvm::is_contained(St.OwnerReads, Off) &&
               evconfBaseIs(Base, Name, St);
      }))
    return false;
  if (Foreign.contains(evconfPlainName(LI.getFunction()->getName())))
    return false;
  const DILocation *L = LI.getDebugLoc().get();
  if (!L)
    return false;
  for (; L; L = L->getInlinedAt()) {
    const DISubprogram *SP = L->getScope()->getSubprogram();
    if (!SP || Foreign.contains(SP->getName()) ||
        (!SP->getLinkageName().empty() &&
         Foreign.contains(SP->getLinkageName())))
      return false;
  }
  return true;
}

/// -tsan-evconf-fields-report, on the whole program, for the gate's code
/// facts: the foreign set; every write to a field of a struct with owner-reads
/// lines; and where such a struct's pointers come from and go: "source"
/// lines for the loads and external calls that give one, "sink" lines for the
/// places one is stored to (its store's TBAA field, or a global), "call" lines
/// for the external and indirect callees one is passed to, "param" lines for
/// an address-taken function's parameter that is one (its indirect callers are
/// not seen).
static void evconfFieldsReport(const Module &M, const EvConfSpec &S,
                               const StringSet<> &Foreign) {
  std::error_code EC;
  raw_fd_ostream OS(ClEvConfFieldsReport, EC, sys::fs::OF_Text);
  if (EC) {
    errs() << "warning: -tsan-evconf-fields-report: " << EC.message() << "\n";
    return;
  }
  StringSet<> Lines;
  for (const auto &E : Foreign)
    Lines.insert(("foreign " + E.getKey()).str());
  auto structOf = [&](const Instruction &I,
                      uint64_t &Off) -> const EvConfSpec::StructFields * {
    const MDNode *Base;
    StringRef Name;
    if (!evconfTag(I, Base, Name, Off))
      return nullptr;
    for (const EvConfSpec::StructFields &St : S.Structs)
      if (!St.OwnerReads.empty() && evconfBaseIs(Base, Name, St))
        return &St;
    return nullptr;
  };
  // A struct-path tag names a field (its base type is not the access type); a
  // scalar tag ("any pointer") names no place. Anonymous structs all have the
  // empty name, so each is named by its shape: its member count and its last
  // member's offset ("anon18m6928" is memcached's LIBEVENT_THREAD).
  auto place = [&](const Instruction &I, const Value *Ptr) -> std::string {
    const MDNode *Base;
    StringRef Name;
    uint64_t Off;
    const MDNode *Tag = I.getMetadata(LLVMContext::MD_tbaa);
    if (evconfTag(I, Base, Name, Off) &&
        Tag->getOperand(0) != Tag->getOperand(1)) {
      if (!Name.empty())
        return (Name + ":" + Twine(Off)).str();
      const unsigned N = Base->getNumOperands();
      const auto *Last =
          N >= 3 ? mdconst::dyn_extract<ConstantInt>(Base->getOperand(N - 1))
                 : nullptr;
      return ("anon" + Twine((N - 1) / 2) + "m" +
              Twine(Last ? Last->getZExtValue() : 0) + ":" + Twine(Off))
          .str();
    }
    if (const auto *GV = dyn_cast<GlobalVariable>(getUnderlyingObject(Ptr, 0)))
      return ("global:" + GV->getName()).str();
    return "untyped";
  };
  auto fn = [](const Instruction &I) {
    return evconfPlainName(I.getFunction()->getName()).str();
  };
  SmallVector<const Function *, 32> AddrTaken;
  for (const Function &F : M)
    if (!F.isDeclaration() && F.hasAddressTaken())
      AddrTaken.push_back(&F);
  // Two sets. Back: values that are such a pointer, because one is the base of
  // an access tagged with the struct, or flows into one (a phi's or select's
  // incoming value, a cast's or zero-offset GEP's operand, a caller's
  // argument for such a parameter, a defined callee's returned value). Fwd:
  // values that carry one: Back's, and what they flow into directly (a cast, a
  // zero-offset GEP, a callee's parameter, a caller's result, and a phi or
  // select whose every incoming value carries one or is null). A merge with
  // anything else is not followed, so a phi of a conn and an item never makes
  // the item's stores a conn's; a place is reported where one is stored, and
  // found again where a load from it is used as one (a "source").
  DenseSet<const Value *> Back, Fwd;
  SmallVector<const Value *, 64> BW, FW;
  // A constant other than a global (null, undef, an expression) is no
  // struct's pointer: a phi's null incoming value would otherwise make every
  // store of null a sink.
  auto ptr = [](const Value *V) {
    return V->getType()->isPointerTy() &&
           (!isa<Constant>(V) || isa<GlobalValue>(V));
  };
  auto fwd = [&](const Value *V) {
    V = V->stripPointerCasts();
    if (ptr(V) && Fwd.insert(V).second)
      FW.push_back(V);
  };
  auto back = [&](const Value *V) {
    V = V->stripPointerCasts();
    if (ptr(V) && Back.insert(V).second)
      BW.push_back(V);
    fwd(V);
  };
  for (const Function &F : M)
    for (const Instruction &I : instructions(F)) {
      const Value *P = nullptr;
      if (const auto *LI = dyn_cast<LoadInst>(&I))
        P = LI->getPointerOperand();
      else if (const auto *SI = dyn_cast<StoreInst>(&I))
        P = SI->getPointerOperand();
      else if (const auto *RMW = dyn_cast<AtomicRMWInst>(&I))
        P = RMW->getPointerOperand();
      else if (const auto *CX = dyn_cast<AtomicCmpXchgInst>(&I))
        P = CX->getPointerOperand();
      if (!P)
        continue;
      uint64_t Off;
      const EvConfSpec::StructFields *St = structOf(I, Off);
      if (!St)
        continue;
      back(getUnderlyingObject(P, 0));
      if (!isa<LoadInst>(I))
        Lines.insert(("writer " + (St->Name.empty() ? "anon" : St->Name) +
                      " " + Twine(Off) + " " + fn(I))
                         .str());
    }
  // A merge carries one when every incoming value does or is null.
  auto carries = [&](const Value *In) {
    In = In->stripPointerCasts();
    return Fwd.contains(In) || isa<ConstantPointerNull>(In) ||
           isa<UndefValue>(In);
  };
  SmallVector<const Instruction *, 16> Merges;
  for (;;) {
    while (!BW.empty() || !FW.empty()) {
      if (!BW.empty()) {
        const Value *V = BW.pop_back_val();
        if (const auto *A = dyn_cast<Argument>(V)) {
          const Function *F = A->getParent();
          if (F->hasAddressTaken())
            Lines.insert(("param " + evconfPlainName(F->getName()) + " " +
                          Twine(A->getArgNo()))
                             .str());
          for (const Use &FU : F->uses())
            if (const auto *CB = dyn_cast<CallBase>(FU.getUser());
                CB && CB->isCallee(&FU) && A->getArgNo() < CB->arg_size())
              back(CB->getArgOperand(A->getArgNo()));
        } else if (const auto *LI = dyn_cast<LoadInst>(V)) {
          Lines.insert("source " + place(*LI, LI->getPointerOperand()) + " " +
                       fn(*LI));
        } else if (const auto *CB = dyn_cast<CallBase>(V)) {
          const auto *Callee =
              dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
          if (Callee && !Callee->isDeclaration()) {
            for (const Instruction &I : instructions(*Callee))
              if (const auto *R = dyn_cast<ReturnInst>(&I);
                  R && R->getReturnValue())
                back(R->getReturnValue());
          } else {
            Lines.insert(("source call " +
                          (Callee ? Callee->getName() : StringRef("indirect")) +
                          " " + fn(*CB))
                             .str());
          }
        } else if (const auto *PN = dyn_cast<PHINode>(V)) {
          for (const Value *In : PN->incoming_values())
            back(In);
        } else if (const auto *Sel = dyn_cast<SelectInst>(V)) {
          back(Sel->getTrueValue());
          back(Sel->getFalseValue());
        } else if (const auto *GEP = dyn_cast<GEPOperator>(V)) {
          // An interior pointer taken for the struct's (container_of) is
          // reported, not followed (A58 L5).
          if (GEP->hasAllZeroIndices())
            back(GEP->getPointerOperand());
          else if (const auto *GI = dyn_cast<Instruction>(V))
            Lines.insert("source gep " + fn(*GI));
          else
            Lines.insert("source gep constant");
        } else if (const auto *Fr = dyn_cast<FreezeInst>(V)) {
          back(Fr->getOperand(0));
        } else if (isa<IntToPtrInst>(V) || isa<ExtractValueInst>(V)) {
          Lines.insert(std::string("source ") +
                       (isa<IntToPtrInst>(V) ? "inttoptr " : "extractvalue ") +
                       fn(*cast<Instruction>(V)));
        } else if (const auto *GV = dyn_cast<GlobalValue>(V)) {
          Lines.insert(("source " + GV->getName()).str());
        }
        continue;
      }
      const Value *V = FW.pop_back_val();
      for (const User *U : V->users()) {
        if (const auto *SI = dyn_cast<StoreInst>(U)) {
          if (SI->getValueOperand()->stripPointerCasts() != V)
            continue;
          Lines.insert("sink " + place(*SI, SI->getPointerOperand()) + " " +
                       fn(*SI));
        } else if (const auto *CB = dyn_cast<CallBase>(U)) {
          const auto *Callee =
              dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
          for (unsigned N = 0, E = CB->arg_size(); N != E; ++N) {
            if (CB->getArgOperand(N)->stripPointerCasts() != V)
              continue;
            if (Callee && !Callee->isDeclaration()) {
              // A member handing one to a non-member (A58 L3).
              if (Foreign.contains(fn(*CB)) &&
                  !Foreign.contains(evconfPlainName(Callee->getName())))
                Lines.insert(("escape call " + Callee->getName() + " " +
                              Twine(N) + " " + fn(*CB))
                                 .str());
              if (N < Callee->arg_size())
                fwd(Callee->getArg(N));
              else
                Lines.insert(("call vararg " + Callee->getName() + " " +
                              Twine(N) + " " + fn(*CB))
                                 .str());
            } else if (Callee) {
              if (!isa<IntrinsicInst>(CB))
                Lines.insert(("call " + Callee->getName() + " " + Twine(N) +
                              " " + fn(*CB))
                                 .str());
            } else {
              Lines.insert(
                  ("call indirect " + Twine(N) + " " + fn(*CB)).str());
              for (const Function *G : AddrTaken)
                if (G->getFunctionType() == CB->getFunctionType() &&
                    N < G->arg_size())
                  fwd(G->getArg(N));
            }
          }
        } else if (const auto *R = dyn_cast<ReturnInst>(U)) {
          if (Foreign.contains(fn(*R)))
            Lines.insert("escape return " + fn(*R));
          for (const User *CU : R->getFunction()->users())
            if (const auto *CB = dyn_cast<CallBase>(CU))
              fwd(CB);
        } else if (isa<PHINode>(U) || isa<SelectInst>(U)) {
          Merges.push_back(cast<Instruction>(U));
        } else if (isa<CastInst>(U)) {
          fwd(U);
        } else if (const auto *GEP = dyn_cast<GEPOperator>(U);
                   GEP && GEP->hasAllZeroIndices()) {
          // The same address; an interior pointer is not the struct's.
          fwd(U);
        }
      }
    }
    // The merges seen: one whose every incoming value now carries one carries
    // one too; until none changes.
    bool Changed = false;
    for (const Instruction *I : Merges) {
      if (Fwd.contains(I))
        continue;
      const bool All =
          isa<PHINode>(I)
              ? llvm::all_of(cast<PHINode>(I)->incoming_values(), carries)
              : carries(cast<SelectInst>(I)->getTrueValue()) &&
                    carries(cast<SelectInst>(I)->getFalseValue());
      if (All) {
        fwd(I);
        Changed = true;
      }
    }
    if (!Changed)
      break;
  }
  // A write through a field's address has no tag (A58 L1): every call or store
  // that receives the address of an owner-reads field of such a pointer. A
  // field at offset 0 has the struct's own address, a sink or call above.
  {
    const DataLayout &DL = M.getDataLayout();
    DenseSet<uint64_t> Offs;
    for (const EvConfSpec::StructFields &St : S.Structs)
      Offs.insert(St.OwnerReads.begin(), St.OwnerReads.end());
    for (const Function &F : M)
      for (const Instruction &I : instructions(F)) {
        auto check = [&](const Value *P, const Twine &What) {
          int64_t Off = 0;
          const Value *B = GetPointerBaseWithConstantOffset(P, Off, DL);
          if (Off > 0 && Offs.count(uint64_t(Off)) &&
              Back.contains(B->stripPointerCasts()))
            Lines.insert(("addr " + Twine(Off) + " " + What + " " + fn(I)).str());
        };
        if (const auto *CB = dyn_cast<CallBase>(&I)) {
          const auto *Callee =
              dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts());
          for (unsigned N = 0, E = CB->arg_size(); N != E; ++N)
            if (CB->getArgOperand(N)->getType()->isPointerTy())
              check(CB->getArgOperand(N),
                    "call " +
                        (Callee ? Callee->getName() : StringRef("indirect")) +
                        " " + Twine(N));
        } else if (const auto *SI = dyn_cast<StoreInst>(&I)) {
          if (SI->getValueOperand()->getType()->isPointerTy())
            check(SI->getValueOperand(), "store");
        }
      }
  }
  std::vector<std::string> Sorted;
  for (const auto &E : Lines)
    Sorted.push_back(E.getKey().str());
  llvm::sort(Sorted);
  for (const std::string &L : Sorted)
    OS << L << "\n";
}

static const EvConfModuleInfo &evconfModuleInfo(const Module &M,
                                                const EvConfSpec &S) {
  static EvConfModuleInfo Info;
  if (Info.Mod == &M)
    return Info;
  Info.Mod = &M;
  Info.Args.clear();
  Info.Claims.clear();
  Info.Foreign.clear();
  Info.ForeignKnown = false;
  EvConfVerified.clear();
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
        if (StringRef(Line).starts_with(EvConfForeignSetPrefix)) {
          // The count comes last (A58 L4): a summary cut short has none, or
          // one that does not match the members read before it.
          unsigned N;
          Info.ForeignKnown = !StringRef(Line)
                                   .drop_front(EvConfForeignSetPrefix.size())
                                   .trim()
                                   .getAsInteger(10, N) &&
                              N == Info.Foreign.size();
          continue;
        }
        if (StringRef(Line).starts_with(EvConfForeignPrefix)) {
          Info.Foreign.insert(
              StringRef(Line).drop_front(EvConfForeignPrefix.size()).trim());
          continue;
        }
        if (StringRef(Line).starts_with(EvConfFieldPrefix)) {
          SmallVector<StringRef, 4> FW;
          StringRef(Line)
              .drop_front(EvConfFieldPrefix.size())
              .split(FW, ' ', -1, /*KeepEmpty=*/false);
          uint64_t O;
          if (FW.size() >= 2 && !FW[1].getAsInteger(10, O))
            for (unsigned I = 0, E = S.Structs.size(); I != E; ++I)
              if (!S.Structs[I].Name.empty() && S.Structs[I].Name == FW[0] &&
                  llvm::is_contained(S.Structs[I].Checked, O))
                EvConfVerified.insert(std::make_pair(I, O));
          continue;
        }
        SmallVector<StringRef, 3> W;
        StringRef(Line).split(W, ' ', -1, /*KeepEmpty=*/false);
        unsigned ArgNo;
        if (W.size() >= 3 && W[2] != "-" && !W[1].getAsInteger(10, ArgNo))
          Info.Claims.insert((W[0] + " " + Twine(ArgNo)).str());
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
    if (evconfCloneArg(F) || !evconfAllCallsHere(F))
      continue;
    Cands.push_back(&F);
    for (const Argument &A : F.args())
      if (A.getType()->isPointerTy())
        Info.Args.insert(&A);
  }
  Info.Args.insert(FromSummary.begin(), FromSummary.end());
  // A covered-arg clone is called only where its argument is covered
  // (insertEvConfArgs), from this unit or from another: the argument is
  // covered by construction, whatever this unit's calls pass. Not a candidate,
  // so the fixed point never drops it.
  for (const Function &F : M)
    if (const Argument *A = evconfCloneArg(F); A && !F.isDeclaration())
      Info.Args.insert(A);
  // A50 M2: under -tsan-whole-program each checked field is first taken as
  // covered, and dropped if the program does not keep it so; the arguments'
  // fixed point is then made again without it, and the other fields checked
  // again. A greatest fixed point, as for the arguments: a field's stores may
  // store what its loads read.
  if (TsanWholeProgram)
    for (unsigned I = 0, E = S.Structs.size(); I != E; ++I)
      for (uint64_t O : S.Structs[I].Checked)
        EvConfVerified.insert(std::make_pair(I, O));
  const DenseSet<const Argument *> Init = Info.Args;
  DenseMap<std::pair<unsigned, uint64_t>, std::pair<unsigned, unsigned>>
      FieldCounts;
  for (;;) {
    Info.Args = Init;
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
    // A per-unit compile takes a field from the summary only if its own module
    // keeps it too (audit A54 M1): the line carries no source checksum, and a
    // unit changed since the summary was made, or compiled under another macro,
    // must not inherit the verdict. Only local-linkage callees are followed
    // here (evconfAllCallsHere), and a root that passes rule 2 never leaves its
    // unit, so the whole program's verdict needs nothing beyond this module.
    SmallVector<std::pair<unsigned, uint64_t>, 2> Dropped;
    for (const auto &K : EvConfVerified) {
      unsigned NStores, NObjects;
      std::string Why;
      if (evconfFieldVerified(M, S, K.first, K.second, Info.Args, NStores,
                              NObjects, Why)) {
        FieldCounts[K] = {NStores, NObjects};
        continue;
      }
      // Per unit the summary vouched for the field: under
      // -tsan-summary-mismatch-fatal its drop fails the compile, as any
      // summary this compile cannot use does (A54b I3).
      if (!TsanWholeProgram && tsanSummaryMismatchFatal())
        report_fatal_error(Twine(EvConfSummaryFileName) + ": checked-field " +
                               Twine(K.second) + " of " +
                               S.Structs[K.first].Name +
                               " is not covered in this unit: " + Why,
                           /*gen_crash_diag=*/false);
      errs() << "warning: -tsan-evconf-spec: checked-field " << K.second
             << " of " << S.Structs[K.first].Name
             << (TsanWholeProgram ? " is not covered in this program: "
                                  : " from the summary is not covered in "
                                    "this unit: ")
             << Why << "\n";
      Dropped.push_back(K);
    }
    if (Dropped.empty())
      break;
    for (const auto &K : Dropped)
      EvConfVerified.erase(K);
  }
  // EVCONF-FIELDS: the foreign set, on the whole program only; a unit takes it
  // from the summary (above), and without it skips no load.
  const bool Fields =
      evconfFieldsOn() && llvm::any_of(S.Structs, [](const auto &St) {
        return !St.OwnerReads.empty();
      });
  if (Fields && TsanWholeProgram) {
    Info.ForeignKnown = evconfForeignSet(M, S, Info.Foreign);
    if (!Info.ForeignKnown)
      Info.Foreign.clear();
    else if (!ClEvConfFieldsReport.empty())
      evconfFieldsReport(M, S, Info.Foreign);
  }
  // The whole-program pass writes its verdicts for externally visible
  // functions (a local name is ambiguous across units), with the spec's digest:
  // a summary made for another spec says nothing about this one.
  if (TsanWholeProgram) {
    sys::fs::create_directories(tsanSummaryDir());
    std::ofstream Out(tsanSummaryDir() + "/" + EvConfSummaryFileName);
    if (Out.is_open()) {
      Out << summaryHeader() << EvConfSpecPrefix << evconfSpecDigest() << "\n";
      for (unsigned I = 0, E = S.Structs.size(); I != E; ++I)
        for (uint64_t O : S.Structs[I].Checked)
          if (const auto It = FieldCounts.find({I, O});
              It != FieldCounts.end() && EvConfVerified.contains({I, O}))
            Out << EvConfFieldPrefix << S.Structs[I].Name << " " << O
                << " stores=" << It->second.first
                << " objects=" << It->second.second << "\n";
      std::vector<std::string> Lines;
      for (const Argument *A : Info.Args)
        if (!A->getParent()->hasLocalLinkage() &&
            !evconfCloneArg(*A->getParent()))
          Lines.push_back((A->getParent()->getName() + " " +
                           Twine(A->getArgNo()) + " " +
                           evconfFileChecksum(*A->getParent()))
                              .str());
      llvm::sort(Lines);
      for (const std::string &L : Lines)
        Out << L << "\n";
      if (Fields) {
        std::vector<std::string> Names;
        for (const auto &E : Info.Foreign)
          Names.push_back(E.getKey().str());
        llvm::sort(Names);
        // The members first and their count last (A58 L4); no line at all
        // without a set, so a unit guards nothing.
        if (Info.ForeignKnown) {
          for (const std::string &N : Names)
            Out << EvConfForeignPrefix << N << "\n";
          Out << EvConfForeignSetPrefix << Names.size() << "\n";
        }
      }
    }
  }
  if (Fields && !Info.ForeignKnown)
    errs() << "warning: -tsan-evconf-fields: no foreign set in "
           << EvConfSummaryFileName << "; no owner-reads load is guarded\n";
  return Info;
}

/// -tsan-evconf-args, in the module pass before any analysis: a clone of each
/// covered-arg function this unit defines (externally visible, so that the
/// other units' calls can reach it), then every call that passes a
/// covered pointer as such a function's argument, here or in another unit,
/// made to call the clone.
///
/// A direct call of a function cloned here calls the clone. Any other call
/// tests at run time: an indirect call whether its callee is the function, and
/// a unit that does not define the function whether the clone was linked in
/// (an extern_weak reference, null without it). The call that was there runs
/// otherwise, so another callee behind the same pointer (memcached's jenkins
/// or XXH3 hash), a unit that defines the function without the flag, and a
/// call whose argument is not covered keep the call they had.
static bool insertEvConfArgs(Module &M) {
  const EvConfSpec &S = evconfSpec();
  if (S.CoveredArgs.empty())
    return false;
  bool Changed = false;
  // The clones first: evconfModuleInfo takes their arguments as covered.
  // Only a definition that is the one the program runs (not interposable,
  // not available_externally, not in a comdat) is cloned.
  for (const EvConfSpec::CoveredArg &CA : S.CoveredArgs) {
    Function *F = M.getFunction(CA.Fn);
    if (!F || F->isDeclaration() || F->isInterposable() ||
        !F->hasExternalLinkage() || F->hasComdat() ||
        !F->hasFnAttribute(Attribute::SanitizeThread) ||
        CA.ArgNo >= F->arg_size() ||
        !F->getArg(CA.ArgNo)->getType()->isPointerTy() ||
        M.getNamedValue(evconfCloneName(CA.Fn, CA.ArgNo)))
      continue;
    ValueToValueMapTy VMap;
    Function *C = CloneFunction(F, VMap);
    C->setName(evconfCloneName(CA.Fn, CA.ArgNo));
    C->addFnAttr(EvConfCloneAttr, utostr(CA.ArgNo));
    NumEvConfArgClones++;
    Changed = true;
  }
  const EvConfModuleInfo &MI = evconfModuleInfo(M, S);
  SmallVector<CallInst *, 16> Calls;
  for (Function &G : M) {
    if (G.isDeclaration() || evconfCloneArg(G) ||
        !G.hasFnAttribute(Attribute::SanitizeThread))
      continue;
    for (Instruction &I : instructions(G))
      if (auto *CI = dyn_cast<CallInst>(&I); CI && !CI->isInlineAsm() &&
                                             !CI->isMustTailCall() &&
                                             !CI->hasOperandBundles())
        Calls.push_back(CI);
  }
  for (CallInst *CI : Calls) {
    for (const EvConfSpec::CoveredArg &CA : S.CoveredArgs) {
      const Function *Direct = CI->getCalledFunction();
      if ((Direct && Direct->getName() != CA.Fn) ||
          CA.ArgNo >= CI->arg_size() ||
          !CI->getArgOperand(CA.ArgNo)->getType()->isPointerTy())
        continue;
      Function *F = M.getFunction(CA.Fn);
      if ((F && F->getFunctionType() != CI->getFunctionType()) ||
          (!F && M.getNamedValue(CA.Fn)))
        continue;
      SmallPtrSet<const Value *, 16> Visited;
      if (!evconfCovered(CI->getArgOperand(CA.ArgNo), S, MI.Args, Visited))
        continue;
      const std::string CName = evconfCloneName(CA.Fn, CA.ArgNo);
      Function *C = M.getFunction(CName);
      const bool Here = C && !C->isDeclaration();
      // Defined here but not cloned: no unit defines the clone.
      if (F && !F->isDeclaration() && !Here)
        continue;
      if (Direct && Here) {
        CI->setCalledFunction(C);
        NumEvConfArgCalls++;
        Changed = true;
        break;
      }
      if (!F)
        F = Function::Create(CI->getFunctionType(),
                             GlobalValue::ExternalLinkage, CA.Fn, M);
      if (!C) {
        if (M.getNamedValue(CName))
          continue;
        C = Function::Create(F->getFunctionType(),
                             GlobalValue::ExternalWeakLinkage, CName, M);
      }
      if (C->getFunctionType() != CI->getFunctionType())
        continue;
      IRBuilder<> B(CI);
      Value *Cond = nullptr;
      if (!Direct)
        Cond = B.CreateICmpEQ(CI->getCalledOperand(), F, "tsan.evconf.is");
      if (!Here) {
        // An instruction, not a folded constant expression: the test is
        // named, and stays visible to the -O2 test that pins it (A50 L2).
        Value *Linked = B.Insert(
            new ICmpInst(ICmpInst::ICMP_NE, C,
                         ConstantPointerNull::get(
                             PointerType::getUnqual(M.getContext()))),
            "tsan.evconf.linked");
        Cond = Cond ? B.CreateAnd(Cond, Linked) : Linked;
      }
      Instruction *ThenT = nullptr;
      Instruction *ElseT = nullptr;
      SplitBlockAndInsertIfThenElse(Cond, CI, &ThenT, &ElseT);
      BasicBlock *Tail = ThenT->getSuccessor(0);
      auto *ToClone = cast<CallInst>(CI->clone());
      ToClone->setCalledFunction(C);
      ToClone->insertBefore(ThenT);
      CI->moveBefore(ElseT);
      if (!CI->getType()->isVoidTy()) {
        PHINode *PN = PHINode::Create(CI->getType(), 2, "tsan.evconf.ret");
        PN->insertBefore(Tail->begin());
        CI->replaceAllUsesWith(PN);
        PN->addIncoming(ToClone, ThenT->getParent());
        PN->addIncoming(CI, ElseT->getParent());
      }
      NumEvConfArgCalls++;
      Changed = true;
      break;
    }
  }
  return Changed;
}

/// A50 L1, A54 L1/L2: a covered-arg clone, and any covered access through a
/// parameter the summary names, trusts the summary's word that every call
/// passes a covered pointer there, which holds for the calls the
/// whole-program module had. Whenever this unit reads a summary with such
/// claims it checks its own uses of the claimed functions: a direct call that
/// passes an uncovered pointer at a claimed parameter, or any use of a claimed
/// function other than as a callee (its address taken, so calls this unit
/// cannot see), references an undefined symbol from a used array, so the link
/// fails; under -tsan-summary-mismatch-fatal the compile fails at once.
static bool checkEvConfSummaryCalls(Module &M) {
  const EvConfSpec &S = evconfSpec();
  const EvConfModuleInfo &MI = evconfModuleInfo(M, S);
  if (MI.Claims.empty())
    return false;
  // Each claimed function's parameters, from the "<function> <n>" claims.
  StringMap<SmallVector<unsigned, 2>> Claimed;
  for (const auto &E : MI.Claims) {
    auto [Fn, NoStr] = E.getKey().rsplit(' ');
    unsigned No;
    if (!NoStr.getAsInteger(10, No))
      Claimed[Fn].push_back(No);
  }
  SmallVector<Constant *, 4> Mismatches;
  std::string First;
  auto mismatch = [&](const Twine &Sym, const Twine &Msg) {
    const std::string Name = Sym.str();
    errs() << "warning: " << EvConfSummaryFileName << ": " << Msg
           << "; the link fails on " << Name << "\n";
    if (First.empty())
      First = Msg.str();
    GlobalVariable *GV = M.getGlobalVariable(Name);
    if (!GV)
      GV = new GlobalVariable(M, Type::getInt8Ty(M.getContext()),
                              /*isConstant=*/true, GlobalValue::ExternalLinkage,
                              nullptr, Name);
    Mismatches.push_back(GV);
  };
  // Every use of a claimed function, whatever this unit declares its type to
  // be (A54b N1): a call, direct by its callee operand even through an
  // unprototyped, variadic or conflicting declaration, is checked by operand
  // position, a claimed parameter it does not pass counting as uncovered; any
  // other use takes the function's address.
  for (Function &F : M) {
    const auto It = Claimed.find(F.getName());
    if (It == Claimed.end())
      continue;
    bool AddrTaken = false;
    for (const Use &U : F.uses()) {
      const auto *CB = dyn_cast<CallBase>(U.getUser());
      if (!CB || !CB->isCallee(&U)) {
        AddrTaken = true;
        continue;
      }
      for (unsigned N : It->second) {
        if (N < CB->arg_size()) {
          SmallPtrSet<const Value *, 16> Visited;
          if (evconfCovered(CB->getArgOperand(N), S, MI.Args, Visited))
            continue;
        }
        mismatch("__tsan_evconf_summary_mismatch." + F.getName() + "." +
                     Twine(N),
                 "it says every call of " + F.getName() +
                     " passes a covered argument " + Twine(N) +
                     ", but a call in " + CB->getFunction()->getName() +
                     " does not");
      }
    }
    if (AddrTaken)
      mismatch("__tsan_evconf_summary_mismatch." + F.getName() + ".addr",
               "it names parameters of " + F.getName() +
                   ", whose address this unit takes");
  }
  if (Mismatches.empty())
    return false;
  if (tsanSummaryMismatchFatal())
    report_fatal_error(Twine(EvConfSummaryFileName) + ": " + First,
                       /*gen_crash_diag=*/false);
  auto *ArrTy =
      ArrayType::get(PointerType::getUnqual(M.getContext()), Mismatches.size());
  appendToUsed(M, {new GlobalVariable(M, ArrTy, /*isConstant=*/true,
                                      GlobalValue::PrivateLinkage,
                                      ConstantArray::get(ArrTy, Mismatches),
                                      "__tsan_evconf_summary_checks")});
  return true;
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

/// The byte offset and size of member Member in the C struct Struct, by the
/// module's debug info (DIF, filled from it; definitions, not forward
/// declarations). Every definition of that name must agree, so a second struct
/// of the name in the program is no answer (A57b L2).
static std::optional<std::pair<uint64_t, uint64_t>>
phaseDIMemberRange(const DebugInfoFinder &DIF, StringRef Struct, StringRef Member) {
  std::optional<std::pair<uint64_t, uint64_t>> R;
  for (const DIType *T : DIF.types()) {
    const auto *CT = dyn_cast<DICompositeType>(T);
    if (!CT || CT->getName() != Struct || CT->isForwardDecl() ||
        CT->getTag() != dwarf::DW_TAG_structure_type)
      continue;
    std::optional<std::pair<uint64_t, uint64_t>> Here;
    for (const DINode *E : CT->getElements())
      if (const auto *DT = dyn_cast<DIDerivedType>(E);
          DT && DT->getTag() == dwarf::DW_TAG_member && DT->getName() == Member)
        Here = std::make_pair(DT->getOffsetInBits() / 8, DT->getSizeInBits() / 8);
    if (!Here || (R && *R != *Here))
      return std::nullopt;
    R = Here;
  }
  return R;
}
static std::optional<uint64_t> phaseDIMemberOffset(const DebugInfoFinder &DIF,
                                                   StringRef Struct,
                                                   StringRef Member) {
  if (auto R = phaseDIMemberRange(DIF, Struct, Member))
    return R->first;
  return std::nullopt;
}

/// Whether parameter No of F is used only to be freed: compared, or passed to
/// libc's free or malloc_usable_size (which read no byte of the block: the
/// free premise next to no-use-after-free), or to a defined function whose
/// parameter obeys the same (dictVanillaFree, zfree).
static bool phaseFreesOnly(const Function &F, unsigned No, unsigned Depth = 0) {
  if (Depth > 4 || F.isDeclaration() || F.isInterposable() || No >= F.arg_size())
    return false;
  SmallVector<const Value *, 8> Work{F.getArg(No)};
  SmallPtrSet<const Value *, 16> Seen;
  while (!Work.empty()) {
    const Value *V = Work.pop_back_val();
    if (!Seen.insert(V).second)
      continue;
    for (const Use &U : V->uses()) {
      const User *Usr = U.getUser();
      // Against null only: another comparison yields bits of the address
      // (A57 L1).
      if (const auto *C = dyn_cast<ICmpInst>(Usr)) {
        if (!isa<ConstantPointerNull>(C->getOperand(1 - U.getOperandNo())))
          return false;
        continue;
      }
      if (isa<BitCastInst>(Usr) || isa<PHINode>(Usr) || isa<SelectInst>(Usr)) {
        Work.push_back(Usr);
        continue;
      }
      const auto *CB = dyn_cast<CallBase>(Usr);
      if (CB && (isa<DbgInfoIntrinsic>(CB) || CB->isLifetimeStartOrEnd()))
        continue;
      const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
      if (!Callee || !CB->isArgOperand(&U))
        return false;
      if (Callee->isDeclaration() && (Callee->getName() == "free" ||
                                      Callee->getName() == "malloc_usable_size"))
        continue;
      if (Callee->isVarArg() || CB->getFunctionType() != Callee->getFunctionType() ||
          !phaseFreesOnly(*Callee, CB->getArgOperandNo(&U), Depth + 1))
        return false;
    }
  }
  return true;
}

/// P-DICT checked (p-dict-check-design.md): the container unit U (dict.c, the
/// one beside the config table's source) on the linked program. Kinds come from
/// DWARF: D (dict *), E (dictEntry *), I (dictIterator *), Y (dictType *), T (a
/// table: dictEntry **), V and K (the values and keys U is handed: void *
/// parameters, the entry's v and key members), F (memory U allocates), C (a
/// callback loaded from a Y; its member names it) and P (a callback that is a
/// parameter). Every function of U the proof's walk calls, and every function of
/// U they call, must keep:
///  C1 a V is never dereferenced, nor given to anything but the type's valDup or
///     valDestructor (argument 1, the dict at 0) or to U's own functions;
///  C2 a stored D, E, I, T, V, K or F goes only into D, E, I, T or F memory, a
///     local, or an out-parameter (a caller's slot, recorded);
///  C3 a D, E, I, T, K or F goes only to U's own functions, the type's callbacks
///     (the dict at argument 0, a key where the member takes one), a function
///     that only frees, or a callback parameter (the dict alone, recorded);
///  C4 a Y is stored only into a D that U allocates (the creating function, or
///     a static one every call of which passes such a D), and is used only to
///     load callbacks from or to compare.
/// Each such function also gets its role (C5) from what it returns, adds and
/// hands out, for the proof's dispatch: "create", "find" and "next" (an entry),
/// "fetch" (a value), "iter", "add" (stores argument 2 as a value), "empty"
/// (hands the dict to a callback parameter), "inert"; anything else has none,
/// which the proof refuses. Why: the first failure, with the instruction.
struct PhaseContainer {
  std::map<const Function *, std::string> Roles;
};
static bool phaseCheckContainer(Module &M, const DebugInfoFinder &DIF,
                                const std::string &UnitDir,
                                const SmallVectorImpl<const Function *> &Roots,
                                PhaseContainer &Out, std::string &Why) {
  // S: the address of a slot that holds an entry (a table slot, an
  // iterator's entry members, an entry's next).
  enum Kind { None, Dk, Ek, Ik, Yk, Tk, Vk, Kk, Fk, Ck, Pk, Ok, Sk };
  auto Name = [](Kind K) {
    static const char *N[] = {"none", "a dict",  "an entry", "an iterator",
                              "a dict type", "a table", "a value", "a key",
                              "U's memory", "a type callback",
                              "a callback parameter", "an opaque pointer",
                              "an entry slot"};
    return std::string(N[K]);
  };
  auto InU = [&](const Function *F) {
    const DIFile *U = F && !F->isDeclaration() ? phaseUnitOf(*F) : nullptr;
    return U && phaseUnitName(U) == "dict.c" && phaseUnitDir(U) == UnitDir;
  };
  auto Off = [&](StringRef S, StringRef Mb) {
    auto O = phaseDIMemberOffset(DIF, S, Mb);
    return O ? int64_t(*O) : int64_t(-1);
  };
  const int64_t DType = Off("dict", "type"), DTab = Off("dict", "ht_table");
  const int64_t EKey = Off("dictEntry", "key"), EVal = Off("dictEntry", "v"),
                ENext = Off("dictEntry", "next");
  const int64_t ID = Off("dictIterator", "d"),
                IEntry = Off("dictIterator", "entry"),
                INext = Off("dictIterator", "nextEntry");
  std::map<int64_t, std::string> YMembers;
  for (StringRef Mb : {"hashFunction", "keyDup", "valDup", "keyCompare",
                       "keyDestructor", "valDestructor", "expandAllowed",
                       "dictEntryMetadataBytes"})
    if (int64_t O = Off("dictType", Mb); O >= 0)
      YMembers[O] = Mb.str();
  if (DType < 0 || DTab < 0 || EKey < 0 || EVal < 0 || ENext < 0) {
    Why = "the debug info has no single layout of dict and dictEntry";
    return false;
  }
  // A DWARF type's kind: a pointer to dict, dictEntry, dictIterator or
  // dictType; a pointer to a dictEntry pointer; void *; a function pointer.
  std::function<Kind(const DIType *)> KindOf = [&](const DIType *T) -> Kind {
    auto Strip = [](const DIType *T) {
      while (const auto *DT = dyn_cast_or_null<DIDerivedType>(T)) {
        auto Tag = DT->getTag();
        if (Tag != dwarf::DW_TAG_typedef && Tag != dwarf::DW_TAG_const_type &&
            Tag != dwarf::DW_TAG_volatile_type &&
            Tag != dwarf::DW_TAG_restrict_type)
          break;
        T = DT->getBaseType();
      }
      return T;
    };
    T = Strip(T);
    const auto *P = dyn_cast_or_null<DIDerivedType>(T);
    if (!P || P->getTag() != dwarf::DW_TAG_pointer_type)
      return None;
    const DIType *B = Strip(P->getBaseType());
    if (!B)
      return Ok; // void *
    if (isa<DISubroutineType>(B))
      return Pk;
    if (const auto *CT = dyn_cast<DICompositeType>(B)) {
      StringRef N = CT->getName();
      if (N == "dict")
        return Dk;
      if (N == "dictEntry")
        return Ek;
      if (N == "dictIterator")
        return Ik;
      if (N == "dictType")
        return Yk;
      return None;
    }
    if (const auto *PP = dyn_cast<DIDerivedType>(B);
        PP && PP->getTag() == dwarf::DW_TAG_pointer_type)
      if (const auto *CT = dyn_cast_or_null<DICompositeType>(Strip(PP->getBaseType()));
          CT && CT->getName() == "dictEntry")
        return Tk;
    return None;
  };
  auto ParamKind = [&](const Function &F, unsigned No) -> Kind {
    const DISubprogram *SP = F.getSubprogram();
    if (!SP || !SP->getType())
      return None;
    auto Ts = SP->getType()->getTypeArray();
    return No + 1 < Ts.size() ? KindOf(Ts[No + 1]) : None;
  };
  auto RetKind = [&](const Function &F) -> Kind {
    const DISubprogram *SP = F.getSubprogram();
    if (!SP || !SP->getType() || SP->getType()->getTypeArray().size() == 0)
      return None;
    return KindOf(SP->getType()->getTypeArray()[0]);
  };
  // The functions to check: the roots and U's functions they call.
  std::vector<const Function *> Fns;
  DenseSet<const Function *> InFns;
  for (const Function *R : Roots)
    if (InU(R) && InFns.insert(R).second)
      Fns.push_back(R);
  for (size_t I = 0; I < Fns.size(); ++I)
    for (const Instruction &In : instructions(*Fns[I]))
      if (const auto *CB = dyn_cast<CallBase>(&In))
        if (const Function *C = CB->getCalledFunction();
            C && InU(C) && InFns.insert(C).second)
          Fns.push_back(C);
  auto IsAlloc = [](const Function *C) {
    if (!C)
      return false;
    StringRef N = C->getName();
    return N == "malloc" || N == "calloc" || N == "zmalloc" ||
           N == "zcalloc" || N == "ztrymalloc" || N == "ztrycalloc";
  };
  // A function's void * parameters that become values: stored into a value
  // slot or container memory, or given to U at such a position (fixpoint).
  DenseMap<const Function *, std::set<unsigned>> ValueParams;
  // The kind of a value in F (V: an opaque pointer from a value parameter).
  std::function<Kind(const Value *, unsigned)> KindIn;
  auto Fail = [&](const Instruction &I, const Twine &What) {
    std::string Txt;
    raw_string_ostream OS(Txt);
    I.print(OS);
    Why = "dict.c, " + I.getFunction()->getName().str() + ": " + What.str() +
          " (" + StringRef(Txt).trim().substr(0, 100).str() + ")";
    return false;
  };
  // The base kind and constant offset of a pointer.
  // A variable index (a table slot, or an array member such as ht_table[i])
  // sets Var and is stepped over: O is then the constant offset of the
  // array's start.
  auto BaseOf = [&](const Value *P, int64_t &O, bool &Var) -> const Value * {
    O = 0;
    Var = false;
    const Value *B = P;
    for (unsigned I = 0; I < 8; ++I) {
      APInt A(64, 0);
      B = B->stripAndAccumulateConstantOffsets(M.getDataLayout(), A, true);
      O += A.getSExtValue();
      const auto *GEP = dyn_cast<GEPOperator>(B);
      if (!GEP)
        break;
      Var = true;
      B = GEP->getPointerOperand();
    }
    return B->stripPointerCasts();
  };
  // Fresh memory joined with a struct kind is that kind (it is one).
  auto Join = [&](Kind A, Kind B) -> Kind {
    if (A == None || A == B)
      return B;
    if (B == None)
      return A;
    if (A == Fk && (B == Dk || B == Ek || B == Ik))
      return B;
    if (B == Fk && (A == Dk || A == Ek || A == Ik))
      return A;
    if ((A == Sk && B == Tk) || (A == Tk && B == Sk))
      return Sk;
    return Ok;
  };
  DenseMap<const Value *, Kind> Memo;
  KindIn = [&](const Value *V, unsigned Depth) -> Kind {
    V = V->stripPointerCasts();
    if (isa<ConstantPointerNull>(V) || isa<UndefValue>(V) || Depth > 24)
      return None;
    if (auto It = Memo.find(V); It != Memo.end())
      return It->second;
    Memo[V] = None; // a cycle: judged by its other inputs
    Kind K = None;
    if (const auto *A = dyn_cast<Argument>(V)) {
      K = ParamKind(*A->getParent(), A->getArgNo());
      if (K == Ok && ValueParams.lookup(A->getParent()).count(A->getArgNo()))
        K = Vk;
    } else if (const auto *LI = dyn_cast<LoadInst>(V)) {
      int64_t O;
      bool Var;
      const Value *B = BaseOf(LI->getPointerOperand(), O, Var);
      Kind BK = KindIn(B, Depth + 1);
      if (BK == Dk && O == DType)
        K = Yk;
      else if (BK == Dk && (O == DTab || O == DTab + 8))
        K = Tk;
      else if (BK == Tk || BK == Sk)
        K = Ek;
      else if (BK == Ek && O == ENext)
        K = Ek;
      else if (BK == Ek && O == EKey)
        K = Kk;
      else if (BK == Ek && O == EVal && LI->getType()->isPointerTy())
        K = Vk;
      else if (BK == Ik && O == ID)
        K = Dk;
      else if (BK == Ik && (O == IEntry || O == INext))
        K = Ek;
      else if (BK == Yk && YMembers.count(O))
        K = Ck;
      else if (BK == Vk)
        K = Ok; // judged by C1 at the load
      else if (LI->getType()->isPointerTy() && BK != None && BK != Fk)
        K = Ok;
    } else if (const auto *CB = dyn_cast<CallBase>(V)) {
      const Function *C = CB->getCalledFunction();
      if (IsAlloc(C))
        K = Fk;
      else if (C && InU(C))
        K = RetKind(*C) == Ok ? Ok : RetKind(*C);
    } else if (const auto *Phi = dyn_cast<PHINode>(V)) {
      for (const Value *In : Phi->incoming_values())
        K = Join(K, KindIn(In, Depth + 1));
    } else if (const auto *Sel = dyn_cast<SelectInst>(V)) {
      K = Join(KindIn(Sel->getTrueValue(), Depth + 1),
               KindIn(Sel->getFalseValue(), Depth + 1));
    } else if (const auto *GEP = dyn_cast<GEPOperator>(V)) {
      // A member's address: its object's kind (the offset is the access's),
      // or a slot that holds an entry.
      int64_t O;
      bool Var;
      const Value *B = BaseOf(GEP, O, Var);
      Kind BK = KindIn(B, Depth + 1);
      if ((BK == Ik && (O == IEntry || O == INext)) || (BK == Ek && O == ENext))
        K = Sk;
      else
        K = BK;
    } else if (const auto *AI = dyn_cast<AllocaInst>(V)) {
      // A local given to U where an entry slot is taken (dictAddRaw's
      // existing): a slot holding an entry, as a table's.
      for (const Use &U : AI->uses())
        if (const auto *CB = dyn_cast<CallBase>(U.getUser()))
          if (const Function *C = CB->getCalledFunction();
              C && InU(C) && CB->isArgOperand(&U) &&
              ParamKind(*C, CB->getArgOperandNo(&U)) == Tk)
            K = Tk;
    }
    Memo[V] = K;
    return K;
  };
  // Every pointer U is handed or holds: values and keys alike (an opaque
  // pointer is a value or a key whose role is not known).
  auto Tracked = [](Kind K) {
    return K == Dk || K == Ek || K == Ik || K == Tk || K == Vk || K == Kk ||
           K == Fk || K == Yk || K == Ok || K == Sk;
  };
  auto Opaque = [](Kind K) { return K == Vk || K == Kk || K == Ok; };
  // Value parameters: a fixpoint over stores into value slots and container
  // memory, and over calls within U.
  for (bool Grew = true; Grew;) {
    Grew = false;
    Memo.clear();
    for (const Function *F : Fns)
      for (const Instruction &I : instructions(*F)) {
        auto Mark = [&](const Value *X) {
          if (const auto *A = dyn_cast<Argument>(X->stripPointerCasts());
              A && ParamKind(*A->getParent(), A->getArgNo()) == Ok)
            Grew |= ValueParams[A->getParent()].insert(A->getArgNo()).second;
        };
        if (const auto *SI = dyn_cast<StoreInst>(&I)) {
          int64_t O;
          bool Var;
          const Value *B = BaseOf(SI->getPointerOperand(), O, Var);
          Kind BK = KindIn(B, 0);
          if ((BK == Ek || BK == Fk) && O == EVal)
            Mark(SI->getValueOperand());
        } else if (const auto *CB = dyn_cast<CallBase>(&I)) {
          const Function *C = CB->getCalledFunction();
          if (C && InU(C))
            for (unsigned A : ValueParams.lookup(C))
              if (A < CB->arg_size())
                Mark(CB->getArgOperand(A));
          // The type's valDup and valDestructor take a value at argument 1.
          if (!C && KindIn(CB->getCalledOperand(), 0) == Ck && CB->arg_size() > 1) {
            int64_t O;
            bool Var;
            const auto *L = dyn_cast<LoadInst>(CB->getCalledOperand()->stripPointerCasts());
            if (L) {
              BaseOf(L->getPointerOperand(), O, Var);
              if (YMembers.count(O) && (YMembers[O] == "valDup" ||
                                        YMembers[O] == "valDestructor"))
                Mark(CB->getArgOperand(1));
            }
          }
        }
      }
  }
  Memo.clear();
  // The checks.
  DenseMap<const Function *, std::set<unsigned>> OutParams, DictToParamCb;
  for (const Function *F : Fns)
    for (const Instruction &I : instructions(*F)) {
      if (const auto *LI = dyn_cast<LoadInst>(&I)) {
        int64_t O;
        bool Var;
        if (Kind BK = KindIn(BaseOf(LI->getPointerOperand(), O, Var), 0);
            Opaque(BK))
          return Fail(I, Name(BK) + " is dereferenced (C1)");
        continue;
      }
      if (const auto *SI = dyn_cast<StoreInst>(&I)) {
        int64_t O;
        bool Var;
        const Value *B = BaseOf(SI->getPointerOperand(), O, Var);
        Kind BK = KindIn(B, 0);
        if (Opaque(BK))
          return Fail(I, Name(BK) + " is dereferenced (C1)");
        Kind VK = KindIn(SI->getValueOperand(), 0);
        if (VK == Yk && !(BK == Fk || (BK == Dk && isa<Argument>(B))))
          return Fail(I, "a dict type is stored other than into a new dict (C4)");
        // The type member of an existing dict is written only where it is
        // set up (below), whatever is stored.
        if (BK == Dk && O == DType && VK != Yk)
          return Fail(I, "a dict's type is rewritten (C4)");
        if ((VK == Yk && BK == Dk) || (BK == Dk && O == DType)) {
          // A static function every call of which passes U's new memory.
          const auto *A = cast<Argument>(B);
          const Function *PF = A->getParent();
          if (!PF->hasLocalLinkage() || PF->hasAddressTaken())
            return Fail(I, "a dict type is stored into a dict the function did "
                           "not allocate (C4)");
          for (const User *U : PF->users()) {
            const auto *CB = dyn_cast<CallBase>(U);
            if (!CB || !InU(CB->getFunction()) ||
                KindIn(CB->getArgOperand(A->getArgNo()), 0) != Fk)
              return Fail(I, "a dict type is stored into a dict not newly "
                             "allocated by every caller (C4)");
          }
        }
        if (!Tracked(VK))
          continue;
        // A dictEntry ** parameter is a caller's slot (dictAddRaw's
        // existing), not the dict's table: an out-parameter.
        if (const auto *A = dyn_cast<Argument>(B);
            A && (BK == Tk || BK == None || BK == Ok)) {
          OutParams[F].insert(A->getArgNo());
          continue;
        }
        if (BK == Dk || BK == Ek || BK == Ik || BK == Tk || BK == Fk ||
            BK == Sk || isa<AllocaInst>(B))
          continue;
        return Fail(I, Name(VK) + " is stored outside the dict's own memory (C2)");
      }
      if (const auto *MI = dyn_cast<MemIntrinsic>(&I)) {
        int64_t O;
        bool Var;
        if (Opaque(KindIn(BaseOf(MI->getDest(), O, Var), 0)))
          return Fail(I, "an opaque pointer is written through (C1)");
        if (const auto *MT = dyn_cast<MemTransferInst>(MI))
          if (Opaque(KindIn(BaseOf(MT->getSource(), O, Var), 0)))
            return Fail(I, "an opaque pointer is read through (C1)");
        continue;
      }
      const auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || isa<DbgInfoIntrinsic>(CB) || CB->isLifetimeStartOrEnd())
        continue;
      const Function *C = CB->getCalledFunction();
      if (C && InU(C))
        continue; // judged in C
      std::string Member;
      Kind CK = C ? None : KindIn(CB->getCalledOperand(), 0);
      if (CK == Ck)
        if (const auto *L =
                dyn_cast<LoadInst>(CB->getCalledOperand()->stripPointerCasts())) {
          int64_t O;
          bool Var;
          BaseOf(L->getPointerOperand(), O, Var);
          Member = YMembers.count(O) ? YMembers[O] : "";
        }
      for (unsigned A = 0; A < CB->arg_size(); ++A) {
        Kind AK = KindIn(CB->getArgOperand(A), 0);
        if (!Tracked(AK))
          continue;
        if (CK == Ck) {
          const bool KeyMember = Member == "hashFunction" || Member == "keyDup" ||
                                 Member == "keyCompare" ||
                                 Member == "keyDestructor";
          const bool ValMember = Member == "valDup" || Member == "valDestructor";
          bool OK = (A == 0 && AK == Dk && Member != "hashFunction") ||
                    ((AK == Kk || AK == Ok) && KeyMember &&
                     (Member == "hashFunction" ? A == 0 : A >= 1)) ||
                    ((AK == Vk || AK == Ok) && ValMember && A == 1);
          if (!OK)
            return Fail(I, Name(AK) + " is given to the type's " +
                               (Member.empty() ? "callback" : Member) +
                               " at argument " + Twine(A) + " (C3)");
          continue;
        }
        if (CK == Pk) {
          if (AK != Dk)
            return Fail(I, Name(AK) + " is given to a callback parameter (C3)");
          if (const auto *PA = dyn_cast<Argument>(
                  CB->getCalledOperand()->stripPointerCasts()))
            DictToParamCb[F].insert(PA->getArgNo());
          continue;
        }
        if (Opaque(AK))
          return Fail(I, Name(AK) + " is given to " +
                             (C ? C->getName().str() : "an indirect call") +
                             " (C1)");
        if (C && phaseFreesOnly(*C, A))
          continue;
        return Fail(I, Name(AK) + " is given to " +
                           (C ? C->getName().str() : "an indirect call") +
                           " (C3)");
      }
      if (!C && CK != Ck && CK != Pk)
        return Fail(I, "an indirect call that is no type callback (C3)");
    }
  // C5: roles.
  for (const Function *F : Fns) {
    std::vector<Kind> Ps;
    for (unsigned A = 0; A < F->arg_size(); ++A) {
      Kind K = ParamKind(*F, A);
      if (K == Ok && ValueParams.lookup(F).count(A))
        K = Vk;
      Ps.push_back(K);
    }
    Kind R = RetKind(*F);
    // The returned values must be of the declared kind (or null).
    bool Consistent = true, Fresh = false;
    for (const Instruction &I : instructions(*F))
      if (const auto *RI = dyn_cast<ReturnInst>(&I))
        if (const Value *RV = RI->getReturnValue();
            RV && RV->getType()->isPointerTy()) {
          Kind K = KindIn(RV, 0);
          Fresh |= K == Fk;
          if (K != None && K != R &&
              !(K == Fk && (R == Dk || R == Ek || R == Ik)) &&
              !(R == Ok && K == Vk))
            Consistent = false;
          if (R == Ok && K != Vk && K != None)
            Consistent = false;
        }
    std::string Role;
    const bool OutP = OutParams.lookup(F).size() > 0;
    const bool Adds = ValueParams.lookup(F).count(2) && Ps.size() >= 3 &&
                      Ps[0] == Dk;
    if (!Consistent || OutP)
      Role = "";
    else if (R == Dk && Fresh && Ps.size() >= 1 && Ps[0] == Yk)
      Role = "create";
    else if (R == Ek && Ps.size() >= 1 && Ps[0] == Dk && !Adds)
      Role = "find";
    else if (R == Ek && Ps.size() == 1 && Ps[0] == Ik)
      Role = "next";
    else if (R == Ok && Ps.size() >= 1 && Ps[0] == Dk && !Adds)
      Role = "fetch";
    else if (R == Ik && Ps.size() >= 1 && Ps[0] == Dk)
      Role = "iter";
    else if (Adds && (R == None))
      Role = "add";
    else if (R == None && Ps.size() >= 2 && Ps[0] == Dk &&
             DictToParamCb.lookup(F).count(1))
      Role = "empty";
    else if (R == None && Ps.size() >= 1 && (Ps[0] == Dk || Ps[0] == Ik) &&
             ValueParams.lookup(F).empty() && DictToParamCb.lookup(F).empty())
      Role = Ps[0] == Dk ? "inert" : "release-iterator";
    Out.Roles[F] = Role;
  }
  return true;
}

/// CFG-TABLE by a check rather than a premise (cfg-table-proof.md), on the
/// linked program (-tsan-whole-program): whether the bytes of the config table
/// G's entries (D: the member-pointer field's offset, S: the entry size), and
/// of the copies its unit makes of them, are read only by G's own unit, and no
/// member pointer's value reaches another unit, whole or in pieces. Why: the
/// first route found against it.
///
/// A capability is a value that may point into an entry or a copy, with its
/// offset in the entry when known. It starts at the table. It may be loaded
/// from at a constant offset (a load overlapping the member pointer only as the
/// whole field, whose value then stays an address in the unit), stored
/// through, compared with null or another capability, derived from (GEP,
/// cast, phi, select), copied whole into a fresh allocation (the copy is a
/// capability), passed to a function of the unit or to an interface function
/// its entries hold (all of the unit), added to a dict as the value, and
/// freed. Every such use is in the unit. Every capability is also defined by
/// the table, the unit's own memory, another capability, a dict's value, an
/// array of entries, or a parameter or call result whose every source is one,
/// so its bytes are the table's or were written through capabilities.
/// A dict a capability is added to is a capability dict: created in the unit
/// with a type that neither duplicates nor reads values (valDup null,
/// valDestructor null or a function that only frees) and whose callbacks make
/// no use of the dict, held in the unit's own global (null until the unit
/// stores it) or a local, and passed only to the dict functions that store,
/// find, iterate, delete and free; no other dict has its type, and the unit
/// reads only its integer counters. A value read back from it (an entry's
/// value slot, dictFetchValue) is a capability again. dict.c itself is trusted
/// not to dereference a value or keep the dict, its entries or values but in
/// its own tables: the premise P-DICT. The container check
/// (phaseCheckContainer) runs as well, and a dict function counts only if its
/// name is on the list below and the check gives it that name's role; the
/// check alone does not discharge P-DICT (audit A63: six routes it accepts).
static bool phaseProveConfigTable(Module &M, GlobalVariable &G, uint64_t D,
                                  uint64_t S, std::string &Why) {
  const DataLayout &DL = M.getDataLayout();
  const DIFile *TU = phaseUnitOf(G);
  if (!TU || G.isDeclaration() || !S) {
    Why = "has no definition with debug info naming its unit";
    return false;
  }
  if (phaseUnitSum(TU).empty()) {
    Why = "has no source checksum to bind the record to";
    return false;
  }
  if (G.hasSection() || isNamedOutsideProgram(G)) {
    Why = "is named outside the program's IR";
    return false;
  }
  uint64_t Stride, Count;
  if (!phaseTableLayout(G, Stride, Count, Why) || Stride != S) {
    Why = Why.empty() ? "has entries of another size than the spec's field"
                      : Why;
    return false;
  }
  DebugInfoFinder DIF;
  DIF.processModule(M);
  const auto ValRange = phaseDIMemberRange(DIF, "dictEntry", "v");
  const std::optional<uint64_t> ValSlot =
      ValRange ? std::optional<uint64_t>(ValRange->first) : std::nullopt;
  const std::optional<uint64_t> ValDup =
      phaseDIMemberOffset(DIF, "dictType", "valDup");
  const std::optional<uint64_t> ValDtor =
      phaseDIMemberOffset(DIF, "dictType", "valDestructor");
  // The dict type's callbacks that dict.c hands the dict itself (A57 M2).
  SmallVector<std::optional<uint64_t>, 6> DictArgCallbacks;
  for (StringRef F : {"keyDup", "valDup", "keyCompare", "keyDestructor",
                      "valDestructor", "dictEntryMetadataBytes"})
    DictArgCallbacks.push_back(phaseDIMemberOffset(DIF, "dictType", F));
  // A dict's integer members, the only bytes of it read in the unit: a pointer
  // member read as an integer walks its tables by hand (A57 M3).
  SmallVector<std::pair<uint64_t, uint64_t>, 4> DictInts;
  for (StringRef F : {"ht_used", "rehashidx", "pauserehash", "ht_size_exp"})
    if (auto R = phaseDIMemberRange(DIF, "dict", F))
      DictInts.push_back(*R);
  if (!ValRange || !ValDup || !ValDtor || DictInts.size() != 4 ||
      any_of(DictArgCallbacks,
             [](const std::optional<uint64_t> &O) { return !O; })) {
    Why = "the debug info has no single layout of dict, dictEntry and dictType";
    return false;
  }
  // A function at an offset in its entry that is not a multiple of the
  // pointer size would escape the interface-field scan below (A57b N2): the
  // constant C of Size bytes, its byte 0 at Base in an entry.
  Type *FnPtrTy = PointerType::getUnqual(M.getContext());
  const uint64_t PS = DL.getPointerSize();
  auto MisalignedFn = [&](Constant *C, uint64_t Size, uint64_t Base) {
    for (uint64_t O = 0; O + PS <= Size; ++O)
      if ((Base + O) % S % PS)
        if (Constant *F = ConstantFoldLoadFromConst(C, FnPtrTy, APInt(64, O), DL);
            F && isa<Function>(F->stripPointerCasts()))
          return true;
    return false;
  };
  if (MisalignedFn(G.getInitializer(), Count * S, 0)) {
    Why = "holds a function at an offset that is not a multiple of the "
          "pointer size";
    return false;
  }
  auto Fail = [&](const Instruction *I, const Twine &What) {
    Why = (What + " in " + I->getFunction()->getName() + " (" +
           phaseUnitName(phaseUnitOf(*I->getFunction())) + ")")
              .str();
    return false;
  };
  auto InUnit = [&](const Instruction *I) {
    return phaseUnitOf(*I->getFunction()) == TU;
  };
  auto Mod = [&](int64_t X) { return ((X % int64_t(S)) + int64_t(S)) % int64_t(S); };

  DenseMap<const Value *, std::optional<int64_t>> Cap;
  SmallVector<const Value *, 32> Work;
  auto AddCap = [&](const Value *V, std::optional<int64_t> Off) {
    if (isa<ConstantPointerNull>(V) || isa<UndefValue>(V))
      return; // no bytes
    auto [It, New] = Cap.try_emplace(V, Off);
    if (!New) {
      if (!It->second || It->second == Off)
        return;
      It->second = std::nullopt; // reached at two offsets
    }
    Work.push_back(V);
  };
  // A holder: memory of the unit's own (a local, or a fresh allocation made
  // in the unit) that an entry's address is stored into, read back as an
  // entry (configSetCommand's set_configs), with the stored entries' offset.
  DenseMap<const Value *, std::optional<int64_t>> Holder;
  SmallVector<const Value *, 8> HWork;
  auto AddHolder = [&](const Value *V, std::optional<int64_t> Off) {
    auto [It, New] = Holder.try_emplace(V, Off);
    if (!New) {
      if (!It->second || It->second == Off)
        return;
      It->second = std::nullopt;
    }
    HWork.push_back(V);
  };
  auto FreshAlloc = [](const Function *F) {
    return F && (F->getName() == "zmalloc" || F->getName() == "zcalloc" ||
                 F->getName() == "malloc" || F->getName() == "calloc");
  };
  SmallPtrSet<const Value *, 16> Dicts, Iters, Entries;
  SmallPtrSet<const GlobalVariable *, 4> DictHomes;
  SmallVector<std::pair<const Value *, const Value *>, 16> Stores; // (address, value)
  SmallVector<std::pair<const CallBase *, unsigned>, 8> Indirect;  // (call, argument)
  SmallPtrSet<const Argument *, 16> MemberParams;
  // For the checks once every capability is known: loads from capabilities
  // at a known offset, comparisons (the compared value's operand number),
  // values read back from capability dicts, and stores into holders.
  SmallVector<std::pair<const LoadInst *, int64_t>, 32> CapLoads;
  SmallVector<std::pair<const ICmpInst *, unsigned>, 16> CapCmps, HolderCmps,
      DictCmps;
  SmallPtrSet<const Value *, 16> FromDict;
  SmallVector<const StoreInst *, 8> HolderStores;
  SmallVector<const MemTransferInst *, 8> CopySrcs; // whole copies of entries
  SmallVector<const Instruction *, 16> CapStores;    // stores and memsets into entries

  // A member pointer's value: an address in the unit, as phaseMemberPtrUses,
  // but never followed out of the unit.
  std::function<std::optional<std::string>(const Value *)> MemberStays =
      [&](const Value *V0) -> std::optional<std::string> {
    SmallVector<const Value *, 8> W{V0};
    SmallPtrSet<const Value *, 16> Seen;
    while (!W.empty()) {
      const Value *V = W.pop_back_val();
      if (!Seen.insert(V).second)
        continue;
      for (const Use &U : V->uses()) {
        const auto *I = dyn_cast<Instruction>(U.getUser());
        if (!I)
          return std::string("is used by a constant");
        if (!InUnit(I))
          return "reaches " + I->getFunction()->getName().str();
        if (isa<LoadInst>(I))
          continue;
        // Against null only: another comparison yields bits of the address
        // (A57 L1).
        if (isa<ICmpInst>(I)) {
          if (!isa<ConstantPointerNull>(I->getOperand(1 - U.getOperandNo())))
            return std::string("is compared with something other than null");
          continue;
        }
        if (const auto *SI = dyn_cast<StoreInst>(I)) {
          if (U.getOperandNo() == SI->getPointerOperandIndex())
            continue;
          return std::string("is stored to memory");
        }
        if (isa<GetElementPtrInst>(I) || isa<BitCastInst>(I) ||
            isa<PHINode>(I) || isa<SelectInst>(I)) {
          W.push_back(I);
          continue;
        }
        if (const auto *CB = dyn_cast<CallBase>(I)) {
          if (isa<DbgInfoIntrinsic>(CB) || CB->isLifetimeStartOrEnd())
            continue;
          const Function *Callee = CB->getCalledFunction();
          if (Callee && !Callee->isDeclaration() && CB->isArgOperand(&U) &&
              phaseUnitOf(*Callee) == TU && !Callee->isInterposable() &&
              Callee->hasExactDefinition() && !Callee->isVarArg() &&
              CB->getFunctionType() == Callee->getFunctionType()) {
            const Argument *A = Callee->getArg(CB->getArgOperandNo(&U));
            if (MemberParams.insert(A).second)
              if (auto Bad = MemberStays(A))
                return Bad;
            continue;
          }
          return "is passed to " + (Callee ? Callee->getName().str()
                                           : std::string("a call through a pointer"));
        }
        return "escapes through " + std::string(I->getOpcodeName());
      }
    }
    return std::nullopt;
  };

  // dict.c: the one beside the table's source, not another file of that name
  // (A57 L2).
  const std::string TUDir = phaseUnitDir(TU);
  // dict.c's functions that G's unit calls are checked as a container unit
  // (P-DICT as a check); the proof dispatches on their roles, named as the
  // functions that play them in Redis.
  PhaseContainer Container;
  {
    SmallVector<const Function *, 16> Roots;
    for (const Function &F : M)
      if (!F.isDeclaration() && phaseUnitOf(F) == TU)
        for (const Instruction &I : instructions(F))
          if (const auto *CB = dyn_cast<CallBase>(&I))
            if (const Function *C = CB->getCalledFunction();
                C && !C->isDeclaration() && !is_contained(Roots, C))
              Roots.push_back(C);
    std::string CWhy;
    const bool CheckOK = phaseCheckContainer(M, DIF, TUDir, Roots, Container, CWhy);
    if (ClPhaseContainerReport) {
      for (auto &[F, R] : Container.Roles)
        errs() << "tsan phase guard: container role: " << F->getName() << " "
               << (R.empty() ? std::string("(none)") : R) << "\n";
      if (!CheckOK)
        errs() << "tsan phase guard: container refused: " << CWhy << "\n";
    }
    if (!CheckOK) {
      Why = CWhy;
      return false;
    }
  }
  // Interim (A63): a function of dict.c's list, under P-DICT, whose role by
  // the container check is the one its name has.
  auto DictCallee = [&](const CallBase *CB) -> StringRef {
    const Function *F = CB->getCalledFunction();
    auto It = F ? Container.Roles.find(F) : Container.Roles.end();
    if (It == Container.Roles.end())
      return StringRef();
    static const StringMap<StringRef> RoleOf = {
        {"dictCreate", "create"},       {"dictAdd", "add"},
        {"dictReplace", "add"},         {"dictFind", "find"},
        {"dictFetchValue", "fetch"},    {"dictGetIterator", "iter"},
        {"dictGetSafeIterator", "iter"}, {"dictNext", "next"},
        {"dictReleaseIterator", "release-iterator"},
        {"dictDelete", "inert"},        {"dictRelease", "inert"},
        {"dictExpand", "inert"},        {"dictTryExpand", "inert"},
        {"dictResize", "inert"},        {"dictEmpty", "empty"}};
    auto R = RoleOf.find(F->getName());
    if (R == RoleOf.end() || R->second != It->second)
      return StringRef();
    return F->getName();
  };
  // The dict type T a capability dict is created with: no valDup, a
  // valDestructor that only frees, and no callback that uses the dict it is
  // handed (dict.c passes it to all that take it: A57 M2).
  SmallPtrSet<const GlobalVariable *, 4> DictTypes;
  auto TypeOk = [&](const Value *T) {
    const auto *TG = dyn_cast<GlobalVariable>(T->stripPointerCasts());
    if (!TG || !TG->hasDefinitiveInitializer() || TG->hasSection() ||
        isNamedOutsideProgram(*TG) || !ValDup || !ValDtor)
      return false;
    // Its initializer is what every dict of the type sees only if nothing
    // writes it: every use, in any unit, reads it or creates a dict with it,
    // and unless the type is constant, a dict of the unit's (each a
    // capability dict, checked once they are all known): another dict of
    // the type could rewrite it through its own type pointer.
    for (const User *U : TG->users()) {
      const auto *I = dyn_cast<Instruction>(U);
      const auto *CB = dyn_cast_or_null<CallBase>(I);
      if (const auto *L = dyn_cast_or_null<LoadInst>(I);
          L && L->getPointerOperand() == TG)
        continue;
      if (!CB || DictCallee(CB) != "dictCreate" || CB->getCalledOperand() == TG ||
          (!TG->isConstant() && !InUnit(CB)))
        return false;
    }
    Type *PtrTy = PointerType::getUnqual(M.getContext());
    Constant *Init = const_cast<Constant *>(TG->getInitializer());
    auto Field = [&](uint64_t Off) {
      return ConstantFoldLoadFromConst(Init, PtrTy, APInt(64, Off), DL);
    };
    Constant *Dup = Field(*ValDup);
    Constant *Dtor = Field(*ValDtor);
    if (!Dup || !Dtor || !Dup->isNullValue())
      return false;
    if (!Dtor->isNullValue()) {
      const auto *DF = dyn_cast<Function>(Dtor->stripPointerCasts());
      if (!DF || DF->arg_size() != 2 || !phaseFreesOnly(*DF, 1))
        return false;
    }
    for (const std::optional<uint64_t> &CO : DictArgCallbacks) {
      Constant *C = CO ? Field(*CO) : nullptr;
      if (!C)
        return false;
      if (C->isNullValue())
        continue;
      const auto *CF = dyn_cast<Function>(C->stripPointerCasts());
      if (!CF || CF->isDeclaration() || CF->isInterposable() ||
          !CF->hasExactDefinition() || CF->arg_size() < 1 ||
          !CF->getArg(0)->use_empty())
        return false;
    }
    DictTypes.insert(TG);
    return true;
  };
  // Where a capability dict comes from: a load of a global of the unit that
  // only ever holds dictCreate(T) results, or a dictCreate(T) of the unit.
  auto AddDictOrigin = [&](const Value *DV, const Instruction *At) -> bool {
    const Value *O = DV->stripPointerCasts();
    if (const auto *CB = dyn_cast<CallBase>(O);
        CB && DictCallee(CB) == "dictCreate" && CB->arg_size() >= 1) {
      if (!InUnit(CB) || !TypeOk(CB->getArgOperand(0)))
        return Fail(At, "adds an entry to a dict whose type may duplicate or "
                        "read its values");
      Dicts.insert(CB);
      return true;
    }
    const auto *LI = dyn_cast<LoadInst>(O);
    const auto *GD =
        LI ? dyn_cast<GlobalVariable>(LI->getPointerOperand()->stripPointerCasts())
           : nullptr;
    if (!GD || GD->isDeclaration() || GD->hasSection() || isNamedOutsideProgram(*GD))
      return Fail(At, "adds an entry to a dict of unknown origin");
    // It holds no dict before the unit stores one (A57 H1).
    if (!GD->hasDefinitiveInitializer() || GD->isExternallyInitialized() ||
        GD->isInterposable() || !GD->getInitializer()->isNullValue())
      return Fail(At, "adds an entry to " + GD->getName() +
                          ", which may hold a dict before the unit stores one");
    if (!DictHomes.insert(GD).second)
      return true;
    for (const User *U : GD->users()) {
      const auto *I = dyn_cast<Instruction>(U);
      if (!I || !InUnit(I))
        return Fail(At, "adds an entry to " + GD->getName() +
                            ", which another unit names");
      if (const auto *L = dyn_cast<LoadInst>(I);
          L && L->getPointerOperand() == GD) {
        Dicts.insert(L);
        continue;
      }
      const auto *SI = dyn_cast<StoreInst>(I);
      const auto *New = SI && SI->getPointerOperand() == GD
                            ? dyn_cast<CallBase>(SI->getValueOperand())
                            : nullptr;
      if (!New || DictCallee(New) != "dictCreate" || New->arg_size() < 1 ||
          !TypeOk(New->getArgOperand(0)))
        return Fail(I, GD->getName() + " gets something other than a dict "
                                       "created with a type that never reads "
                                       "values");
      // The created dict's other uses are a capability dict's too (A57 H1).
      Dicts.insert(New);
    }
    return true;
  };

  // The functions an entry's field at offset Fo may hold: the table's
  // initializer there, and what is stored there through capabilities (each
  // capability's bytes are one or the other, checked below). Null, or why not.
  auto FieldTargets = [&](int64_t Fo, SmallPtrSetImpl<const Function *> &Targets)
      -> const char * {
    for (uint64_t K = 0; K < Count; ++K) {
      Constant *C = ConstantFoldLoadFromConst(G.getInitializer(), FnPtrTy,
                                              APInt(64, K * S + Fo), DL);
      if (!C)
        return "the table's interface field cannot be read";
      if (C->isNullValue())
        continue;
      const auto *F = dyn_cast<Function>(C->stripPointerCasts());
      if (!F)
        return "the table's interface field holds something other than a "
               "function";
      Targets.insert(F);
    }
    for (const auto &[Addr, Val] : Stores) {
      const std::optional<int64_t> SO = Cap.lookup(Addr);
      const int64_t Size = DL.getTypeStoreSize(Val->getType());
      if (SO && (Fo < *SO || Fo >= *SO + Size))
        continue; // another field
      const Value *Held = Val;
      if (!SO || *SO != Fo || Size != int64_t(DL.getPointerSize())) {
        // A wider store over the field, or one at an unknown offset: its
        // value at the field, if it is a constant whose bytes there tell.
        auto *CV = dyn_cast<Constant>(const_cast<Value *>(Val));
        Held = CV && SO ? ConstantFoldLoadFromConst(CV, FnPtrTy,
                                                    APInt(64, Fo - *SO), DL)
                        : nullptr;
        if (!Held)
          return "an entry's interface field may be written with something "
                 "other than a function";
      }
      if (const auto *HC = dyn_cast<Constant>(Held); HC && HC->isNullValue())
        continue; // no function: never called
      const auto *F = dyn_cast<Function>(Held->stripPointerCasts());
      if (!F)
        return "an entry's interface field may be written with something "
               "other than a function";
      Targets.insert(F);
    }
    return nullptr;
  };

  AddCap(&G, 0);
  bool Changed = true; // a round finds capabilities through dicts and interfaces
  while (Changed) {
    Changed = false;
    // Capabilities.
    while (!Work.empty()) {
      const Value *V = Work.pop_back_val();
      const std::optional<int64_t> Off = Cap.lookup(V);
      // A parameter that may hold an entry: what its direct calls pass is the
      // same object, and their earlier stores into it are its contents.
      if (const auto *A = dyn_cast<Argument>(V))
        for (const User *FU : A->getParent()->users())
          if (const auto *Call = dyn_cast<CallBase>(FU);
              Call && Call->getCalledOperand() == A->getParent() &&
              A->getArgNo() < Call->arg_size())
            AddCap(Call->getArgOperand(A->getArgNo()), Off);
      for (const Use &U : V->uses()) {
        const User *Usr = U.getUser();
        if (const auto *CE = dyn_cast<ConstantExpr>(Usr)) {
          if (CE->getOpcode() == Instruction::GetElementPtr) {
            const auto *GEP = cast<GEPOperator>(CE);
            APInt C(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
            AddCap(CE, GEP->accumulateConstantOffset(DL, C) && Off
                           ? std::optional<int64_t>(Mod(*Off + C.getSExtValue()))
                           : std::nullopt);
          } else if (CE->isCast() && CE->getType()->isPointerTy())
            AddCap(CE, Off);
          else {
            Why = "an entry's address is used by a constant expression";
            return false;
          }
          continue;
        }
        const auto *I = dyn_cast<Instruction>(Usr);
        if (!I) {
          Why = "an entry's address is held by another global's initializer";
          return false;
        }
        if (!InUnit(I))
          return Fail(I, "an entry or a copy is used");
        if (const auto *LI = dyn_cast<LoadInst>(I)) {
          const uint64_t Size = DL.getTypeStoreSize(LI->getType());
          if (!Off)
            return Fail(I, "an entry is loaded from at an unknown offset");
          if (*Off < int64_t(D + 8) && *Off + int64_t(Size) > int64_t(D)) {
            if (*Off != int64_t(D) || Size != 8 || !LI->getType()->isPointerTy())
              return Fail(I, "a load covers part of the member-pointer field");
            if (auto Bad = MemberStays(LI))
              return Fail(I, "a member pointer " + *Bad);
          }
          CapLoads.push_back({LI, Mod(*Off)});
          continue;
        }
        if (const auto *SI = dyn_cast<StoreInst>(I)) {
          if (U.getOperandNo() == SI->getPointerOperandIndex()) {
            Stores.push_back({V, SI->getValueOperand()});
            CapStores.push_back(SI);
            continue;
          }
          // The address itself, stored: only into a holder of the unit.
          const Value *Obj = getUnderlyingObject(SI->getPointerOperand(), 0);
          const auto *Alloc = dyn_cast<CallBase>(Obj);
          if (!(isa<AllocaInst>(Obj) ||
                (Alloc && FreshAlloc(Alloc->getCalledFunction()))) ||
              !InUnit(cast<Instruction>(Obj)))
            return Fail(I, "an entry's address is stored to memory");
          AddHolder(Obj, Off);
          continue;
        }
        if (const auto *GEP = dyn_cast<GetElementPtrInst>(I)) {
          const unsigned Bits = DL.getIndexTypeSizeInBits(GEP->getType());
          MapVector<Value *, APInt> Vars;
          APInt C(Bits, 0);
          bool Whole = GEP->collectOffset(DL, Bits, Vars, C);
          for (const auto &[Var, Scale] : Vars)
            Whole &= Scale.getSExtValue() % int64_t(S) == 0;
          AddCap(GEP, Whole && Off ? std::optional<int64_t>(Mod(*Off + C.getSExtValue()))
                                   : std::nullopt);
          continue;
        }
        if (isa<BitCastInst>(I) || isa<AddrSpaceCastInst>(I) || isa<PHINode>(I) ||
            isa<SelectInst>(I) || isa<FreezeInst>(I)) {
          AddCap(I, Off);
          continue;
        }
        if (const auto *C = dyn_cast<ICmpInst>(I)) {
          CapCmps.push_back({C, U.getOperandNo()});
          continue;
        }
        if (const auto *MT = dyn_cast<MemTransferInst>(I)) {
          if (U.getOperandNo() == 0) {
            // Written into: what the source holds (an interface function, a
            // member pointer) the entry holds now, so the source is one too.
            AddCap(MT->getSource(), Off);
            continue;
          }
          const auto *Len = dyn_cast<ConstantInt>(MT->getLength());
          const auto *Dst = dyn_cast<CallBase>(MT->getDest()->stripPointerCasts());
          const Function *DF = Dst ? Dst->getCalledFunction() : nullptr;
          // One entry's memory, no more (A57c N1a).
          const auto *DSz = DF && Dst->arg_size() == 1
                                ? dyn_cast<ConstantInt>(Dst->getArgOperand(0))
                                : nullptr;
          if (!Off || *Off != 0 || !Len || Len->getZExtValue() != S || !DF ||
              !(DF->getName() == "zmalloc" || DF->getName() == "malloc") || !DSz ||
              DSz->getZExtValue() != S)
            return Fail(I, "an entry is copied other than whole into a fresh "
                           "allocation");
          CopySrcs.push_back(MT);
          AddCap(Dst, 0);
          continue;
        }
        if (const auto *MS = dyn_cast<MemSetInst>(I); MS && U.getOperandNo() == 0) {
          CapStores.push_back(MS);
          continue;
        }
        if (const auto *CB = dyn_cast<CallBase>(I)) {
          if (isa<DbgInfoIntrinsic>(CB) || CB->isLifetimeStartOrEnd())
            continue;
          if (!CB->isArgOperand(&U))
            return Fail(I, "an entry is used as a callee");
          const unsigned No = CB->getArgOperandNo(&U);
          const Function *Callee = CB->getCalledFunction();
          if (!Callee) {
            Indirect.push_back({CB, No});
            continue;
          }
          if ((DictCallee(CB) == "dictAdd" || DictCallee(CB) == "dictReplace") &&
              No == 2) {
            if (!Off || *Off != 0)
              return Fail(I, "a dict gets a pointer into the middle of an entry");
            if (!AddDictOrigin(CB->getArgOperand(0), I))
              return false;
            continue;
          }
          if (phaseFreesOnly(*Callee, No) ||
              (Callee->isDeclaration() && Callee->getName() == "free"))
            continue;
          if (!Callee->isDeclaration() && phaseUnitOf(*Callee) == TU &&
              !Callee->isInterposable() && Callee->hasExactDefinition() &&
              !Callee->isVarArg() && CB->getFunctionType() == Callee->getFunctionType()) {
            AddCap(Callee->getArg(No), Off);
            continue;
          }
          return Fail(I, "an entry is passed to " + Callee->getName());
        }
        if (isa<ReturnInst>(I)) {
          const Function *F = I->getFunction();
          for (const User *FU : F->users()) {
            const auto *Call = dyn_cast<CallBase>(FU);
            if (!Call || Call->getCalledOperand() != F)
              return Fail(I, "a function returning an entry has its address taken");
            AddCap(Call, Off);
          }
          continue;
        }
        return Fail(I, "an entry is used by " + Twine(I->getOpcodeName()));
      }
    }
    // Holders: read back as entries; indexed, compared, zeroed, freed, or
    // passed to a function of the unit; nothing else.
    while (!HWork.empty()) {
      const Value *H = HWork.pop_back_val();
      const std::optional<int64_t> HO = Holder.lookup(H);
      if (const auto *A = dyn_cast<Argument>(H))
        for (const User *FU : A->getParent()->users())
          if (const auto *Call = dyn_cast<CallBase>(FU);
              Call && Call->getCalledOperand() == A->getParent() &&
              A->getArgNo() < Call->arg_size())
            AddHolder(Call->getArgOperand(A->getArgNo()), HO);
      for (const Use &U : H->uses()) {
        const auto *I = dyn_cast<Instruction>(U.getUser());
        if (!I) {
          Why = "an array of entries is used by a constant";
          return false;
        }
        if (!InUnit(I))
          return Fail(I, "an array of entries is used");
        if (isa<GetElementPtrInst>(I) || isa<BitCastInst>(I) || isa<PHINode>(I) ||
            isa<SelectInst>(I)) {
          AddHolder(I, HO);
          continue;
        }
        if (const auto *LI = dyn_cast<LoadInst>(I)) {
          if (!LI->getType()->isPointerTy())
            return Fail(I, "an array of entries is read as something other than "
                           "pointers");
          AddCap(LI, HO);
          continue;
        }
        if (const auto *SI = dyn_cast<StoreInst>(I)) {
          if (U.getOperandNo() == SI->getPointerOperandIndex()) {
            // An element written: an entry or null, checked once every
            // capability is known (A57 M1).
            HolderStores.push_back(SI);
            continue;
          }
          return Fail(I, "an array of entries has its address stored");
        }
        if (const auto *C = dyn_cast<ICmpInst>(I)) {
          HolderCmps.push_back({C, U.getOperandNo()});
          continue;
        }
        if (const auto *MS = dyn_cast<MemSetInst>(I); MS && U.getOperandNo() == 0)
          continue;
        if (const auto *CB = dyn_cast<CallBase>(I)) {
          if (isa<DbgInfoIntrinsic>(CB) || CB->isLifetimeStartOrEnd())
            continue;
          const Function *Callee = CB->getCalledFunction();
          if (Callee && CB->isArgOperand(&U)) {
            const unsigned No = CB->getArgOperandNo(&U);
            if (phaseFreesOnly(*Callee, No) ||
                (Callee->isDeclaration() && Callee->getName() == "free"))
              continue;
            if (!Callee->isDeclaration() && phaseUnitOf(*Callee) == TU &&
                !Callee->isInterposable() && Callee->hasExactDefinition() &&
                !Callee->isVarArg() &&
                CB->getFunctionType() == Callee->getFunctionType()) {
              AddHolder(Callee->getArg(No), HO);
              continue;
            }
          }
          return Fail(I, "an array of entries is passed to " +
                             (Callee ? Callee->getName()
                                     : StringRef("a call through a pointer")));
        }
        return Fail(I, "an array of entries is used by " +
                           Twine(I->getOpcodeName()));
      }
    }
    // Capability dicts, their iterators and entries.
    SmallVector<const Value *, 16> DW(Dicts.begin(), Dicts.end());
    SmallPtrSet<const Value *, 16> DSeen;
    while (!DW.empty()) {
      const Value *V = DW.pop_back_val();
      if (!DSeen.insert(V).second)
        continue;
      const bool IsDict = Dicts.contains(V), IsIter = Iters.contains(V);
      SmallPtrSetImpl<const Value *> &Kind = IsDict ? Dicts : IsIter ? Iters : Entries;
      for (const Use &U : V->uses()) {
        const auto *I = dyn_cast<Instruction>(U.getUser());
        if (!I) {
          Why = "a config dict, iterator or entry is used by a constant";
          return false;
        }
        if (!InUnit(I))
          return Fail(I, "a config dict, iterator or entry is used");
        if (const auto *C = dyn_cast<ICmpInst>(I)) {
          DictCmps.push_back({C, U.getOperandNo()});
          continue;
        }
        if (isa<BitCastInst>(I) || isa<PHINode>(I) || isa<SelectInst>(I)) {
          Kind.insert(I);
          DW.push_back(I);
          continue;
        }
        if (const auto *SI = dyn_cast<StoreInst>(I)) {
          if (IsDict && U.getOperandNo() == 0 &&
              DictHomes.contains(dyn_cast<GlobalVariable>(
                  SI->getPointerOperand()->stripPointerCasts())))
            continue;
          return Fail(I, "a config dict, iterator or entry is stored to memory");
        }
        if (const auto *CB = dyn_cast<CallBase>(I)) {
          if (isa<DbgInfoIntrinsic>(CB))
            continue;
          const StringRef N = DictCallee(CB);
          const bool Arg0 = CB->isArgOperand(&U) && CB->getArgOperandNo(&U) == 0;
          if (IsDict && Arg0) {
            if (N == "dictFind") {
              if (Entries.insert(CB).second)
                DW.push_back(CB);
              continue;
            }
            if (N == "dictFetchValue") {
              FromDict.insert(CB);
              AddCap(CB, 0);
              continue;
            }
            if (N == "dictGetIterator" || N == "dictGetSafeIterator") {
              if (Iters.insert(CB).second)
                DW.push_back(CB);
              continue;
            }
            if (N == "dictAdd" || N == "dictReplace") {
              // Every value of the dict is read back as an entry, so whatever
              // is added is one: its contents (interface functions written
              // when it was built) count.
              AddCap(CB->getArgOperand(2), 0);
              continue;
            }
            if (N == "dictDelete" || N == "dictRelease" || N == "dictExpand" ||
                N == "dictTryExpand" || N == "dictResize")
              continue;
            // dictEmpty hands its callback the dict (A57 M2): none.
            if (N == "dictEmpty" && CB->arg_size() == 2 &&
                isa<ConstantPointerNull>(CB->getArgOperand(1)))
              continue;
          }
          if (IsIter && Arg0) {
            if (N == "dictNext") {
              if (Entries.insert(CB).second)
                DW.push_back(CB);
              continue;
            }
            if (N == "dictReleaseIterator")
              continue;
          }
          return Fail(I, "a config dict, iterator or entry is passed to " +
                             (N.empty() ? StringRef("a function outside dict.c's list")
                                        : N));
        }
        // The dict's own counters (dictSize): integers read inside its integer
        // members. Its pointers, read in any type, could walk its tables by
        // hand (A57 M3). An entry: its key (at its own address, ending before
        // the value slot) or its value slot, read.
        auto Slot = [&](const Value *Ptr) -> std::optional<uint64_t> {
          if (Ptr == V)
            return 0;
          const auto *GEP = dyn_cast<GetElementPtrInst>(Ptr);
          APInt C(64, 0);
          if (!GEP || GEP->getPointerOperand() != V ||
              !GEP->accumulateConstantOffset(DL, C))
            return std::nullopt;
          return C.getZExtValue();
        };
        // Whether Ptr (the dict, the entry, or offset At from it) is only
        // read, each read inside one of the members it may read.
        auto ReadOnly = [&](const Value *Ptr, uint64_t At) -> bool {
          SmallVector<const LoadInst *, 4> Loads;
          if (const auto *LI = dyn_cast<LoadInst>(I); LI && Ptr == V)
            Loads.push_back(LI);
          else
            for (const User *PU : Ptr->users()) {
              const auto *LI = dyn_cast<LoadInst>(PU);
              if (!LI || LI->getPointerOperand() != Ptr)
                return false;
              Loads.push_back(LI);
            }
          for (const LoadInst *LI : Loads) {
            const uint64_t Size = DL.getTypeStoreSize(LI->getType());
            if (IsDict) {
              if (!LI->getType()->isIntegerTy() ||
                  none_of(DictInts, [&](const std::pair<uint64_t, uint64_t> &R) {
                    return At >= R.first && At + Size <= R.first + R.second;
                  }))
                return false;
              continue;
            }
            if (At == 0 && Size <= *ValSlot)
              continue; // the key
            if (At != *ValSlot || Size > ValRange->second)
              return false;
            // The value: an entry again.
            FromDict.insert(LI);
            AddCap(LI, 0);
          }
          return true;
        };
        if (!IsIter && (isa<LoadInst>(I) || isa<GetElementPtrInst>(I))) {
          const Value *Ptr = isa<LoadInst>(I) ? V : I;
          const std::optional<uint64_t> At = Slot(Ptr);
          if (At && (IsDict || ValSlot) && ReadOnly(Ptr, *At))
            continue;
        }
        return Fail(I, "a config dict, iterator or entry is used by " +
                           Twine(I->getOpcodeName()));
      }
    }
    // Interface calls: the callee is loaded from an entry's field at a known
    // offset, and every value that field ever holds (the table's initializer,
    // stores into entries) is a function of the unit.
    for (const auto &[CB, No] : Indirect) {
      const auto *L = dyn_cast<LoadInst>(CB->getCalledOperand()->stripPointerCasts());
      const auto It = L ? Cap.find(L->getPointerOperand()) : Cap.end();
      if (It == Cap.end() || !It->second)
        return Fail(CB, "an entry is passed through a function pointer that is "
                        "not an entry's own field");
      SmallPtrSet<const Function *, 8> Targets;
      if (const char *Bad = FieldTargets(Mod(*It->second), Targets))
        return Fail(CB, Bad);
      for (const Function *F : Targets) {
        if (F->isDeclaration() || phaseUnitOf(*F) != TU || F->isVarArg() ||
            F->isInterposable() || No >= F->arg_size() ||
            F->getFunctionType() != CB->getFunctionType())
          return Fail(CB, "an entry is passed to " + F->getName() +
                              " through its interface");
        AddCap(F->getArg(No), Cap.lookup(CB->getArgOperand(No)));
      }
    }
    // Another round while the holders, dicts or interfaces found more.
    Changed = !Work.empty() || !HWork.empty();
  }

  // Every capability, holder, dict, iterator and entry is now known. Where
  // each comes from (A57 H1, M1): the walk above follows uses, so a value it
  // reached may also be defined by something it never saw, and then its
  // bytes (interface functions, a member pointer) are not the table's.
  auto FailAt = [&](const Value *V, const Twine &What) {
    if (const auto *I = dyn_cast<Instruction>(V))
      return Fail(I, What);
    if (const auto *A = dyn_cast<Argument>(V))
      Why = (What + " in " + A->getParent()->getName() + " (" +
             phaseUnitName(phaseUnitOf(*A->getParent())) + ")")
                .str();
    else
      Why = (What + " (" + V->getName() + ")").str();
    return false;
  };
  auto Nullish = [](const Value *X) {
    // Not undef: that is no value, and may hold anything (A57b N1).
    return isa<ConstantPointerNull>(X);
  };
  // A cast, GEP, freeze, phi or select of values of the kind In accepts.
  auto Derived = [&](const Value *V, function_ref<bool(const Value *)> In) {
    if (const auto *GEP = dyn_cast<GEPOperator>(V))
      return In(GEP->getPointerOperand());
    if (isa<BitCastInst>(V) || isa<AddrSpaceCastInst>(V) || isa<FreezeInst>(V))
      return In(cast<Instruction>(V)->getOperand(0));
    if (const auto *CE = dyn_cast<ConstantExpr>(V); CE && CE->isCast())
      return In(CE->getOperand(0));
    if (const auto *Phi = dyn_cast<PHINode>(V))
      return all_of(Phi->incoming_values(),
                    [&](const Value *X) { return Nullish(X) || In(X); });
    if (const auto *Sel = dyn_cast<SelectInst>(V))
      return (Nullish(Sel->getTrueValue()) || In(Sel->getTrueValue())) &&
             (Nullish(Sel->getFalseValue()) || In(Sel->getFalseValue()));
    return false;
  };
  auto InCap = [&](const Value *X) { return Cap.count(X) != 0; };
  auto InHolder = [&](const Value *X) { return Holder.count(X) != 0; };
  auto OwnMemory = [&](const Value *V) {
    if (const auto *AI = dyn_cast<AllocaInst>(V))
      return InUnit(AI);
    const auto *CB = dyn_cast<CallBase>(V);
    return CB && FreshAlloc(CB->getCalledFunction()) && InUnit(CB);
  };
  // Whether a function's address appears only in the table's initializer.
  std::function<bool(const Constant *)> OnlyInTable = [&](const Constant *C) {
    for (const User *U : C->users()) {
      if (U == &G)
        continue;
      const auto *UC = dyn_cast<Constant>(U);
      if (!UC || isa<GlobalValue>(UC) || !OnlyInTable(UC))
        return false;
    }
    return !C->use_empty();
  };
  // A parameter: every call of its function passes a value of the kind (each
  // direct call's argument was added as one); the address of a function that
  // takes an entry is only in the table or stored into an entry, so it is
  // called otherwise only through an interface field (checked below).
  auto ParamOk = [&](const Argument *A, bool Iface) -> bool {
    const Function *F = A->getParent();
    for (const Use &U : F->uses()) {
      const User *Usr = U.getUser();
      if (const auto *Call = dyn_cast<CallBase>(Usr); Call && Call->isCallee(&U)) {
        if (Call->getFunctionType() != F->getFunctionType())
          return FailAt(Call, F->getName() + ", which takes an entry, is called "
                                             "with another type");
        continue;
      }
      if (Iface) {
        if (const auto *C = dyn_cast<Constant>(Usr); C && OnlyInTable(C))
          continue;
        if (const auto *SI = dyn_cast<StoreInst>(Usr);
            SI && SI->getValueOperand() == F && InCap(SI->getPointerOperand()))
          continue;
      }
      return FailAt(A, F->getName() + ", which takes an entry, has its address "
                                      "taken other than in an entry's "
                                      "interface");
    }
    return true;
  };
  auto UnitFunction = [&](const CallBase *CB) -> const Function * {
    const Function *F = CB->getCalledFunction();
    return F && !F->isDeclaration() && phaseUnitOf(*F) == TU &&
                   !F->isInterposable() && F->hasExactDefinition() &&
                   CB->getFunctionType() == F->getFunctionType()
               ? F
               : nullptr;
  };
  // Memory the unit allocates (A57b N1): what is written into it from its
  // allocation (an alloca: each lifetime start) to its first other use in that
  // block. Zeroed memory (zcalloc, calloc) is written whole.
  struct Prefix {
    SmallVector<std::pair<int64_t, int64_t>, 8> Written;
    // The integer constants it holds at the prefix's end, by offset (size,
    // value), and the prefix's writes.
    std::map<int64_t, std::pair<uint64_t, APInt>> Consts;
    SmallPtrSet<const Instruction *, 16> Writes;
    void forget(int64_t Lo, int64_t Hi) {
      for (auto It = Consts.begin(); It != Consts.end();)
        It = It->first < Hi && Lo < It->first + int64_t(It->second.first)
                 ? Consts.erase(It)
                 : std::next(It);
    }
    bool covers(int64_t Lo, int64_t Hi) const { // every byte, by any write
      for (int64_t B = Lo; B < Hi; ++B)
        if (none_of(Written, [&](const std::pair<int64_t, int64_t> &R) {
              return R.first <= B && B < R.second;
            }))
          return false;
      return true;
    }
  };
  auto AllocSize = [&](const Instruction *I, bool &Zeroed) -> std::optional<uint64_t> {
    Zeroed = false;
    if (const auto *AI = dyn_cast<AllocaInst>(I)) {
      if (std::optional<TypeSize> Sz = AI->getAllocationSize(DL); Sz && !Sz->isScalable())
        return Sz->getFixedValue();
      return std::nullopt;
    }
    const auto *CB = cast<CallBase>(I);
    const StringRef N = CB->getCalledFunction()->getName();
    Zeroed = N == "zcalloc" || N == "calloc";
    if (const auto *Sz = dyn_cast<ConstantInt>(CB->getArgOperand(0)); Sz && !Zeroed)
      return Sz->getZExtValue();
    return std::nullopt; // zeroed: no size needed
  };
  auto StartsOf = [&](const Instruction *I) {
    SmallVector<const Instruction *, 2> Starts;
    if (isa<AllocaInst>(I))
      for (const User *U : I->users())
        if (const auto *II = dyn_cast<IntrinsicInst>(U);
            II && II->getIntrinsicID() == Intrinsic::lifetime_start)
          Starts.push_back(II);
    if (Starts.empty())
      Starts.push_back(I);
    return Starts;
  };
  // Whether undef or poison may reach V through phi, select, freeze, casts or
  // arithmetic: an uninitialized local, after promotion (A57c N1d). Call
  // results, arguments and loads count as values.
  auto MaybeUndef = [](const Value *V0) {
    SmallVector<const Value *, 8> W{V0};
    SmallPtrSet<const Value *, 16> Seen;
    while (!W.empty()) {
      const Value *X = W.pop_back_val();
      if (!Seen.insert(X).second)
        continue;
      if (isa<UndefValue>(X))
        return true;
      if (isa<ConstantExpr>(X) || isa<ConstantAggregate>(X) || isa<PHINode>(X) ||
          isa<SelectInst>(X) || isa<FreezeInst>(X) || isa<CastInst>(X) ||
          isa<BinaryOperator>(X) || isa<UnaryOperator>(X) || isa<CmpInst>(X) ||
          isa<InsertValueInst>(X) || isa<ExtractValueInst>(X) ||
          isa<InsertElementInst>(X) || isa<ExtractElementInst>(X) ||
          isa<ShuffleVectorInst>(X) || isa<GetElementPtrInst>(X))
        for (const Value *Op : cast<User>(X)->operands())
          W.push_back(Op);
    }
    return false;
  };
  auto ScanPrefix = [&](const Value *V, const Instruction *Start) {
    Prefix P;
    // Every pointer derived from it, wherever it is made (a GEP hoisted before
    // an alloca's lifetime start: A57c N1b); those at a constant offset, with
    // the offset.
    DenseMap<const Value *, int64_t> At{{V, 0}};
    SmallPtrSet<const Value *, 16> Derived{V};
    SmallVector<const Value *, 8> DW{V};
    while (!DW.empty()) {
      const Value *X = DW.pop_back_val();
      for (const User *U : X->users()) {
        const auto *UI = dyn_cast<Instruction>(U);
        if (!UI || !(isa<GetElementPtrInst>(UI) || isa<BitCastInst>(UI) ||
                     isa<AddrSpaceCastInst>(UI) || isa<PHINode>(UI) ||
                     isa<SelectInst>(UI) || isa<FreezeInst>(UI)))
          continue;
        if (const auto *GEP = dyn_cast<GetElementPtrInst>(UI);
            GEP && GEP->getPointerOperand() != X)
          continue; // an index, not the pointer
        if (!Derived.insert(UI).second)
          continue;
        APInt C(64, 0);
        if (const auto *GEP = dyn_cast<GetElementPtrInst>(UI);
            GEP && At.count(X) && GEP->accumulateConstantOffset(DL, C))
          At[UI] = At[X] + C.getSExtValue();
        else if ((isa<BitCastInst>(UI) || isa<AddrSpaceCastInst>(UI)) && At.count(X))
          At[UI] = At[X];
        DW.push_back(UI);
      }
    }
    for (const Instruction *J = Start->getNextNode(); J; J = J->getNextNode()) {
      if (isa<DbgInfoIntrinsic>(J) || Derived.contains(J))
        continue; // a pointer computed, nothing read or written
      if (none_of(J->operands(), [&](const Use &Op) { return Derived.contains(Op.get()); }))
        continue; // it has no pointer into this memory
      if (const auto *II = dyn_cast<IntrinsicInst>(J); II && II->isLifetimeStartOrEnd())
        continue;
      if (const auto *SI = dyn_cast<StoreInst>(J);
          SI && At.count(SI->getPointerOperand()) && !Derived.contains(SI->getValueOperand())) {
        const int64_t O = At[SI->getPointerOperand()];
        const uint64_t Sz = DL.getTypeStoreSize(SI->getValueOperand()->getType());
        P.forget(O, O + int64_t(Sz));
        if (!MaybeUndef(SI->getValueOperand())) {
          P.Written.push_back({O, O + int64_t(Sz)});
          if (const auto *CI = dyn_cast<ConstantInt>(SI->getValueOperand()))
            P.Consts.emplace(O, std::make_pair(Sz, CI->getValue()));
        }
        P.Writes.insert(SI);
        continue;
      }
      // A memset or memcpy into it (a memcpy's source is a capability, so
      // the bytes it brings are checked as one); one that also reads it ends
      // the prefix (A57c N1c).
      if (const auto *MI = dyn_cast<MemIntrinsic>(J); MI && At.count(MI->getDest())) {
        const auto *Len = dyn_cast<ConstantInt>(MI->getLength());
        if (!Len)
          break;
        if (const auto *MT = dyn_cast<MemTransferInst>(MI);
            MT && Derived.contains(MT->getSource()))
          break;
        const int64_t O = At[MI->getDest()];
        P.forget(O, O + int64_t(Len->getZExtValue()));
        if (const auto *MS = dyn_cast<MemSetInst>(MI); !MS || !MaybeUndef(MS->getValue()))
          P.Written.push_back({O, O + int64_t(Len->getZExtValue())});
        P.Writes.insert(MI);
        continue;
      }
      break; // any other use ends the prefix
    }
    return P;
  };
  // Whether memory the unit allocates is written whole before it is used.
  auto WrittenWhole = [&](const Value *V, uint64_t Need) {
    bool Zeroed;
    AllocSize(cast<Instruction>(V), Zeroed);
    return Zeroed || all_of(StartsOf(cast<Instruction>(V)), [&](const Instruction *St) {
             return ScanPrefix(V, St).covers(0, int64_t(Need));
           });
  };

  for (const auto &KV : Cap) {
    const Value *V = KV.first;
    if (OwnMemory(V))
      continue; // what it holds is checked below, once dispatch is known
    if ((isa<PHINode>(V) || isa<SelectInst>(V)) &&
        any_of(cast<User>(V)->operands(),
               [](const Use &Op) { return isa<UndefValue>(Op.get()); }))
      return FailAt(V, "an entry may be undefined on some path");
    if (V == &G || Derived(V, InCap) || FromDict.contains(V))
      continue;
    if (const auto *LI = dyn_cast<LoadInst>(V); LI && InHolder(LI->getPointerOperand()))
      continue;
    if (const auto *A = dyn_cast<Argument>(V)) {
      if (!ParamOk(A, true))
        return false;
      continue;
    }
    // A call of the unit's that returns only entries.
    if (const auto *CB = dyn_cast<CallBase>(V)) {
      const Function *F = UnitFunction(CB);
      if (F && all_of(instructions(*F), [&](const Instruction &I) {
            const auto *R = dyn_cast<ReturnInst>(&I);
            return !R || (R->getReturnValue() && (Nullish(R->getReturnValue()) ||
                                                  InCap(R->getReturnValue())));
          }))
        continue;
    }
    return FailAt(V, "an entry may come from outside the table and the unit's "
                     "own memory");
  }
  for (const auto &KV : Holder) {
    const Value *H = KV.first;
    if (OwnMemory(H)) {
      bool Zeroed;
      const std::optional<uint64_t> Size = AllocSize(cast<Instruction>(H), Zeroed);
      if (!Zeroed && !(Size && WrittenWhole(H, *Size)))
        return FailAt(H, "an array of entries may be read before anything "
                         "writes it");
      continue;
    }
    if (Derived(H, InHolder))
      continue;
    if (const auto *A = dyn_cast<Argument>(H)) {
      if (!ParamOk(A, false))
        return false;
      continue;
    }
    return FailAt(H, "an array of entries may come from outside the unit's own "
                     "memory");
  }
  for (const StoreInst *SI : HolderStores)
    if (!Nullish(SI->getValueOperand()) && !InCap(SI->getValueOperand()))
      return Fail(SI, "an array of entries gets something other than an entry");
  auto InDict = [&](const Value *X) { return Dicts.contains(X); };
  auto InIter = [&](const Value *X) { return Iters.contains(X); };
  auto InEntry = [&](const Value *X) { return Entries.contains(X); };
  auto Made = [&](const Value *V, std::initializer_list<StringRef> Names) {
    const auto *CB = dyn_cast<CallBase>(V);
    return CB && is_contained(Names, DictCallee(CB));
  };
  for (const Value *V : Dicts)
    if (!Made(V, {"dictCreate"}) && !Derived(V, InDict) &&
        !(isa<LoadInst>(V) &&
          DictHomes.contains(dyn_cast<GlobalVariable>(
              cast<LoadInst>(V)->getPointerOperand()->stripPointerCasts()))))
      return FailAt(V, "a config dict may be another dict");
  for (const Value *V : Iters)
    if (!Made(V, {"dictGetIterator", "dictGetSafeIterator"}) && !Derived(V, InIter))
      return FailAt(V, "a config dict's iterator may be another dict's");
  for (const Value *V : Entries)
    if (!Made(V, {"dictFind", "dictNext"}) && !Derived(V, InEntry))
      return FailAt(V, "a config dict's entry may be another dict's");
  // No other dict carries a config dict's type, which it could rewrite
  // through its own type pointer (A57 M2).
  for (const GlobalVariable *TG : DictTypes)
    if (!TG->isConstant())
      for (const User *U : TG->users())
        if (const auto *CB = dyn_cast<CallBase>(U); CB && !Dicts.contains(CB))
          return Fail(CB, "a dict of a config dict's type " + TG->getName() +
                              " is not a config dict");

  // Comparisons only against null or a value of the same kind: another
  // yields bits of an address (A57 L1).
  auto CmpOk = [&](ArrayRef<std::pair<const ICmpInst *, unsigned>> Cmps,
                   function_ref<bool(const Value *)> In) -> const ICmpInst * {
    for (const auto &[C, No] : Cmps) {
      const Value *Other = C->getOperand(1 - No);
      if (!Nullish(Other) && !In(Other))
        return C;
    }
    return nullptr;
  };
  if (const ICmpInst *C = CmpOk(CapCmps, InCap))
    return Fail(C, "an entry's address is compared with another value");
  if (const ICmpInst *C = CmpOk(HolderCmps, InHolder))
    return Fail(C, "an array of entries' address is compared with another value");
  if (const ICmpInst *C = CmpOk(DictCmps, [&](const Value *X) {
        return InDict(X) || InIter(X) || InEntry(X);
      }))
    return Fail(C, "a config dict, iterator or entry is compared with another "
                   "value");

  // An interface field that may hold a function taking an entry: read only
  // whole, as a pointer, to be called or compared with null, and every call
  // through it passes entries where its targets take them (A57 M1). Its
  // address is nowhere else (ParamOk), so these are all its indirect calls.
  auto TakesEntry = [&](const Function *F) {
    return any_of(F->args(), [&](const Argument &A) { return InCap(&A); });
  };
  SmallDenseSet<int64_t, 8> EntryFnFields;
  for (uint64_t K = 0; K < Count; ++K)
    for (uint64_t O = 0; O + DL.getPointerSize() <= S; O += DL.getPointerSize())
      if (Constant *C = ConstantFoldLoadFromConst(G.getInitializer(), FnPtrTy,
                                                  APInt(64, K * S + O), DL))
        if (const auto *F = dyn_cast<Function>(C->stripPointerCasts());
            F && TakesEntry(F))
          EntryFnFields.insert(O);
  for (const auto &[Addr, Val] : Stores) {
    auto *CV = dyn_cast<Constant>(const_cast<Value *>(Val));
    if (!CV)
      continue; // not a function's address (ParamOk)
    const std::optional<int64_t> SO = Cap.lookup(Addr);
    const uint64_t Size = DL.getTypeStoreSize(Val->getType());
    if (SO && MisalignedFn(CV, Size, uint64_t(Mod(*SO))))
      return FailAt(Addr, "a function is stored into an entry at an offset "
                          "that is not a multiple of the pointer size");
    for (uint64_t O = 0; O + DL.getPointerSize() <= Size; O += DL.getPointerSize())
      if (Constant *C = ConstantFoldLoadFromConst(CV, FnPtrTy, APInt(64, O), DL))
        if (const auto *F = dyn_cast<Function>(C->stripPointerCasts());
            F && TakesEntry(F)) {
          if (!SO)
            return FailAt(Addr, "a function taking an entry is stored at an "
                                "unknown offset");
          EntryFnFields.insert(Mod(*SO + int64_t(O)));
        }
  }
  for (const auto &[LI, Off] : CapLoads) {
    const int64_t Size = DL.getTypeStoreSize(LI->getType());
    for (const int64_t Fo : EntryFnFields) {
      if (Fo + int64_t(DL.getPointerSize()) <= Off || Fo >= Off + Size)
        continue;
      if (Off != Fo || !LI->getType()->isPointerTy())
        return Fail(LI, "an interface field that holds a function taking an "
                        "entry is read in part");
      SmallPtrSet<const Function *, 8> Targets;
      for (const Use &U : LI->uses()) {
        const User *Usr = U.getUser();
        if (const auto *C = dyn_cast<ICmpInst>(Usr);
            C && isa<ConstantPointerNull>(C->getOperand(1 - U.getOperandNo())))
          continue;
        const auto *CB = dyn_cast<CallBase>(Usr);
        if (!CB || !CB->isCallee(&U))
          return Fail(LI, "a function taking an entry leaves an interface field "
                          "other than to be called");
        if (Targets.empty())
          if (const char *Bad = FieldTargets(Fo, Targets))
            return Fail(CB, Bad);
        for (const Function *F : Targets)
          if (F->getFunctionType() == CB->getFunctionType())
            for (const Argument &A : F->args())
              if (InCap(&A) && !Nullish(CB->getArgOperand(A.getArgNo())) &&
                  !InCap(CB->getArgOperand(A.getArgNo())))
                return Fail(CB, "an interface function that takes an entry, " +
                                    F->getName() +
                                    ", is called with something else");
      }
    }
  }

  // An entry made in memory the unit allocates and not written whole before
  // its first other use (A57b N1; Redis's addModule*Config build one in place
  // and write only their own variant of the data union) must have every byte
  // written there that a load which may see it reads; and it is never copied.
  // A load may see it when the pointer it reads through may come from it, from
  // any entry (read back from a dict or an array of entries, or a call's
  // result), or from an interface call that loaded its callee from the same
  // entry's own field (self-dispatch) when that callee is one this entry was
  // given. Each entry-taking parameter's sources: objects (the table, an
  // allocation of the unit), nullptr (any entry), or a function (self-dispatch
  // to it), closed over the direct calls and the interface calls.
  using Sources = SmallPtrSet<const Value *, 4>;
  DenseMap<const Argument *, Sources> Src;
  auto SourcesOf = [&](const Value *V0, Sources &Out) {
    SmallVector<const Value *, 8> W{V0};
    SmallPtrSet<const Value *, 16> Seen;
    while (!W.empty()) {
      const Value *X = W.pop_back_val();
      if (!Seen.insert(X).second || isa<ConstantPointerNull>(X))
        continue;
      if (X == &G || OwnMemory(X)) {
        Out.insert(X);
        continue;
      }
      if (const auto *A = dyn_cast<Argument>(X)) {
        if (auto It = Src.find(A); It != Src.end())
          Out.insert(It->second.begin(), It->second.end());
        continue;
      }
      if (const auto *GEP = dyn_cast<GEPOperator>(X)) {
        W.push_back(GEP->getPointerOperand());
        continue;
      }
      if (isa<BitCastInst>(X) || isa<AddrSpaceCastInst>(X) || isa<FreezeInst>(X)) {
        W.push_back(cast<Instruction>(X)->getOperand(0));
        continue;
      }
      if (const auto *CE = dyn_cast<ConstantExpr>(X); CE && CE->isCast()) {
        W.push_back(CE->getOperand(0));
        continue;
      }
      if (const auto *Phi = dyn_cast<PHINode>(X)) {
        for (const Value *In : Phi->incoming_values())
          W.push_back(In);
        continue;
      }
      if (const auto *Sel = dyn_cast<SelectInst>(X)) {
        W.push_back(Sel->getTrueValue());
        W.push_back(Sel->getFalseValue());
        continue;
      }
      Out.insert(nullptr);
    }
  };
  // Whether the callee loaded through Ptr is a field of the entry Arg starts.
  auto SameEntry = [&](const Value *Ptr, const Value *Arg) {
    const Value *A = Arg->stripPointerCasts();
    APInt Off(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
    const Value *B = Ptr->stripAndAccumulateConstantOffsets(DL, Off, true);
    const auto It = Cap.find(A);
    return B == A && It != Cap.end() && It->second && *It->second == 0 &&
           Off.getSExtValue() >= 0 && Off.getSExtValue() < int64_t(S);
  };
  SmallVector<std::pair<const Argument *, const Value *>, 32> Direct;
  SmallVector<std::tuple<const Argument *, const Value *, bool>, 16> ViaField;
  for (const auto &KV : Cap)
    if (const auto *A = dyn_cast<Argument>(KV.first))
      for (const Use &U : A->getParent()->uses())
        if (const auto *Call = dyn_cast<CallBase>(U.getUser());
            Call && Call->isCallee(&U) && A->getArgNo() < Call->arg_size())
          Direct.push_back({A, Call->getArgOperand(A->getArgNo())});
  for (const auto &[CB, No] : Indirect) {
    const auto *L = cast<LoadInst>(CB->getCalledOperand()->stripPointerCasts());
    SmallPtrSet<const Function *, 8> Targets;
    if (FieldTargets(Mod(*Cap.lookup(L->getPointerOperand())), Targets))
      return Fail(CB, "an entry's interface field may hold something other "
                      "than a function");
    const Value *Arg = CB->getArgOperand(No);
    const bool Self = SameEntry(L->getPointerOperand(), Arg);
    for (const Function *F : Targets)
      if (F->getFunctionType() == CB->getFunctionType() && No < F->arg_size())
        ViaField.push_back({F->getArg(No), Arg, Self});
  }
  for (bool Grew = true; Grew;) {
    Grew = false;
    auto Add = [&](const Argument *A, const Sources &From) {
      for (const Value *X : From)
        Grew |= Src[A].insert(X).second;
    };
    for (const auto &[A, Arg] : Direct) {
      Sources From;
      SourcesOf(Arg, From);
      Add(A, From);
    }
    for (const auto &[A, Arg, Self] : ViaField) {
      Sources From;
      if (Self)
        From.insert(A->getParent());
      else
        SourcesOf(Arg, From);
      Add(A, From);
    }
  }
  // The functions a constant holds at pointer-aligned offsets.
  auto FnsIn = [&](const Value *Val, SmallPtrSetImpl<const Function *> &Out) {
    auto *CV = dyn_cast<Constant>(const_cast<Value *>(Val));
    if (!CV)
      return;
    for (uint64_t O = 0; O + PS <= DL.getTypeStoreSize(Val->getType()); O += PS)
      if (Constant *C = ConstantFoldLoadFromConst(CV, FnPtrTy, APInt(64, O), DL))
        if (const auto *Fn = dyn_cast<Function>(C->stripPointerCasts()))
          Out.insert(Fn);
  };
  // A test of an entry's tag (Redis's switch on config->type): a switch, or a
  // branch on an equality, of an integer load from the entry a later load
  // reads through, whose edge into that load's block fixes the tag's value
  // there. A tag written only where entries are made (the table's initializer
  // aside) is the value an entry made in place was given; a load so guarded
  // cannot see an entry made with another value there.
  struct Guard {
    int64_t Off;
    uint64_t Size;
    APInt Val;
  };
  // The entry Ptr points into, at an entry's start, and Ptr's offset in it.
  auto EntryBase = [&](const Value *Ptr, int64_t &Off) -> const Value * {
    APInt O(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
    const Value *B = Ptr->stripAndAccumulateConstantOffsets(DL, O, true);
    const auto It = Cap.find(B);
    if (It == Cap.end() || !It->second || *It->second != 0 || O.isNegative() ||
        O.getSExtValue() >= int64_t(S))
      return nullptr;
    Off = O.getSExtValue();
    return B;
  };
  DenseMap<const Function *, std::unique_ptr<DominatorTree>> DTs;
  auto GuardsOf = [&](const LoadInst *L) {
    SmallVector<Guard, 2> Gs;
    int64_t LOff;
    const Value *Base = EntryBase(L->getPointerOperand(), LOff);
    if (!Base)
      return Gs;
    std::unique_ptr<DominatorTree> &DT = DTs[L->getFunction()];
    if (!DT)
      DT = std::make_unique<DominatorTree>(const_cast<Function &>(*L->getFunction()));
    const BasicBlock *BB = L->getParent();
    auto Fact = [&](const Value *Tested, const ConstantInt *K, const BasicBlock *From,
                    const BasicBlock *To) {
      const auto *TL = dyn_cast<LoadInst>(Tested);
      int64_t TOff;
      if (TL && TL->getType()->isIntegerTy() &&
          EntryBase(TL->getPointerOperand(), TOff) == Base &&
          DT->dominates(BasicBlockEdge(From, To), BB))
        Gs.push_back({TOff, DL.getTypeStoreSize(TL->getType()), K->getValue()});
    };
    for (const DomTreeNode *N = DT->getNode(BB); N; N = N->getIDom()) {
      const BasicBlock *D = N->getBlock();
      if (const auto *SW = dyn_cast<SwitchInst>(D->getTerminator())) {
        for (const auto &Case : SW->cases())
          Fact(SW->getCondition(), Case.getCaseValue(), D, Case.getCaseSuccessor());
      } else if (const auto *BI = dyn_cast<BranchInst>(D->getTerminator());
                 BI && BI->isConditional()) {
        const auto *C = dyn_cast<ICmpInst>(BI->getCondition());
        const auto *K = C ? dyn_cast<ConstantInt>(C->getOperand(1)) : nullptr;
        if (K && C->getPredicate() == ICmpInst::ICMP_EQ)
          Fact(C->getOperand(0), K, D, BI->getSuccessor(0));
        if (K && C->getPredicate() == ICmpInst::ICMP_NE)
          Fact(C->getOperand(0), K, D, BI->getSuccessor(1));
      }
    }
    return Gs;
  };
  // Every write where an entry is made, and whether a field is written nowhere
  // else.
  SmallPtrSet<const Instruction *, 32> MadeWrites;
  for (const auto &KV : Cap)
    if (OwnMemory(KV.first))
      for (const Instruction *St : StartsOf(cast<Instruction>(KV.first))) {
        const Prefix P = ScanPrefix(KV.first, St);
        MadeWrites.insert(P.Writes.begin(), P.Writes.end());
      }
  auto TagStable = [&](int64_t Off, uint64_t Size) {
    return none_of(CapStores, [&](const Instruction *W) {
      if (MadeWrites.contains(W))
        return false;
      const Value *Ptr = isa<StoreInst>(W) ? cast<StoreInst>(W)->getPointerOperand()
                                           : cast<MemSetInst>(W)->getDest();
      const std::optional<int64_t> WO = Cap.lookup(Ptr);
      const auto *Len = isa<MemSetInst>(W)
                            ? dyn_cast<ConstantInt>(cast<MemSetInst>(W)->getLength())
                            : nullptr;
      const uint64_t WS =
          isa<StoreInst>(W)
              ? uint64_t(DL.getTypeStoreSize(cast<StoreInst>(W)->getValueOperand()->getType()))
              : (Len ? Len->getZExtValue() : S);
      return !WO || (Mod(*WO) < Off + int64_t(Size) && Off < Mod(*WO) + int64_t(WS));
    });
  };
  for (const auto &KV : Cap) {
    const Value *V = KV.first;
    if (!OwnMemory(V))
      continue;
    // One entry, at the memory's start (A57c N1a), unless zeroed.
    bool Zeroed;
    const std::optional<uint64_t> Size = AllocSize(cast<Instruction>(V), Zeroed);
    if (!Zeroed && (!KV.second || *KV.second != 0 || !Size || *Size != S))
      return FailAt(V, "an entry is made in memory the unit allocates that is "
                       "not one entry from its start");
    if (WrittenWhole(V, S))
      continue;
    // The functions it may hold: every one stored through a pointer that may
    // be it.
    SmallPtrSet<const Function *, 8> Fns;
    for (const auto &[Addr, Val] : Stores) {
      Sources At;
      SourcesOf(Addr, At);
      if (any_of(At, [&](const Value *X) { return !X || X == V || isa<Function>(X); }))
        FnsIn(Val, Fns);
    }
    auto MaySee = [&](const Value *Ptr) {
      Sources From;
      SourcesOf(Ptr, From);
      return any_of(From, [&](const Value *X) {
        if (const auto *Fn = dyn_cast_or_null<Function>(X))
          return Fns.contains(Fn);
        return !X || X == V;
      });
    };
    for (const auto &[LI, Off] : CapLoads) {
      if (!MaySee(LI->getPointerOperand()))
        continue;
      const int64_t Hi = Off + int64_t(DL.getTypeStoreSize(LI->getType()));
      const SmallVector<Guard, 2> Gs = GuardsOf(LI);
      for (const Instruction *St : StartsOf(cast<Instruction>(V))) {
        const Prefix P = ScanPrefix(V, St);
        if (any_of(Gs, [&](const Guard &Gd) {
              const auto It = P.Consts.find(Gd.Off);
              return It != P.Consts.end() && It->second.first == Gd.Size &&
                     !APInt::isSameValue(It->second.second, Gd.Val) &&
                     TagStable(Gd.Off, Gd.Size);
            }))
          continue; // guarded by a tag this entry was not given
        if (!P.covers(Off, Hi))
          return FailAt(V, "an entry may be read from memory the unit "
                           "allocates before anything writes it (bytes " +
                               Twine(Off) + ".." + Twine(Hi) + ", read in " +
                               LI->getFunction()->getName() + ")");
      }
    }
    for (const MemTransferInst *MT : CopySrcs)
      if (MaySee(MT->getSource()))
        return Fail(MT, "an entry written only in part may be copied");
  }
  return true;
}

PreservedAnalyses PhaseSummaryPass::run(Module &M, ModuleAnalysisManager &) {
  // On the linked program (-tsan-whole-program): the extern globals whose
  // every use, in every unit, phaseAdmissible accepts. A static one is decided
  // by its own unit (its name may have been renamed by the link).
  if (!TsanWholeProgram)
    return PreservedAnalyses::all();
  if (ClPhaseDeriveReport) {
    ThreadSanitizer TS;
    for (const std::string &L : TS.phaseDeriveSpec(M))
      outs() << L << "\n";
    return PreservedAnalyses::all();
  }
  // AUTO-BIO: the derived lines go into the record, sorted as the record is,
  // with the digest each unit checks; the rest of this pass (the config-table
  // proof) works with the spec they complete.
  std::vector<std::string> DerivedLines;
  std::optional<PhaseSpec> Full;
  // A derived config table must be proved, never rest on CFG-TABLE (A60 M1,
  // A60b C1): the derivation drops one it cannot prove, and the units refuse a
  // table without the record's proof line.
  if (ClPhaseDerive && !ClPhaseConfigTableProof)
    report_fatal_error("tsan phase guard: -tsan-phase-derive needs "
                       "-tsan-phase-config-table-proof",
                       /*gen_crash_diag=*/false);
  if (ClPhaseDerive && phaseSpec() && phaseSpec()->Error.empty()) {
    ThreadSanitizer TS;
    std::vector<std::string> Derived;
    // A derivation that did not settle, or whose final spec a check it runs
    // refuses, writes no digest: every unit then refuses (A60 M2, L4).
    bool Failed = false;
    for (const std::string &L : TS.phaseDeriveSpec(M)) {
      if (StringRef(L).starts_with("# error: ")) {
        errs() << "warning: tsan phase guard: no derived spec: " << L.substr(9)
               << "\n";
        Failed = true;
      }
      if (!StringRef(L).starts_with("#"))
        Derived.push_back(L);
    }
    llvm::sort(Derived);
    std::string Text;
    for (const std::string &L : Derived) {
      DerivedLines.push_back("phase-derived " + L);
      Text += L + "\n";
    }
    auto Buf = MemoryBuffer::getFile(ClPhaseGuardSpec);
    if (!Failed) {
      DerivedLines.push_back("phase-derived-spec " + utohexstr(xxh3_64bits(Text)));
      DerivedLines.push_back("phase-derived-base " +
                             utohexstr(xxh3_64bits(Buf ? (*Buf)->getBuffer() : StringRef())));
    }
    Full = phaseParseSpecText((Buf ? (*Buf)->getBuffer().str() : std::string()) +
                              "\n" + Text);
    if (!Full->Error.empty())
      report_fatal_error("tsan phase guard: the derived spec does not parse: " +
                             Twine(Full->Error),
                         /*gen_crash_diag=*/false);
    PhaseSpecOverride = &*Full;
  }
  auto ClearOverride = make_scope_exit([&] { PhaseSpecOverride = nullptr; });
  if (ClPhasePrintProgramDigest) {
    outs() << phaseProgramSum(M) << "\n";
    return PreservedAnalyses::all();
  }
  std::vector<std::string> Lines;
  for (const GlobalVariable &G : M.globals())
    if (!G.isDeclaration() && !G.hasLocalLinkage() && !G.isConstant() &&
        !isNamedOutsideProgram(G))
      if (std::optional<unsigned> K = phaseAdmissible(G))
        Lines.push_back((G.getName() + " " + Twine(*K)).str());
  // CFG-TABLE, checked (phaseProveConfigTable): a line per config table the
  // check proves. One it cannot prove is reported and left out, and its module
  // rests on the premise, or refuses under -tsan-phase-config-table-proof.
  if (const PhaseSpec *Spec = phaseSpec(); Spec && Spec->Error.empty())
    for (const auto &T : Spec->ConfigTables) {
      GlobalVariable *G = M.getGlobalVariable(T.getKey(), true);
      const auto F = phaseConfigField(M, *Spec, T.getKey());
      std::string Why;
      if (G && F && phaseProveConfigTable(M, *G, F->first, F->second, Why))
        Lines.push_back(phaseConfigProofLine(
            T.getKey(), T.getValue(), F->first, F->second,
            phaseUnitSum(phaseUnitOf(*G)), phaseProgramSum(M)));
      else
        errs() << "warning: tsan phase guard: config-table " << T.getKey()
               << " is not proved over the whole program: "
               << (Why.empty() ? "the table or its field is not found here" : Why)
               << "\n";
    }
  llvm::append_range(Lines, DerivedLines);
  llvm::sort(Lines);
  sys::fs::create_directories(tsanSummaryDir());
  std::ofstream Out(tsanSummaryDir() + "/" + PhaseSummaryFileName);
  if (Out.is_open()) {
    Out << summaryHeader();
    for (const std::string &L : Lines)
      Out << L << "\n";
  }
  return PreservedAnalyses::all();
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
  ThrCache = nullptr;
  SFI = SyncFree;
  CurLOI = LOI;
  Func = &F;
  RevReachCache.clear();
  IrreducibleCache.reset();
  ReturnsTwiceCache.reset();
  Cycles.reset();
  DECoverUsed.clear();
  DEKeepCover.clear();
  PhaseExcl.clear();
  // Latches that need a branch (a startup helper's argument may be null) go in
  // on every return from here, after the function is instrumented.
  auto PhaseLatches = make_scope_exit([&] { phaseInsertCondLatches(); });
  if (const PhaseSpec *Spec = phaseSpec(); Spec && Spec->Error.empty()) {
    for (const auto &[R, All] : Spec->Excluded) {
      std::string Why;
      const PhaseLoc L = resolvePhaseRef(*M, R, Why);
      if (!Why.empty())
        phaseRefuse(*M, Why);
      else if (L.G)
        PhaseExcl.push_back({L, All});
    }
    // A registered object (park atomic, mutex or cond) keeps a quiet thread
    // quiet through its atomic and sync accesses, so the main thread's plain
    // accesses to it keep their checks: it is excluded for every access.
    PhaseMutexLocs.clear();
    auto Register = [&](const PhaseSpec::ObjRef &R, bool IsMutex) {
      std::string Why;
      const PhaseLoc L = resolvePhaseRef(*M, R, Why);
      if (!Why.empty())
        return phaseRefuse(*M, Why);
      if (!L.G)
        return;
      PhaseExcl.push_back({L, true});
      if (IsMutex)
        PhaseMutexLocs.push_back(L);
    };
    for (const auto &R : Spec->Atomics)
      Register(R, false);
    for (const auto &R : Spec->Mutexes)
      Register(R, true);
    for (const auto &[Cond, Mutex] : Spec->Conds) {
      Register(Cond, false);
      Register(Mutex, true);
    }
    for (const auto &[L, Kind] : phaseAutoAdmitted(*M)) {
      PhaseExcl.push_back({L, true});
      if (Kind == 2)
        PhaseMutexLocs.push_back(L);
    }
    PhaseNoSkipInsts.clear();
    PhaseLsInsts.clear();
    PhaseCondLatches.clear();
    PhaseConfigModule = false;
    for (const auto &T : Spec->ConfigTables)
      if (GlobalVariable *G = M->getGlobalVariable(T.getKey(), true);
          G && !G->isDeclaration())
        PhaseConfigModule = true;
    phaseLockScope(F);
    phaseCheckHelpers(F);
    if (phaseCheckHandler(F))
      phaseAttest(*M, 2, F, phaseProgramHash());
    phaseCheckFrozen(F);
    phaseStartRoutine(F);
    // A function that turns the guard off for good on entry (the watchdog's
    // set-up, a module load).
    if (Spec->LatchFunctions.contains(F.getName()) && !F.isDeclaration()) {
      IRBuilder<> IRB(&*F.getEntryBlock().getFirstInsertionPt());
      IRB.CreateCall(
          phaseEntry(*M, "__tsan_phase_latch_off", IRB.getVoidTy()));
    }
  }
  DERemovedByDom.clear();
  NoAssumedFiniteCounts.clear();
  VerifiedHoistedShadow.clear();
  VerifiedHoistedBits.clear();
  SingleAtEntry = nullptr;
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
  LoObjGuards.clear();
  LoObjGuardOf.clear();

  // This is required to prevent instrumenting call to __tsan_init from within
  // the module constructor.
  if (F.getName() == kTsanModuleCtorName ||
      F.getName() == kTsanLoObjCtorName ||
      F.getName() == kTsanLoObjPrivateCtorName ||
      F.getMetadata("tsan.phase.ctor"))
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
  SmallVector<CallInst*, 8> EvConfInterceptCalls;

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
            // -tsan-evconf-intercept's candidates; IsInterc is left as it
            // was, so that the flag changes nothing else in the function.
            if (ClEvConfIntercept && !ClEvConfSpec.empty() &&
                (Callee->getName() == "memchr" ||
                 Callee->getName() == "strlen" ||
                 Callee->getName() == "bcmp" ||
                 Callee->getName() == "memcmp"))
              EvConfInterceptCalls.push_back(CI);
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

  if (ClDEAllPaths && (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom) &&
      !ClLoopGuard && !ClBatchChecks)
    eliminateInstrByAllPaths(AllLoadsAndStores, TLI);

  // After dominance has marked the accesses it covers, before anything below
  // changes the CFG.
  if (ClDEVerified && InlineHitTestTarget && LI && SanitizeFunction &&
      ClInstrumentMemoryAccesses &&
      (ClDEVerifiedWide || ClDEVerifiedWideCensus))
    placeWideTests(AllLoadsAndStores, TLI, *LI);

  // After DE, whose removals are final, and on the original CFG.
  if (!ClLoObjSpec.empty() && ClInstrumentMemoryAccesses && SanitizeFunction &&
      !ClBatchChecks)
    planLoObj(F, AllLoadsAndStores, TLI, DT, LI, SE);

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

  // Only in a function TSan instruments: one that is not may run before its
  // thread's state is set up (placeholder->current still null), and it is
  // not checked anyway.
  EAToggledCalls.clear();
  if (SanitizeFunction)
    for (CallInst *CI : InterceptedCalls)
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
            if (evconfMayLend(I))
              It->second = false;
      return It->second;
    };
    // EVCONF-FIELDS in this function: a function that holds a member's code
    // guards no owner-read (A58 M2).
    const bool FieldsHere = evconfFieldsOn() && MI.ForeignKnown &&
                            !evconfHoldsForeign(F, MI.Foreign);
    // EVCONF-ARGS: a covered-arg clone that may set the latch nowhere reads
    // its guard once, ahead of its entry block's first instruction that
    // touches no memory and is neither a call nor a terminator: one that no
    // later step replaces, and that dominates every access after it. An access
    // ahead of it reads its own guard. The point is never an access, whose own
    // guard may be read under another guard's branch.
    Instruction *EntryPoint = nullptr;
    if (evconfCloneArg(F) &&
        (ClEvConfArgsUnsoundEntry ||
         none_of(instructions(F),
                 [](const Instruction &I) { return evconfMayLend(I); })))
      for (Instruction &I : make_range(
               F.getEntryBlock().getFirstNonPHIOrDbgOrAlloca(),
               F.getEntryBlock().end()))
        if (!I.mayReadOrWriteMemory() && !isa<CallBase>(I) &&
            !I.isTerminator()) {
          EntryPoint = &I;
          break;
        }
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
      // EVCONF-FIELDS: a read of an owner-reads field outside the foreign set
      // takes the same guard as a covered access; a write, or a read
      // compounded into one, does not.
      const bool OwnerRead =
          FieldsHere && isa<LoadInst>(II.Inst) && !II.isWriteOperation() &&
          evconfOwnerRead(*cast<LoadInst>(II.Inst), S, MI.Foreign);
      if (!OwnerRead && !evconfCovered(Ptr, S, MI.Args, Visited))
        continue;
      if (OwnerRead)
        NumEvConfOwnerReads++;
      const bool AtEntry =
          EntryPoint && !(II.Inst->getParent() == EntryPoint->getParent() &&
                          II.Inst->comesBefore(EntryPoint));
      Instruction *Point = AtEntry ? EntryPoint : II.Inst;
      for (const Loop *L =
               AtEntry ? nullptr : Loops->getLoopFor(II.Inst->getParent());
           L; L = L->getParentLoop()) {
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

  // After EVCONF's planning, which reads the loops of the original CFG:
  // -tsan-evconf-ranges splits a covered intrinsic's block (A46 M1), and the
  // intrinsic itself, a call that may write, keeps a loop that holds it from
  // counting as call-free.
  if (ClInstrumentMemIntrinsics && SanitizeFunction) {
    MemIntrinToggle.clear();
    for (Instruction *Inst : MemIntrinCalls)
      MemIntrinToggle[Inst] = memIntrinsicToggleOK(Inst, TLI, EAIGlobal);
    for (auto *Inst : MemIntrinCalls) {
      Res |= instrumentMemIntrinsic(Inst, TLI, EAIGlobal);
    }
    MemIntrinToggle.clear();
  }
  // -tsan-evconf-intercept, also after EVCONF's planning (the guard splits the
  // call's block), on the calls EA's toggle did not take.
  if (ClEvConfIntercept && !ClEvConfSpec.empty() && SanitizeFunction)
    for (CallInst *CI : EvConfInterceptCalls)
      if (!EAToggledCalls.contains(CI))
        Res |= evconfGuardCall(CI, TLI);

  // Every planning step above ran on the original CFG; the tests split it.
  emitLoObjGuards(F, AllLoadsAndStores);

  // -tsan-fe-sink-census: the accesses as weak handles, before instrumenting
  // them splits their blocks.
  SmallVector<WeakTrackingVH, 16> CensusAccesses;
  SmallVector<bool, 16> CensusInEntry;
  if (ClFESinkCensus)
    for (const auto &II : AllLoadsAndStores) {
      CensusAccesses.push_back(II.Inst);
      CensusInEntry.push_back(II.Inst->getParent() == &F.getEntryBlock());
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
    phaseHoistSingle(F, AllLoadsAndStores);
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
    phaseHoistCleanup();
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

  if (ClFESinkCensus && (Res || HasCalls))
    feSinkCensus(F, CensusAccesses, CensusInEntry);

  // Instrument function entry/exit points if there were instrumented accesses.
  const bool SkipEntryExit =
      ClStcSkipFuncEntryExit && ClUseSingleThreadedAnalysis &&
      (STI != nullptr) && STI->isSingleThreaded(&F);
  if ((Res || HasCalls) && ClInstrumentFuncEntryExit && !SkipEntryExit) {
    // A function larger than -tsan-inline-func-entry-exit-max-insts keeps the
    // calls: there they are a small share of its cost.
    bool InlineHere =
        InlineFuncEntryExitTarget &&
        (!ClInlineFuncEntryExitMaxInsts ||
         OriginalInsts <= ClInlineFuncEntryExitMaxInsts);
    // -tsan-inline-hot-list: a function runs often enough to repay its inline
    // entry and exit if a listed access lies in it, its own or inlined.
    if (InlineHere && ClInlineHotListScope == HotListScope::All)
      if (const HotList *HL = getHotList();
          HL && none_of(instructions(F), [&](const Instruction &I) {
            return HL->contains(I.getDebugLoc().get());
          })) {
        InlineHere = false;
        NumHotListColdFunctions++;
      }
    // -tsan-fe-sink: the entry before the first event point on each path, the
    // exits only where it happened; -1 keeps the placement below.
    if (ClFESink && !functionCallsReturnsTwice(F)) {
      const int Sunk = sinkFuncEntryExit(F, InlineHere);
      if (Sunk >= 0) {
        finishThrCache(F);
        return true;
      }
    }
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
  finishThrCache(F);
  return Res;
}

/// The ThreadState pointer, placeholder->current (byte 40 of the thread's
/// __tsan_thread_placeholder).
Value *ThreadSanitizer::emitThrLoad(IRBuilder<> &IRB, bool Volatile) {
  Value *TP = IRB.CreateThreadLocalAddress(
      threadPlaceholder(*IRB.GetInsertBlock()->getModule()));
  LoadInst *L = IRB.CreateAlignedLoad(
      IRB.getPtrTy(), IRB.CreateConstInBoundsGEP1_64(IRB.getInt8Ty(), TP, 40),
      Align(8), Volatile, "tsan.thr");
  L->setMetadata(LLVMContext::MD_nosanitize,
                 MDNode::get(IRB.getContext(), {}));
  return L;
}

/// -tsan-phase-hoist-front: the single bit (bit 30 of the fast state, the
/// copy of dynstc_single || phase_skip) changes only inside runtime calls the
/// thread makes: its acquires and releases, thread creation and joins (A43 Q8,
/// redis-phase-guard.md 3). So it is read at the function's entry and right
/// after each call and each atomic operation (which becomes a runtime call),
/// and every access takes the value read last before it, through phis where
/// paths meet (SSAUpdater, on the CFG before any check splits a block). A
/// read placed at any point is correct by itself: it reads the current state.
/// A synchronous signal's handler runs at a faulting instruction, not in a
/// call; a release it makes on the main thread changes the bit there, and the
/// accesses up to the next call keep the stale value (the runtime's handler
/// entry deals with that case).
void ThreadSanitizer::phaseHoistSingle(Function &F,
                                       ArrayRef<InstructionInfo> Accesses) {
  PhaseSingleAt.clear();
  PhaseSingleInserted.clear();
  if (!ClPhaseHoistFront || !ClInlineHitTest ||
      ClInlineHitTestSkipSingle != SkipSingle::Fs || Accesses.empty())
    return;
  // Every call except an intrinsic may enter the runtime and change the bit.
  // Of the intrinsics, __builtin_setjmp's (llvm.eh.sjlj.setjmp, no
  // returns_twice attribute) resumes after a __builtin_longjmp from a callee
  // that may have released (A47b M1), and a memory intrinsic becomes a
  // __tsan_mem* call, which may run a pending signal's handler on exit.
  auto MayChange = [](const Instruction &I) {
    if (const auto *II = dyn_cast<IntrinsicInst>(&I))
      return II->getIntrinsicID() == Intrinsic::eh_sjlj_setjmp ||
             isa<MemIntrinsic>(II);
    if (isa<CallBase>(I))
      return true;
    return I.isAtomic();
  };
  auto *NoSanitize = MDNode::get(F.getContext(), {});
  auto Read = [&](BasicBlock::iterator IP) {
    IRBuilder<> B(IP->getParent(), IP);
    Value *Thr = emitThrLoad(B, /*Volatile=*/false);
    PhaseSingleInserted.push_back(cast<Instruction>(Thr));
    LoadInst *FS = B.CreateLoad(B.getInt32Ty(), Thr, "tsan.fs.h");
    FS->setMetadata(LLVMContext::MD_nosanitize, NoSanitize);
    PhaseSingleInserted.push_back(FS);
    auto *S = cast<Instruction>(
        B.CreateAnd(FS, ConstantInt::get(B.getInt32Ty(), 0x40000000),
                    "tsan.single.h"));
    PhaseSingleInserted.push_back(S);
    return S;
  };
  // The reads, in program order per block.
  DenseMap<BasicBlock *, SmallVector<Instruction *, 4>> Reads;
  {
    BasicBlock &Entry = F.getEntryBlock();
    BasicBlock::iterator IP = Entry.getFirstNonPHIIt();
    while (isa<AllocaInst>(*IP) || isa<DbgInfoIntrinsic>(*IP))
      ++IP;
    Reads[&Entry].push_back(Read(IP));
  }
  SmallVector<Instruction *, 32> Changers;
  for (BasicBlock &BB : F)
    for (Instruction &I : BB)
      if (MayChange(I))
        Changers.push_back(&I);
  for (Instruction *I : Changers) {
    // Only a return may follow a musttail call (the verifier rejects anything
    // else), and nothing after it in this function reads the bit.
    if (auto *CI = dyn_cast<CallInst>(I); CI && CI->isMustTailCall())
      continue;
    if (!I->isTerminator()) {
      Reads[I->getParent()].push_back(Read(std::next(I->getIterator())));
      continue;
    }
    // An invoke or callbr: a read at the top of each successor.
    for (BasicBlock *Succ : successors(I))
      Reads[Succ].insert(Reads[Succ].begin(),
                         Read(Succ->getFirstInsertionPt()));
  }
  SmallVector<PHINode *, 8> Phis;
  SSAUpdater SSA(&Phis);
  SSA.Initialize(Type::getInt32Ty(F.getContext()), "tsan.single.h");
  for (auto &[BB, Rs] : Reads) {
    llvm::sort(Rs, [](Instruction *A, Instruction *B) { return A->comesBefore(B); });
    SSA.AddAvailableValue(BB, Rs.back());
  }
  for (const InstructionInfo &II : Accesses) {
    Instruction *A = II.Inst;
    Value *V = nullptr;
    if (auto It = Reads.find(A->getParent()); It != Reads.end())
      for (Instruction *R : It->second)
        if (R->comesBefore(A))
          V = R;
    PhaseSingleAt[A] = V ? V : SSA.GetValueInMiddleOfBlock(A->getParent());
  }
  PhaseSingleInserted.append(Phis.begin(), Phis.end());
}

/// The reads and phis no front test took.
void ThreadSanitizer::phaseHoistCleanup() {
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (Instruction *&I : PhaseSingleInserted)
      if (I && I->use_empty()) {
        I->eraseFromParent();
        I = nullptr;
        Changed = true;
      }
  }
  PhaseSingleInserted.clear();
  PhaseSingleAt.clear();
}

/// -tsan-inline-thr-cse: the function's ThreadState from one slot, loaded at
/// the top of the entry block and reloaded by finishThrCache after each call
/// that may change it. Only a fiber switch changes placeholder->current
/// (__tsan_switch_to_fiber, reachable from any call but the instrumentation's
/// own entries), so the slot holds the value a load at the use would give.
Value *ThreadSanitizer::loadThr(IRBuilder<> &IRB, bool Volatile) {
  if (!ClInlineThrCSE)
    return emitThrLoad(IRB, Volatile);
  if (!ThrCache) {
    BasicBlock &EntryBB = IRB.GetInsertBlock()->getParent()->getEntryBlock();
    BasicBlock::iterator IP = EntryBB.getFirstNonPHIIt();
    while (isa<AllocaInst>(*IP) || isa<DbgInfoIntrinsic>(*IP))
      ++IP;
    IRBuilder<> EB(&*IP);
    ThrCache = EB.CreateAlloca(IRB.getPtrTy(), nullptr, "tsan.thr.cache");
    EB.CreateStore(emitThrLoad(EB, /*Volatile=*/false), ThrCache);
  }
  LoadInst *L = IRB.CreateLoad(IRB.getPtrTy(), ThrCache, "tsan.thr");
  L->setMetadata(LLVMContext::MD_nosanitize,
                 MDNode::get(IRB.getContext(), {}));
  return L;
}

void ThreadSanitizer::finishThrCache(Function &F) {
  if (!ThrCache)
    return;
  // The instrumentation's own entries never switch fibers; every other call
  // may (the fiber API itself is __tsan_switch_to_fiber).
  auto IsOwnEntry = [](const Function *Callee) {
    if (!Callee)
      return false;
    const StringRef N = Callee->getName();
    for (const char *P :
         {"__tsan_read", "__tsan_write", "__tsan_unaligned_read",
          "__tsan_unaligned_write", "__tsan_func_entry", "__tsan_func_exit",
          "__tsan_atomic", "__tsan_vptr_", "__tsan_memcpy", "__tsan_memset",
          "__tsan_memmove", "__tsan_check_batch"})
      if (N.starts_with(P))
        return true;
    return false;
  };
  SmallVector<CallBase *, 16> Calls;
  for (BasicBlock &BB : F)
    for (Instruction &I : BB)
      if (auto *CB = dyn_cast<CallBase>(&I)) {
        if (CB->isInlineAsm())
          continue;
        const Function *Callee = CB->getCalledFunction();
        if (Callee && (Callee->isIntrinsic() || IsOwnEntry(Callee)))
          continue;
        Calls.push_back(CB);
      }
  auto Reload = [&](BasicBlock::iterator IP) {
    IRBuilder<> B(IP->getParent(), IP);
    B.CreateStore(emitThrLoad(B, /*Volatile=*/false), ThrCache);
  };
  for (CallBase *CB : Calls) {
    if (auto *CI = dyn_cast<CallInst>(CB)) {
      if (!CI->isMustTailCall())  // a return follows it
        Reload(std::next(CI->getIterator()));
    } else if (auto *II = dyn_cast<InvokeInst>(CB)) {
      BasicBlock *Normal = II->getNormalDest();
      if (!Normal->getSinglePredecessor())
        Normal = SplitEdge(II->getParent(), Normal);
      Reload(Normal->getFirstInsertionPt());
      Reload(II->getUnwindDest()->getFirstInsertionPt());
    } else {
      for (BasicBlock *S : successors(CB->getParent()))
        Reload(S->getFirstInsertionPt());
    }
  }
  DominatorTree DT(F);
  PromoteMemToReg({ThrCache}, DT);
  ThrCache = nullptr;
}

/// -tsan-fe-sink. The frame is needed only at an event point: a call that
/// may record a trace event, report or read the shadow stack, or call code
/// that may (every call but inline assembly and non-memory intrinsics; a
/// callee's frame needs this one beneath it), and an inline test's miss call,
/// whose event and report need it. A flag, false at the start, records the
/// entry: the first event point of each block that some path from the entry
/// reaches without passing an event point gets "if (!entered) { entry;
/// entered = true; }", and every exit (returns, EscapeEnumerator's cleanups)
/// "if (entered) exit". Every path's first event point is therefore preceded
/// by an entry, and every later one on the path finds the frame pushed, so the
/// shadow stack at each event point is the one the entry at the top would
/// give; only trace positions differ (P-EV). A musttail call is not an event
/// point: the exits go before it, as without sinking. Returns -1, keeping the
/// entry at the top, when a reporting call is in the entry block anyway;
/// 0 when no event point exists (no frame is ever needed, none is pushed).
int ThreadSanitizer::sinkFuncEntryExit(Function &F, bool InlineHere) {
  auto IsMiss = [](const Instruction &I) {
    const auto *CB = dyn_cast<CallBase>(&I);
    const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
    return Callee && Callee->getName().starts_with("__tsan_") &&
           Callee->getName().ends_with("_miss2");
  };
  auto IsEvent = [](const Instruction &I) {
    const auto *CB = dyn_cast<CallBase>(&I);
    if (!CB || CB->isInlineAsm())
      return false;
    if (const auto *CI = dyn_cast<CallInst>(CB))
      if (CI->isMustTailCall())
        return false;
    const Function *Callee = CB->getCalledFunction();
    if (Callee && Callee->isIntrinsic())
      return isa<MemIntrinsic>(CB);
    return true;
  };
  DenseMap<const BasicBlock *, Instruction *> FirstEvent;
  for (BasicBlock &BB : F)
    for (Instruction &I : BB)
      if (IsEvent(I))
        FirstEvent.try_emplace(&BB, &I);
  if (FirstEvent.empty()) {
    ++NumFESinkNoFrame;
    return 0;
  }
  BasicBlock &EntryBB = F.getEntryBlock();
  if (const auto It = FirstEvent.find(&EntryBB);
      It != FirstEvent.end() && !IsMiss(*It->second)) {
    ++NumFESinkKeptTop;
    return -1;
  }
  // The blocks some path from the entry reaches without passing an event
  // point, in function order.
  SmallPtrSet<const BasicBlock *, 32> Pre;
  SmallVector<const BasicBlock *, 32> Work{&EntryBB};
  while (!Work.empty()) {
    const BasicBlock *BB = Work.pop_back_val();
    if (!Pre.insert(BB).second || FirstEvent.count(BB))
      continue;
    for (const BasicBlock *Succ : successors(BB))
      Work.push_back(Succ);
  }
  SmallVector<Instruction *, 16> EntryPoints;
  for (BasicBlock &BB : F)
    if (Pre.contains(&BB))
      if (Instruction *E = FirstEvent.lookup(&BB))
        EntryPoints.push_back(E);

  // The flag and the return address at the top, after the entry block's
  // allocas: splitting above them would make them dynamic.
  BasicBlock::iterator IP = EntryBB.getFirstNonPHIIt();
  while (isa<AllocaInst>(*IP) || isa<DbgInfoIntrinsic>(*IP))
    ++IP;
  InstrumentationIRBuilder IRB(&*IP);
  AllocaInst *Entered =
      IRB.CreateAlloca(IRB.getInt1Ty(), nullptr, "tsan.entered");
  IRB.CreateStore(IRB.getFalse(), Entered);
  Value *ReturnAddress = IRB.CreateCall(
      Intrinsic::getDeclaration(F.getParent(), Intrinsic::returnaddress),
      IRB.getInt32(0));

  // The entries, before EscapeEnumerator turns calls that may unwind into
  // invokes (the entry itself is nounwind and stays a call).
  SmallVector<WeakTrackingVH, 8> Entries;
  for (Instruction *E : EntryPoints) {
    InstrumentationIRBuilder B(E);
    // An inline test's miss call enters by itself: *_miss2_fe gets the return
    // address unless the flag says the frame is there, pushes it, and then
    // checks the access from scratch. The test's access word would be stale
    // if the entry's trace event switched trace parts and the part switch
    // re-attached the thread to a new slot, so it cannot be an entry of its
    // own in front of the miss call. A select and one argument, where a
    // guarded entry would be a block, a test and a call.
    if (IsMiss(*E)) {
      auto *Miss = cast<CallInst>(E);
      Function *Callee = Miss->getCalledFunction();
      SmallVector<Type *, 5> Params(Callee->getFunctionType()->params());
      Params.push_back(B.getPtrTy());
      FunctionCallee MissFE = F.getParent()->getOrInsertFunction(
          (Callee->getName() + "_fe").str(),
          FunctionType::get(B.getVoidTy(), Params, /*isVarArg=*/false),
          Callee->getAttributes());
      Value *Was = B.CreateLoad(B.getInt1Ty(), Entered, "tsan.was.entered");
      Value *EntryPC = B.CreateSelect(
          Was, ConstantPointerNull::get(B.getPtrTy()), ReturnAddress,
          "tsan.entry.pc");
      SmallVector<Value *, 5> Args(Miss->args());
      Args.push_back(EntryPC);
      B.CreateCall(MissFE, Args);
      B.CreateStore(B.getTrue(), Entered);
      Miss->eraseFromParent();
      ++NumFESinkMissEntries;
      continue;
    }
    Value *Was = B.CreateLoad(B.getInt1Ty(), Entered, "tsan.was.entered");
    Instruction *Then =
        SplitBlockAndInsertIfThen(B.CreateNot(Was), E, /*Unreachable=*/false);
    InstrumentationIRBuilder TB(Then);
    Entries.push_back(TB.CreateCall(TsanFuncEntry, ReturnAddress));
    TB.CreateStore(TB.getTrue(), Entered);
  }

  // The exits as calls first (rewriting them while EscapeEnumerator walks the
  // function would show it the split blocks again), then each only where the
  // entry happened.
  SmallVector<WeakTrackingVH, 8> Exits;
  EscapeEnumerator EE(F, "tsan_cleanup", ClHandleCxxExceptions);
  while (IRBuilder<> *AtExit = EE.Next()) {
    InstrumentationIRBuilder::ensureDebugInfo(*AtExit, F);
    Exits.push_back(AtExit->CreateCall(TsanFuncExit, {}));
  }
  for (const WeakTrackingVH &V : Exits) {
    auto *Call = dyn_cast_or_null<CallInst>(V);
    if (!Call)
      continue;
    InstrumentationIRBuilder B(Call);
    Value *Was = B.CreateLoad(B.getInt1Ty(), Entered, "tsan.was.entered");
    Instruction *Then = SplitBlockAndInsertIfThen(Was, Call, false);
    Call->moveBefore(Then);
  }

  if (InlineHere) {
    auto Rewrite = [&](Value *V, Value *PC) {
      if (auto *Call = dyn_cast_or_null<CallInst>(V))
        inlineFuncEntryExit(Call, PC);
    };
    for (const WeakTrackingVH &E : Entries)
      Rewrite(E, ReturnAddress);
    auto IsReturnExit = [](Value *V) {
      auto *Call = dyn_cast_or_null<CallInst>(V);
      if (!Call)
        return false;
      // The conditional exit's block ends in a branch to the block that holds
      // the return or the resume.
      const Instruction *T = Call->getParent()->getTerminator();
      const BasicBlock *Next =
          T->getNumSuccessors() == 1 ? T->getSuccessor(0) : nullptr;
      return Next && isa<ReturnInst>(Next->getTerminator());
    };
    SmallVector<Value *, 8> ToInline;
    for (const WeakTrackingVH &X : Exits)
      if (!ClInlineFuncExitColdUnwind || IsReturnExit(X))
        ToInline.push_back(X);
    if (ToInline.size() <= ClInlineFuncExitMax)
      for (Value *X : ToInline)
        Rewrite(X, nullptr);
  }

  DominatorTree DT(F);
  PromoteMemToReg({Entered}, DT);
  ++NumFESinkFunctions;
  NumFESinkEntries += EntryPoints.size();
  return EntryPoints.size();
}

/// -tsan-fe-sink-census (measurement only). After the accesses are
/// instrumented and before the entry and exits are placed, a function's
/// reporting points are its calls that may record a trace event or a report,
/// or call code that may: everything except an inline test's miss call
/// (__tsan_*_miss2, which FE-SINK would precede with a lazy entry), inline
/// assembly and intrinsics other than the memory intrinsics. A function with
/// none is a leaf (FE-LAZY: its frame is needed on a miss path only). Otherwise
/// an access is "pre" when some path from the entry reaches it without passing
/// a reporting point (a sunk entry would not yet have happened there), and
/// "post" when every path passes one.
void ThreadSanitizer::feSinkCensus(Function &F,
                                  ArrayRef<WeakTrackingVH> Accesses,
                                  ArrayRef<bool> InEntryBlock) {
  auto IsReporting = [](const Instruction &I) {
    const auto *CB = dyn_cast<CallBase>(&I);
    if (!CB || CB->isInlineAsm())
      return false;
    const Function *Callee = CB->getCalledFunction();
    if (Callee && Callee->isIntrinsic())
      return isa<MemIntrinsic>(CB);
    if (Callee && Callee->getName().starts_with("__tsan_") &&
        Callee->getName().ends_with("_miss2"))
      return false;
    return true;
  };
  unsigned NMiss = 0, NReport = 0;
  DenseMap<const BasicBlock *, const Instruction *> FirstReport;
  for (BasicBlock &BB : F)
    for (Instruction &I : BB) {
      if (const auto *CB = dyn_cast<CallBase>(&I))
        if (const Function *Callee = CB->getCalledFunction())
          if (Callee->getName().starts_with("__tsan_") &&
              Callee->getName().ends_with("_miss2"))
            ++NMiss;
      if (IsReporting(I)) {
        ++NReport;
        FirstReport.try_emplace(&BB, &I);
      }
    }
  // Blocks some path from the entry reaches without passing a reporting point
  // (it may reach one inside the block itself).
  SmallPtrSet<const BasicBlock *, 32> Pre;
  SmallVector<const BasicBlock *, 32> Work{&F.getEntryBlock()};
  while (!Work.empty()) {
    const BasicBlock *BB = Work.pop_back_val();
    if (!Pre.insert(BB).second || FirstReport.count(BB))
      continue;
    for (const BasicBlock *Succ : successors(BB))
      Work.push_back(Succ);
  }
  const char *Class = !NReport ? "leaf"
                      : FirstReport.count(&F.getEntryBlock()) ? "entry-report"
                                                              : "sinkable";
  errs() << "FESINK\t" << F.getName() << "\t" << Class << "\t" << NMiss << "\t"
         << NReport << "\t" << Accesses.size() << "\n";
  for (size_t K = 0; K < Accesses.size(); ++K) {
    const auto *I = dyn_cast_or_null<Instruction>(Accesses[K]);
    if (!I)
      continue;
    const BasicBlock *BB = I->getParent();
    const char *Region = "post";
    if (!NReport)
      Region = "leaf";
    else if (Pre.contains(BB)) {
      const Instruction *R = FirstReport.lookup(BB);
      Region = (!R || I->comesBefore(R)) ? "pre" : "post";
    }
    const DebugLoc &DLoc = I->getDebugLoc();
    errs() << "FESINKACC\t" << Region << "\t";
    if (DLoc) {
      StringRef File = DLoc->getFilename(), Dir = DLoc->getDirectory();
      if (!File.starts_with("/") && !Dir.empty())
        errs() << Dir << "/";
      errs() << File << ":" << DLoc.getLine() << ":" << DLoc.getCol();
    }
    else
      errs() << "?";
    // An access of the original entry block runs once per call: its count
    // estimates the function's calls.
    errs() << "\t" << F.getName() << "\t"
           << (InEntryBlock[K] ? "entry" : "body") << "\n";
  }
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
  Value *Thr = loadThr(IRB, /*Volatile=*/true);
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

/// The index of the phase object Ptr points into (any copy), if any.
/// The one object of Locs that Ptr must point into, if every underlying
/// object of Ptr (any depth, through phis and selects) is that object.
static std::optional<unsigned> phaseLocOf(const Value *Ptr,
                                          ArrayRef<PhaseLoc> Locs) {
  SmallVector<const Value *, 4> Objs;
  getUnderlyingObjects(Ptr, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
  if (Objs.size() != 1)
    return std::nullopt;
  for (unsigned K = 0; K < Locs.size(); ++K)
    if (Objs.front() == Locs[K].G)
      return K;
  return std::nullopt;
}

static bool phaseLibArgOk(const Value *A,
                          const StringSet<> *AlsoCallees = nullptr);

/// The pointers a call receives: its pointer arguments, and those passed as
/// integers through ptrtoint (prctl takes them so; A47b M2).
static SmallVector<const Value *, 4> phaseCallPtrArgs(const CallBase &CB) {
  SmallVector<const Value *, 4> Ptrs;
  for (const Value *A : CB.args()) {
    if (A->getType()->isPointerTy()) {
      Ptrs.push_back(A);
      continue;
    }
    const Value *V = A;
    while (const auto *C = dyn_cast<CastInst>(V)) {
      if (isa<PtrToIntInst>(C)) {
        Ptrs.push_back(C->getOperand(0));
        break;
      }
      if (!isa<ZExtInst>(C) && !isa<SExtInst>(C) && !isa<TruncInst>(C))
        break;
      V = C->getOperand(0);
    }
    if (const auto *CE = dyn_cast<ConstantExpr>(V);
        CE && CE->getOpcode() == Instruction::PtrToInt)
      Ptrs.push_back(CE->getOperand(0));
  }
  return Ptrs;
}

/// Library calls that hand back a pointer into their first argument: a string
/// search's result, or (the strto* family) the pointer stored in *endptr.
static bool phaseLibcReturnsArg(StringRef Name) {
  static const StringSet<> Search = {"strchr",   "strrchr", "strstr",
                                     "strpbrk",  "memchr",  "strchrnul",
                                     "rawmemchr", "memrchr"};
  return Search.contains(Name);
}
static bool phaseLibcEndPtr(StringRef Name) {
  static const StringSet<> EndPtr = {
      "strtol",           "strtoul",           "strtoll",
      "strtoull",         "__isoc23_strtol",   "__isoc23_strtoul",
      "__isoc23_strtoll", "__isoc23_strtoull", "strtod",
      "strtof"};
  return EndPtr.contains(Name);
}

/// A local whose address does not escape: only this thread can touch it. Also
/// one whose address reaches only accesses and the library calls of
/// phaseLibcOk, which keep no pointer (setcpuaffinity's cpu_set_t goes to
/// sched_setaffinity, declared without nocapture).
static bool phaseStackLocal(const Value *Ptr) {
  const auto *AI = dyn_cast<AllocaInst>(getUnderlyingObject(Ptr));
  return AI && (!PointerMayBeCaptured(AI, /*ReturnCaptures=*/true,
                                      /*StoreCaptures=*/true) ||
                phaseLibArgOk(AI));
}

/// A pointer read from a constant table whose entries name only constant
/// globals: the lookup table SimplifyCFG makes of a switch over string
/// constants (redis_set_thread_title's names). The pass sees a load from
/// @switch.table.*; after RelLookupTableConverter, llvm.load.relative.
static bool phaseConstTablePtr(const Value *O) {
  const Value *TablePtr = nullptr;
  if (const auto *LI = dyn_cast<LoadInst>(O);
      LI && LI->isSimple() && LI->getType()->isPointerTy())
    TablePtr = LI->getPointerOperand();
  else if (const auto *II = dyn_cast<IntrinsicInst>(O);
           II && II->getIntrinsicID() == Intrinsic::load_relative)
    TablePtr = II->getArgOperand(0);
  if (!TablePtr)
    return false;
  const auto *T = dyn_cast<GlobalVariable>(getUnderlyingObject(TablePtr));
  if (!T || !T->isConstant() || !T->hasDefinitiveInitializer())
    return false;
  SmallVector<const Constant *, 16> Work{T->getInitializer()};
  SmallPtrSet<const Constant *, 32> Seen;
  while (!Work.empty()) {
    const Constant *C = Work.pop_back_val();
    if (!Seen.insert(C).second)
      continue;
    if (const auto *GV = dyn_cast<GlobalValue>(C)) {
      if (GV == T)
        continue;
      const auto *G = dyn_cast<GlobalVariable>(GV);
      if (!G || !G->isConstant())
        return false;
      continue;
    }
    for (const Value *Op : C->operands())
      Work.push_back(cast<Constant>(Op));
  }
  return true;
}

/// Memory the C library owns and only its own, uninstrumented code writes:
/// the ctype tables (isdigit through __ctype_b_loc). A read of it cannot race
/// with a write TSan sees. The pointer __ctype_b_loc (or its tolower and
/// toupper twins) returns, or the table pointer loaded through it.
static bool phaseLibcData(const Value *O) {
  auto IsLoc = [](const Value *V) {
    const auto *CB = dyn_cast<CallBase>(V);
    const Function *F = CB ? CB->getCalledFunction() : nullptr;
    return F && (F->getName() == "__ctype_b_loc" ||
                 F->getName() == "__ctype_tolower_loc" ||
                 F->getName() == "__ctype_toupper_loc");
  };
  if (IsLoc(O))
    return true;
  const auto *LI = dyn_cast<LoadInst>(O);
  return LI && IsLoc(getUnderlyingObject(LI->getPointerOperand()));
}

/// Library functions that touch no memory another thread may write, other
/// than reading their arguments' pointees: a parked or starting thread, or a
/// signal handler, may call them.
static bool phaseLibcOk(StringRef Name) {
  static const StringSet<> Ok = {
      "pthread_self", "pthread_setname_np", "pthread_setcancelstate",
      "pthread_setcanceltype", "pthread_sigmask", "sigprocmask", "sigemptyset",
      "sigaddset", "sigdelset", "sigfillset", "getpid", "gettid", "time",
      "sched_setaffinity", "pthread_setaffinity_np", "__errno_location",
      "strlen",
      "strnlen", "strcmp", "strncmp", "strcasecmp", "strncasecmp", "strchr",
      "strrchr", "strstr", "strspn", "strcspn", "memcmp", "memchr", "atoi",
      "atol", "atoll", "strtol", "strtoul", "strtoll", "strtoull",
      "__isoc23_strtol", "__isoc23_strtoul", "__isoc23_strtoll",
      "__isoc23_strtoull", "__ctype_b_loc", "__ctype_tolower_loc",
      "__ctype_toupper_loc", "open", "open64", "close", "write", "fopen", "fopen64", "fclose", "fputs",
      "fprintf", "printf", "fflush", "free"};
  return Ok.contains(Name);
}

/// A pointer a library call may read or write through, which no other thread
/// can touch and M cannot skip an access to (A45b R2): null; constant data
/// (every underlying object a constant global); or this thread's own stack (an
/// alloca whose address reaches only loads, stores, the memory intrinsics and
/// calls of phaseLibcOk, which keep nothing).
static bool phaseLibArgOk(const Value *A, const StringSet<> *AlsoCallees) {
  if (isa<ConstantPointerNull>(A))
    return true;
  SmallVector<const Value *, 4> Objs;
  getUnderlyingObjects(A, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
  if (Objs.empty())
    return false;
  for (const Value *O : Objs) {
    if (phaseConstTablePtr(O))
      continue;
    if (const auto *GV = dyn_cast<GlobalVariable>(O)) {
      if (!GV->isConstant())
        return false;
      continue;
    }
    const auto *AI = dyn_cast<AllocaInst>(O);
    if (!AI)
      return false;
    SmallVector<const Value *, 8> Work{AI};
    SmallPtrSet<const Value *, 16> Seen;
    while (!Work.empty()) {
      const Value *V = Work.pop_back_val();
      if (!Seen.insert(V).second)
        continue;
      for (const Use &U : V->uses()) {
        const User *Usr = U.getUser();
        if (isa<LoadInst>(Usr))
          continue;
        if (const auto *SI = dyn_cast<StoreInst>(Usr)) {
          if (U.getOperandNo() != SI->getPointerOperandIndex())
            return false;
          continue;
        }
        if (isa<GEPOperator>(Usr) || isa<BitCastOperator>(Usr)) {
          Work.push_back(Usr);
          continue;
        }
        if (isa<ICmpInst>(Usr))
          continue;
        if (const auto *CB = dyn_cast<CallBase>(Usr)) {
          const Function *Callee = CB->getCalledFunction();
          if (isa<DbgInfoIntrinsic>(CB) || CB->isLifetimeStartOrEnd() ||
              isa<MemIntrinsic>(CB))
            continue;
          if (Callee && phaseLibcOk(Callee->getName())) {
            // A pointer the call hands back into the buffer is the buffer
            // too, and its uses must keep it as well (A47b H1, ledger shapes
            // 21 and 22).
            if (CB->isArgOperand(&U) && CB->getArgOperandNo(&U) == 0) {
              if (phaseLibcReturnsArg(Callee->getName())) {
                Work.push_back(CB);
                continue;
              }
              if (phaseLibcEndPtr(Callee->getName()) && CB->arg_size() > 1 &&
                  !isa<ConstantPointerNull>(CB->getArgOperand(1))) {
                const auto *Slot = dyn_cast<AllocaInst>(
                    getUnderlyingObject(CB->getArgOperand(1)));
                if (!Slot)
                  return false;
                for (const Use &SU : Slot->uses()) {
                  const User *SUsr = SU.getUser();
                  if (isa<LoadInst>(SUsr)) {
                    Work.push_back(SUsr);
                    continue;
                  }
                  if (const auto *SSI = dyn_cast<StoreInst>(SUsr);
                      SSI && SU.getOperandNo() == SSI->getPointerOperandIndex())
                    continue;
                  if (const auto *SCB = dyn_cast<CallBase>(SUsr);
                      SCB && (SCB->isLifetimeStartOrEnd() ||
                              isa<DbgInfoIntrinsic>(SCB) ||
                              (SCB->getCalledFunction() &&
                               phaseLibcEndPtr(
                                   SCB->getCalledFunction()->getName()) &&
                               SCB->isArgOperand(&SU) &&
                               SCB->getArgOperandNo(&SU) == 1)))
                    continue;
                  return false;
                }
              }
            }
            continue;
          }
          if (Callee && AlsoCallees &&
              AlsoCallees->contains(Callee->getName())) {
            if (CB->getType()->isPointerTy())
              Work.push_back(CB); // it may return the buffer
            continue;
          }
        }
        return false;
      }
    }
  }
  return true;
}

/// Constant data or null only (a startup helper's or a sub-handler's pointer
/// argument, which the callee may keep reading).
static bool phaseConstData(const Value *A) {
  if (isa<ConstantPointerNull>(A))
    return true;
  SmallVector<const Value *, 4> Objs;
  getUnderlyingObjects(A, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
  return !Objs.empty() && llvm::all_of(Objs, [](const Value *O) {
    const auto *GV = dyn_cast<GlobalVariable>(O);
    return (GV && GV->isConstant()) || phaseConstTablePtr(O);
  });
}

/// The element index of an access into a global array G (or the mutex array
/// beside it): the GEP's index, a byte offset scaled back by the element
/// size, or a constant. Null for G itself (element 0). Sets G.
static const Value *phaseElementIndex(const Value *Ptr,
                                      const GlobalVariable *&G,
                                      const DataLayout &DL) {
  G = nullptr;
  Ptr = Ptr->stripPointerCasts();
  if (auto *GV = dyn_cast<GlobalVariable>(Ptr)) {
    G = GV;
    return nullptr;
  }
  auto *GEP = dyn_cast<GEPOperator>(Ptr);
  if (!GEP)
    return nullptr;
  auto *GV = dyn_cast<GlobalVariable>(GEP->getPointerOperand()->stripPointerCasts());
  if (!GV)
    return nullptr;
  G = GV;
  // Only an array has elements: every address into another global is its
  // element 0, however it is spelled (a struct field's index and a byte
  // offset name the same object, A60 H1).
  if (!isa<ArrayType>(GV->getValueType()))
    return nullptr;
  Type *Arr = GV->getValueType();
  Type *Elem = isa<ArrayType>(Arr) ? Arr->getArrayElementType() : Arr;
  const uint64_t ElemSize = DL.getTypeAllocSize(Elem);
  const Value *Idx = nullptr;
  if (GEP->getSourceElementType() == Arr && GEP->getNumIndices() >= 2)
    Idx = GEP->getOperand(2);
  else if (GEP->getNumIndices() >= 1 &&
           GEP->getSourceElementType() == Elem)
    Idx = GEP->getOperand(1);
  else if (GEP->getNumIndices() == 1 &&
           GEP->getSourceElementType()->isIntegerTy(8)) {
    const Value *Off = GEP->getOperand(1);
    if (auto *C = dyn_cast<ConstantInt>(Off))
      return ConstantInt::get(C->getType(), C->getZExtValue() / ElemSize);
    const APInt *K;
    const Value *X;
    using namespace PatternMatch;
    if (match(Off, m_Mul(m_Value(X), m_APInt(K))) && *K == ElemSize)
      Idx = X;
    else if (match(Off, m_Shl(m_Value(X), m_APInt(K))) &&
             (1ULL << K->getZExtValue()) == ElemSize)
      Idx = X;
    else
      return GEP; // an index the check cannot read: matches nothing
  } else
    return GEP;
  // sext/zext of one value index the same element.
  while (auto *Cast = dyn_cast<CastInst>(Idx))
    if (isa<SExtInst>(Cast) || isa<ZExtInst>(Cast) || isa<TruncInst>(Cast))
      Idx = Cast->getOperand(0);
    else
      break;
  return Idx;
}

static bool phaseSameIndex(const Value *A, const Value *B) {
  if (A == B)
    return true;
  auto Val = [](const Value *V) -> std::optional<uint64_t> {
    if (!V)
      return 0;
    if (auto *C = dyn_cast<ConstantInt>(V))
      return C->getZExtValue();
    return std::nullopt;
  };
  const auto VA = Val(A), VB = Val(B);
  return VA && VB && *VA == *VB;
}

/// Two indices that cannot name the same element: both constants, unequal.
static bool phaseDistinctIndex(const Value *A, const Value *B) {
  auto Val = [](const Value *V) -> std::optional<uint64_t> {
    if (!V)
      return 0;
    if (auto *C = dyn_cast<ConstantInt>(V))
      return C->getZExtValue();
    return std::nullopt;
  };
  const auto VA = Val(A), VB = Val(B);
  return VA && VB && *VA != *VB;
}

static bool phaseFreshDefinition(const Function &F, const PhaseSpec &Spec,
                                 SmallPtrSetImpl<const Function *> &Visiting);

/// A call that returns a new allocation: a C allocator, a function with a
/// noalias return (LLVM's "acts like a memory allocation function"), a spec
/// "fresh" function (checked where it is defined), or a static function of
/// this module that passes phaseFreshDefinition.
static bool phaseFreshCall(const Value *V, const PhaseSpec &Spec,
                           SmallPtrSetImpl<const Function *> &Visiting) {
  const auto *CB = dyn_cast<CallBase>(V);
  const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
  if (!Callee)
    return false;
  static const StringSet<> Alloc = {"malloc",  "calloc",  "aligned_alloc",
                                    "memalign", "valloc", "strdup", "strndup"};
  if (Alloc.contains(Callee->getName()) || Spec.Fresh.contains(Callee->getName()) ||
      CB->hasRetAttr(Attribute::NoAlias))
    return true;
  return !Callee->isDeclaration() && Callee->hasLocalLinkage() &&
         phaseFreshDefinition(*Callee, Spec, Visiting);
}

/// Every value F returns is null or a fresh call, and each such allocation
/// reaches only accesses through it, comparisons, free, the allocator's size
/// queries and the return: F keeps no other pointer to what it returns.
static bool phaseFreshDefinition(const Function &F, const PhaseSpec &Spec,
                                 SmallPtrSetImpl<const Function *> &Visiting) {
  // Visiting is the call chain being checked: a cycle fails, a second call to
  // the same allocator does not.
  if (!F.getReturnType()->isPointerTy() || !Visiting.insert(&F).second)
    return false;
  auto Leave = make_scope_exit([&] { Visiting.erase(&F); });
  SmallPtrSet<const Value *, 8> Allocs;
  for (const BasicBlock &BB : F) {
    const auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
    if (!RI)
      continue;
    SmallVector<const Value *, 4> Work{RI->getReturnValue()};
    SmallPtrSet<const Value *, 8> Seen;
    while (!Work.empty()) {
      const Value *V = Work.pop_back_val();
      if (!Seen.insert(V).second || isa<ConstantPointerNull>(V))
        continue;
      if (const auto *PN = dyn_cast<PHINode>(V)) {
        append_range(Work, PN->incoming_values());
        continue;
      }
      if (const auto *Sel = dyn_cast<SelectInst>(V)) {
        Work.push_back(Sel->getTrueValue());
        Work.push_back(Sel->getFalseValue());
        continue;
      }
      if (!phaseFreshCall(V, Spec, Visiting)) {
        if (const auto *CB = dyn_cast<CallBase>(V); PhaseDerive && CB)
          if (const Function *C = CB->getCalledFunction(); C && !C->isDeclaration())
            PhaseDerive->FreshCands.insert(C->getName());
        return false;
      }
      Allocs.insert(V);
    }
  }
  static const StringSet<> Queries = {"free", "malloc_usable_size",
                                      "malloc_size"};
  for (const Value *A : Allocs) {
    SmallVector<const Value *, 8> Work{A};
    SmallPtrSet<const Value *, 16> Seen;
    while (!Work.empty()) {
      const Value *V = Work.pop_back_val();
      if (!Seen.insert(V).second)
        continue;
      for (const Use &U : V->uses()) {
        const User *Usr = U.getUser();
        if (isa<GetElementPtrInst>(Usr) || isa<BitCastInst>(Usr) ||
            isa<PHINode>(Usr) || isa<SelectInst>(Usr)) {
          Work.push_back(Usr);
          continue;
        }
        if (isa<LoadInst>(Usr) || isa<ICmpInst>(Usr) || isa<ReturnInst>(Usr))
          continue;
        if (const auto *SI = dyn_cast<StoreInst>(Usr);
            SI && U.getOperandNo() == SI->getPointerOperandIndex())
          continue;
        if (const auto *CB = dyn_cast<CallBase>(Usr); CB && CB->isArgOperand(&U)) {
          const Function *Callee = CB->getCalledFunction();
          if (isa<MemIntrinsic>(CB) || isa<DbgInfoIntrinsic>(CB) ||
              CB->isLifetimeStartOrEnd() ||
              (Callee && Queries.contains(Callee->getName())))
            continue;
        }
        return false;
      }
    }
  }
  return true;
}

static bool phaseContainsPointer(Type *T) {
  if (T->isPointerTy())
    return true;
  if (auto *AT = dyn_cast<ArrayType>(T))
    return phaseContainsPointer(AT->getElementType());
  if (auto *ST = dyn_cast<StructType>(T))
    return llvm::any_of(ST->elements(), phaseContainsPointer);
  return false;
}

/// One mutex, or an array of them: an element the size of glibc's
/// pthread_mutex_t, so it holds one mutex and the lock scope's element index
/// names one mutex, however the address is spelled (A60 H1). A struct of two
/// mutexes, or a mutex with other members, is refused.
static bool phaseMutexType(Type *T, const DataLayout &DL) {
  if (auto *AT = dyn_cast<ArrayType>(T))
    T = AT->getElementType();
  if (!T->isSized())
    return false;
  const uint64_t Mutex = DL.getPointerSize() == 8 ? 40 : 24;
  return DL.getTypeAllocSize(T).getFixedValue() == Mutex;
}

/// The lock scope (bio's job lists): a global that only its module can touch
/// (static), guarded by the mutex of the same index. A direct access outside
/// that mutex keeps its check in front of the skip. A pointer slot holds null
/// or a fresh allocation, so the slot is the list's only pointer. A pointer
/// loaded from the global (the list header) may be used only inside the
/// mutex: accessed, compared, or passed to a helper that does not capture it;
/// anything else refuses. One level deep: what is loaded through the header
/// (nodes, payloads) is not tracked (redis-phase-guard.md, the stated limit).
void ThreadSanitizer::phaseLockScope(Function &F) {
  const PhaseSpec *Spec = phaseSpec();
  if (Spec->LockScoped.empty() || F.isDeclaration())
    return;
  const DataLayout &DL = M->getDataLayout();
  DenseMap<const GlobalVariable *, const GlobalVariable *> MutexOf;
  for (const auto &E : Spec->LockScoped) {
    GlobalVariable *G = M->getGlobalVariable(E.getKey(), true);
    if (!G)
      continue;
    if (!G->hasLocalLinkage())
      return phaseRefuse(*M, "lock-scoped " + E.getKey() +
                                 " is not static: other modules could touch "
                                 "it");
    GlobalVariable *Mx = M->getGlobalVariable(E.getValue(), true);
    if (!Mx)
      return phaseRefuse(*M, "the mutex " + E.getValue() + " of lock-scoped " +
                                 E.getKey() + " is not in its module");
    if (!phaseMutexType(Mx->getValueType(), M->getDataLayout()))
      return phaseRefuse(*M, "the mutex " + E.getValue() + " of lock-scoped " +
                                 E.getKey() +
                                 " is not one pthread_mutex_t or an array of "
                                 "them");
    if (!Mx->hasLocalLinkage())
      return phaseRefuse(*M, "the mutex " + E.getValue() + " of lock-scoped " +
                                 E.getKey() +
                                 " is not static: other modules could "
                                 "unlock it");
    // Static, but reachable through a named section or module asm (A47b M5).
    const std::string &Asm = phaseModuleAsm(*M);
    for (const GlobalVariable *V : {G, Mx})
      if (V->hasSection() || isReachableOutsideIR(*V, Asm))
        return phaseRefuse(*M, "lock-scoped " + E.getKey() + " or its mutex " +
                                   "is reachable outside this module's IR");
    MutexOf[G] = Mx;
  }
  if (MutexOf.empty())
    return;
  bool Uses = false;
  for (Instruction &I : instructions(F))
    for (const Value *Op : I.operands())
      if (auto *G = dyn_cast<GlobalVariable>(getUnderlyingObject(Op)))
        Uses |= MutexOf.count(G) > 0;
  if (!Uses)
    return;

  // The mutexes held: a must set of (mutex array, index) over a function's
  // locks, unlocks and cond waits. A lock is assumed taken: each mutex must be
  // a default one (zero initializer, null attributes), so a second lock by
  // its owner blocks instead of returning without it (an error-checking one).
  using Lock = std::pair<const GlobalVariable *, const Value *>;
  using LockSet = SmallVector<Lock, 2>;
  SmallPtrSet<const GlobalVariable *, 4> Mutexes;
  for (const auto &[_, Mx] : MutexOf)
    Mutexes.insert(Mx);
  auto IsMutex = [&](const GlobalVariable *G) { return Mutexes.count(G) > 0; };
  for (const GlobalVariable *Mx : Mutexes) {
    bool Default = Mx->hasInitializer() && Mx->getInitializer()->isNullValue();
    SmallVector<const Value *, 8> Work{Mx};
    SmallPtrSet<const Value *, 16> SeenV;
    while (!Work.empty() && Default) {
      const Value *V = Work.pop_back_val();
      if (!SeenV.insert(V).second)
        continue;
      for (const User *U : V->users()) {
        if (isa<GEPOperator>(U) || isa<BitCastOperator>(U))
          Work.push_back(U);
        else if (const auto *CB = dyn_cast<CallBase>(U);
                 CB && CB->getCalledFunction() &&
                 CB->getCalledFunction()->getName() == "pthread_mutex_init" &&
                 CB->arg_size() == 2 && !isa<ConstantPointerNull>(CB->getArgOperand(1)))
          Default = false;
      }
    }
    if (!Default)
      return phaseRefuse(*M, "the mutex " + Mx->getName() +
                                 " of a lock-scoped global is not a default "
                                 "mutex");
  }
  // Applies I if it is a lock, an unlock or a cond wait, and says which.
  enum class Sync { None, Lock, Unlock, Wait };
  auto Locking = [&](Instruction &I, LockSet &Held) {
    auto *CB = dyn_cast<CallBase>(&I);
    const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
    const StringRef Name = Callee ? Callee->getName() : "";
    if (Name == "pthread_cond_wait")
      return Sync::Wait; // released and taken again: held after as before
    if ((Name != "pthread_mutex_lock" && Name != "pthread_mutex_unlock") ||
        CB->arg_size() != 1)
      return Sync::None;
    const GlobalVariable *G;
    const Value *Idx = phaseElementIndex(CB->getArgOperand(0), G, DL);
    if (Name == "pthread_mutex_unlock") {
      if (!G)
        Held.clear(); // through a pointer it cannot resolve
      else if (IsMutex(G))
        // Another index value may name the same element at run time.
        llvm::erase_if(Held, [&](const Lock &L) {
          return L.first == G && !phaseDistinctIndex(L.second, Idx);
        });
      return Sync::Unlock;
    }
    if (G && IsMutex(G)) {
      llvm::erase_if(Held, [&](const Lock &L) {
        return L.first == G && phaseSameIndex(L.second, Idx);
      });
      Held.push_back({G, Idx});
    }
    return Sync::Lock;
  };
  using LockSets = DenseMap<const BasicBlock *, std::optional<LockSet>>;
  auto InOf = [](const LockSets &Out, const BasicBlock *BB) {
    if (BB->isEntryBlock())
      return LockSet();
    std::optional<LockSet> In;
    for (const BasicBlock *P : predecessors(BB)) {
      const auto It = Out.find(P);
      if (It == Out.end() || !It->second)
        continue; // not reached yet: no constraint
      if (!In) {
        In = *It->second;
        continue;
      }
      llvm::erase_if(*In, [&](const Lock &L) {
        return !llvm::any_of(*It->second, [&](const Lock &K) {
          return K.first == L.first && phaseSameIndex(K.second, L.second);
        });
      });
    }
    return In ? *In : LockSet();
  };
  auto Solve = [&](Function &Fn,
                   function_ref<void(Instruction &, LockSet &)> Xfer) {
    LockSets Out;
    ReversePostOrderTraversal<Function *> RPOT(&Fn);
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (BasicBlock *BB : RPOT) {
        LockSet Held = InOf(Out, BB);
        for (Instruction &I : *BB)
          Xfer(I, Held);
        auto &O = Out[BB];
        if (!O || O->size() != Held.size()) {
          O = Held;
          Changed = true;
        }
      }
    }
    return Out;
  };

  // What may return with a held mutex released (A45b R4). A function of this
  // module releases one if it unlocks an element it has not locked itself, or
  // calls a function that releases. If a releasing function can be entered
  // from outside the module (external linkage, or an address passed anywhere
  // but to pthread_create as a start routine), any call that leaves the module
  // may come back to it, and the functions making such calls release too.
  auto Enterable = [](const Function *Fn) {
    if (!Fn->hasLocalLinkage())
      return true;
    for (const Use &U : Fn->uses()) {
      const auto *CB = dyn_cast<CallBase>(U.getUser());
      if (CB && CB->isCallee(&U))
        continue;
      const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
      if (Callee && ((Callee->getName() == "pthread_create" &&
                      CB->isArgOperand(&U) && CB->getArgOperandNo(&U) == 2) ||
                     Callee->getName().starts_with("__tsan_phase_")))
        continue;
      return true;
    }
    return false;
  };
  auto Leaves = [](const CallBase &CB) {
    const Function *Callee = CB.getCalledFunction();
    if (!Callee)
      return true; // through a pointer, or inline assembly
    const StringRef N = Callee->getName();
    return Callee->isDeclaration() && !Callee->isIntrinsic() &&
           !N.starts_with("pthread_mutex_") && !N.starts_with("pthread_cond_") &&
           !N.starts_with("__tsan_");
  };
  SmallPtrSet<const Function *, 16> Releasers;
  for (Function &Fn : *M) {
    if (Fn.isDeclaration())
      continue;
    const LockSets Out =
        Solve(Fn, [&](Instruction &I, LockSet &Held) { Locking(I, Held); });
    for (BasicBlock &BB : Fn) {
      if (!Out.count(&BB))
        continue; // unreachable
      LockSet Held = InOf(Out, &BB);
      for (Instruction &I : BB) {
        const LockSet Before = Held;
        if (Locking(I, Held) != Sync::Unlock)
          continue;
        // An unlock of an element of Fn's own must set leaves the caller's
        // locks as they were; any other may release one of them.
        const GlobalVariable *G;
        const Value *Idx = phaseElementIndex(
            cast<CallBase>(I).getArgOperand(0), G, DL);
        if (!G || (IsMutex(G) && !llvm::any_of(Before, [&](const Lock &L) {
                     return L.first == G && phaseSameIndex(L.second, Idx);
                   })))
          Releasers.insert(&Fn);
      }
    }
  }
  bool ReleaserEnterable = false;
  for (bool Changed = true; Changed;) {
    Changed = false;
    ReleaserEnterable = ReleaserEnterable || llvm::any_of(Releasers, Enterable);
    for (const Function &Fn : *M) {
      if (Fn.isDeclaration() || Releasers.count(&Fn))
        continue;
      for (const Instruction &I : instructions(Fn)) {
        const auto *CB = dyn_cast<CallBase>(&I);
        if (!CB)
          continue;
        const Function *Callee = CB->getCalledFunction();
        if ((Callee && Releasers.count(Callee)) ||
            (ReleaserEnterable && Leaves(*CB))) {
          Releasers.insert(&Fn);
          Changed = true;
          break;
        }
      }
    }
  }

  // F's own lock set, killed besides by a call given a mutex, an indirect
  // call, and a call that may release (above).
  auto Transfer = [&](Instruction &I, LockSet &Held) {
    if (Locking(I, Held) != Sync::None)
      return;
    auto *CB = dyn_cast<CallBase>(&I);
    if (!CB || isa<DbgInfoIntrinsic>(CB))
      return;
    const Function *Callee = CB->getCalledFunction();
    if (!Callee || Releasers.count(Callee) ||
        (ReleaserEnterable && Leaves(*CB))) {
      Held.clear();
      return;
    }
    for (const Value *A : CB->args()) {
      SmallVector<const Value *, 4> Objs;
      getUnderlyingObjects(A, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
      for (const Value *O : Objs)
        if (auto *G = dyn_cast<GlobalVariable>(O); G && IsMutex(G))
          llvm::erase_if(Held, [&](const Lock &L) { return L.first == G; });
    }
  };
  ReversePostOrderTraversal<Function *> RPOT(&F);
  const LockSets Out = Solve(F, Transfer);
  auto Holds = [&](const LockSet &Held, const GlobalVariable *Mx,
                   const Value *Idx) {
    return llvm::any_of(Held, [&](const Lock &L) {
      return L.first == Mx && phaseSameIndex(L.second, Idx);
    });
  };

  // Headers: pointers loaded from a lock-scoped global, with its mutex and
  // index. A pointer slot read as anything but a pointer could become one
  // the check does not see.
  DenseMap<const Value *, Lock> Header;
  for (Instruction &I : instructions(F))
    if (auto *LI = dyn_cast<LoadInst>(&I)) {
      const GlobalVariable *G;
      const Value *Idx = phaseElementIndex(LI->getPointerOperand(), G, DL);
      if (!G) {
        // A slot read through a route phaseElementIndex does not follow (a
        // nested GEP): still a header, with an index that matches no lock
        // (A47b M7).
        SmallVector<const Value *, 4> Objs;
        getUnderlyingObjects(LI->getPointerOperand(), Objs, /*LI=*/nullptr,
                             /*MaxLookup=*/0);
        for (const Value *O : Objs)
          if (auto *GV = dyn_cast<GlobalVariable>(O); GV && MutexOf.count(GV))
            G = GV, Idx = LI->getPointerOperand();
      }
      if (!G || !MutexOf.count(G))
        continue;
      if (LI->getType()->isPointerTy())
        Header[LI] = {MutexOf[G], Idx};
      else if (phaseContainsPointer(G->getValueType()))
        return phaseRefuse(*M, F.getName() + ": lock-scoped " + G->getName() +
                                   " is loaded as something other than a "
                                   "pointer");
    }
  // A helper may return the list it is given (listAddNodeTail does): its
  // result is a header of the same list.
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
      if (!Callee || !CB->getType()->isPointerTy() || Header.count(CB))
        continue;
      const auto It = Spec->LockScopedHelpers.find(Callee->getName());
      if (It == Spec->LockScopedHelpers.end())
        continue;
      SmallVector<Lock, 2> Ls;
      for (unsigned A : It->second) {
        if (A >= CB->arg_size())
          continue;
        SmallVector<const Value *, 4> Objs;
        getUnderlyingObjects(CB->getArgOperand(A), Objs, /*LI=*/nullptr,
                             /*MaxLookup=*/0);
        for (const Value *O : Objs)
          if (auto H = Header.find(O); H != Header.end())
            Ls.push_back(H->second);
      }
      if (Ls.empty())
        continue;
      if (llvm::any_of(Ls, [&](const Lock &L) {
            return L.first != Ls.front().first ||
                   !phaseSameIndex(L.second, Ls.front().second);
          }))
        return phaseRefuse(*M, F.getName() + ": " + Callee->getName() +
                                   " may return either of two lock-scoped "
                                   "lists");
      Header[CB] = Ls.front();
      Changed = true;
    }
  }
  // A header's uses: address arithmetic, phis and selects (followed), loads,
  // stores and atomic operations through it, comparisons; calls, returns and
  // stores of it are checked below. Anything else could carry it out of sight.
  for (const auto &[H, _] : Header) {
    SmallVector<const Value *, 8> Work{H};
    SmallPtrSet<const Value *, 16> SeenH;
    while (!Work.empty()) {
      const Value *V = Work.pop_back_val();
      if (!SeenH.insert(V).second)
        continue;
      for (const Use &U : V->uses()) {
        const User *Usr = U.getUser();
        if (isa<GetElementPtrInst>(Usr) || isa<BitCastInst>(Usr) ||
            isa<AddrSpaceCastInst>(Usr) || isa<PHINode>(Usr) ||
            isa<SelectInst>(Usr)) {
          Work.push_back(Usr);
          continue;
        }
        if (isa<LoadInst>(Usr) || isa<ICmpInst>(Usr) || isa<StoreInst>(Usr) ||
            isa<ReturnInst>(Usr))
          continue;
        if ((isa<AtomicRMWInst>(Usr) || isa<AtomicCmpXchgInst>(Usr)) &&
            U.getOperandNo() == 0)
          continue;
        if (const auto *CB = dyn_cast<CallBase>(Usr); CB && CB->isArgOperand(&U))
          continue;
        return phaseRefuse(*M, F.getName() + ": a lock-scoped list's address "
                                             "escapes through " +
                                   cast<Instruction>(Usr)->getOpcodeName());
      }
    }
  }
  // The locks of every header a pointer may be (through phis and selects).
  auto HeaderLocks = [&](const Value *Ptr) {
    SmallVector<Lock, 2> Ls;
    SmallVector<const Value *, 4> Objs;
    getUnderlyingObjects(Ptr, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
    for (const Value *O : Objs)
      if (auto It = Header.find(O); It != Header.end())
        Ls.push_back(It->second);
    return Ls;
  };
  auto HoldsAll = [&](const LockSet &Held, ArrayRef<Lock> Ls) {
    return llvm::all_of(
        Ls, [&](const Lock &L) { return Holds(Held, L.first, L.second); });
  };

  for (BasicBlock *BB : RPOT) {
    LockSet Held = InOf(Out, BB);
    for (Instruction &I : *BB) {
      const Value *Ptr = getLoadStorePointerOperand(&I);
      if (Ptr) {
        const GlobalVariable *G;
        const Value *Idx = phaseElementIndex(Ptr, G, DL);
        if (!G) {
          // Any route phaseElementIndex does not read (a deep GEP chain): if
          // it may reach a lock-scoped global, the access counts as not
          // proven under the mutex.
          SmallVector<const Value *, 4> Objs;
          getUnderlyingObjects(Ptr, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
          for (const Value *O : Objs)
            if (auto *GV = dyn_cast<GlobalVariable>(O); GV && MutexOf.count(GV))
              G = GV, Idx = Ptr; // an index the check cannot read
        }
        if (G && MutexOf.count(G)) {
          if (!Holds(Held, MutexOf[G], Idx))
            PhaseNoSkipInsts.insert(&I);
          else
            PhaseLsInsts.insert(&I);
          // A slot gets null or a fresh allocation used for nothing else:
          // no other pointer to the list exists (A45b R4).
          if (auto *SI = dyn_cast<StoreInst>(&I);
              SI && phaseContainsPointer(G->getValueType())) {
            const Value *V = SI->getValueOperand();
            SmallPtrSet<const Function *, 4> Visiting;
            if (!(isa<Constant>(V) && cast<Constant>(V)->isNullValue()) &&
                !(V->getType()->isPointerTy() && V->hasOneUse() &&
                  phaseFreshCall(V, *Spec, Visiting))) {
              if (const auto *CB = dyn_cast<CallBase>(V); PhaseDerive && CB)
                if (const Function *C = CB->getCalledFunction();
                    C && !C->isDeclaration())
                  PhaseDerive->FreshCands.insert(C->getName());
              return phaseRefuse(*M, F.getName() + ": a slot of lock-scoped " +
                                         G->getName() +
                                         " gets a pointer other than null or "
                                         "a fresh allocation used for nothing "
                                         "else");
            }
          }
        }
        if (const auto Ls = HeaderLocks(Ptr); !Ls.empty()) {
          if (!HoldsAll(Held, Ls))
            return phaseRefuse(*M, F.getName() +
                                       ": a lock-scoped list is touched outside "
                                       "its mutex");
          PhaseLsInsts.insert(&I);
        }
        if (auto *SI = dyn_cast<StoreInst>(&I);
            SI && !HeaderLocks(SI->getValueOperand()).empty())
          return phaseRefuse(*M, F.getName() +
                                     ": a lock-scoped list's address is stored");
      } else if (auto *CB = dyn_cast<CallBase>(&I)) {
        for (unsigned A = 0; A < CB->arg_size(); ++A) {
          const auto Ls = HeaderLocks(CB->getArgOperand(A));
          if (Ls.empty())
            continue;
          const Function *Callee = CB->getCalledFunction();
          const auto It = Callee ? Spec->LockScopedHelpers.find(Callee->getName())
                                 : Spec->LockScopedHelpers.end();
          if (It == Spec->LockScopedHelpers.end() ||
              !llvm::is_contained(It->second, A)) {
            if (PhaseDerive && Callee && !Callee->isDeclaration())
              PhaseDerive->HelperCands.push_back({Callee->getName().str(), A});
            return phaseRefuse(*M, F.getName() +
                                       ": a lock-scoped list is passed to a "
                                       "function not declared as its helper");
          }
          if (!HoldsAll(Held, Ls))
            return phaseRefuse(*M, F.getName() +
                                       ": a lock-scoped list is passed outside "
                                       "its mutex");
        }
      } else if (auto *RI = dyn_cast<ReturnInst>(&I)) {
        if (RI->getReturnValue() && !HeaderLocks(RI->getReturnValue()).empty())
          return phaseRefuse(*M, F.getName() +
                                     ": a lock-scoped list is returned");
      }
      Transfer(I, Held);
    }
  }
}

/// Whether every object Ptr may point into is a pointee of the function's
/// arguments (or nothing): an argument, a pointer a string search returns
/// into its first argument (strchr), or a pointer read from a stack slot that
/// only ever holds such pointers or null (strtoul's end pointer). A startup
/// helper reads through these: the start region puts a latch in front of the
/// helper's call when an argument may point to shared memory.
static bool phaseArgDerived(const Value *Ptr,
                            SmallPtrSetImpl<const Value *> &Visiting) {
  SmallVector<const Value *, 4> Objs;
  getUnderlyingObjects(Ptr, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
  if (Objs.empty())
    return false;
  for (const Value *O : Objs) {
    if (isa<Argument>(O) || isa<ConstantPointerNull>(O))
      continue;
    if (!Visiting.insert(O).second)
      continue; // being judged: its other sources decide
    if (const auto *CB = dyn_cast<CallBase>(O)) {
      const Function *Callee = CB->getCalledFunction();
      if (Callee && phaseLibcReturnsArg(Callee->getName()) && CB->arg_size() &&
          phaseArgDerived(CB->getArgOperand(0), Visiting))
        continue;
      return false;
    }
    const auto *LI = dyn_cast<LoadInst>(O);
    const auto *Slot =
        LI ? dyn_cast<AllocaInst>(getUnderlyingObject(LI->getPointerOperand()))
           : nullptr;
    if (!Slot)
      return false;
    for (const Use &U : Slot->uses()) {
      const User *Usr = U.getUser();
      if (isa<LoadInst>(Usr))
        continue;
      if (const auto *SI = dyn_cast<StoreInst>(Usr)) {
        // Only a pointer store, of a pointer into the arguments: an integer,
        // vector or aggregate store could put any address there (A48b M1).
        if (U.getOperandNo() == SI->getPointerOperandIndex() &&
            SI->getValueOperand()->getType()->isPointerTy() &&
            phaseArgDerived(SI->getValueOperand(), Visiting))
          continue;
        return false;
      }
      if (const auto *CB = dyn_cast<CallBase>(Usr)) {
        if (CB->isLifetimeStartOrEnd() || isa<DbgInfoIntrinsic>(CB))
          continue;
        const Function *Callee = CB->getCalledFunction();
        if (Callee && phaseLibcEndPtr(Callee->getName()) &&
            CB->isArgOperand(&U) && CB->getArgOperandNo(&U) == 1 &&
            phaseArgDerived(CB->getArgOperand(0), Visiting))
          continue;
      }
      return false;
    }
  }
  return true;
}

/// The spec's claims about functions, checked where they are defined: a
/// lock-scoped helper captures no lock-scoped argument; a startup helper
/// writes only its stack, reads only its stack and its arguments' pointees,
/// and calls only library functions of phaseLibcOk and other startup helpers.
void ThreadSanitizer::phaseCheckHelpers(Function &F) {
  const PhaseSpec *Spec = phaseSpec();
  if (F.isDeclaration())
    return;
  // A claim checked on a body the linker may replace says nothing about the
  // body that runs (A47b M4).
  if ((Spec->LockScopedHelpers.count(F.getName()) ||
       Spec->Fresh.contains(F.getName()) ||
       Spec->StartupHelpers.contains(F.getName())) &&
      (F.isInterposable() || !F.hasExactDefinition()))
    return phaseRefuse(*M, F.getName() + " is named by the spec but may be "
                                         "replaced at link time");
  if (auto It = Spec->LockScopedHelpers.find(F.getName());
      It != Spec->LockScopedHelpers.end())
    for (unsigned A : It->second)
      if (A >= F.arg_size() || !F.getArg(A)->getType()->isPointerTy() ||
          PointerMayBeCaptured(F.getArg(A), /*ReturnCaptures=*/false,
                               /*StoreCaptures=*/true))
        return phaseRefuse(*M, F.getName() + " may capture its lock-scoped "
                                             "argument " + Twine(A));
  // The caller takes a helper's pointer result for the list it gave: check
  // that every returned value is null or that argument (A47b H3).
  if (auto It = Spec->LockScopedHelpers.find(F.getName());
      It != Spec->LockScopedHelpers.end() && F.getReturnType()->isPointerTy())
    for (BasicBlock &BB : F)
      if (auto *RI = dyn_cast<ReturnInst>(BB.getTerminator())) {
        SmallVector<const Value *, 4> Objs;
        getUnderlyingObjects(RI->getReturnValue(), Objs, /*LI=*/nullptr,
                             /*MaxLookup=*/0);
        for (const Value *O : Objs) {
          const auto *Arg = dyn_cast<Argument>(O);
          if (isa<ConstantPointerNull>(O) ||
              (Arg && llvm::is_contained(It->second, Arg->getArgNo())))
            continue;
          return phaseRefuse(*M, F.getName() + " may return a pointer other "
                                               "than its lock-scoped argument");
        }
      }
  if (Spec->Fresh.contains(F.getName())) {
    SmallPtrSet<const Function *, 4> Visiting;
    if (!phaseFreshDefinition(F, *Spec, Visiting))
      return phaseRefuse(*M, "fresh " + F.getName() +
                                 " may return memory another pointer refers "
                                 "to");
  }
  if (!Spec->StartupHelpers.contains(F.getName()))
    return;
  for (Instruction &I : instructions(F)) {
    if (auto *LI = dyn_cast<LoadInst>(&I)) {
      const Value *Obj = getUnderlyingObject(LI->getPointerOperand());
      SmallPtrSet<const Value *, 8> Visiting;
      if (phaseStackLocal(Obj) || phaseLibcData(Obj) ||
          (isa<GlobalVariable>(Obj) && cast<GlobalVariable>(Obj)->isConstant()) ||
          phaseArgDerived(LI->getPointerOperand(), Visiting))
        continue;
      return phaseRefuse(*M, "startup helper " + F.getName() +
                                 " reads memory that is not its own");
    }
    if (auto *SI = dyn_cast<StoreInst>(&I)) {
      if (phaseStackLocal(SI->getPointerOperand()))
        continue;
      return phaseRefuse(*M, "startup helper " + F.getName() +
                                 " writes memory that is not its stack");
    }
    if (isa<AtomicRMWInst>(I) || isa<AtomicCmpXchgInst>(I))
      return phaseRefuse(*M, "startup helper " + F.getName() +
                                 " has an atomic operation");
    if (auto *CB = dyn_cast<CallBase>(&I)) {
      if (isa<DbgInfoIntrinsic>(CB) || phaseLatchIfCall(CB) ||
          (isa<IntrinsicInst>(CB) &&
           cast<IntrinsicInst>(CB)->isAssumeLikeIntrinsic()))
        continue;
      const Function *Callee = CB->getCalledFunction();
      // What a callee reads or writes through a pointer argument is the
      // helper's own: its stack, constants, libc's tables, or its arguments'
      // pointees; a memory intrinsic writes only its stack.
      auto ArgOk = [&](const Value *A) {
        SmallPtrSet<const Value *, 8> Visiting;
        return phaseLibArgOk(A, &Spec->StartupHelpers) ||
               phaseLibcData(getUnderlyingObject(A)) ||
               phaseArgDerived(A, Visiting);
      };
      if (auto *MI = dyn_cast<MemIntrinsic>(CB)) {
        if (phaseStackLocal(MI->getDest()) &&
            (!isa<MemTransferInst>(MI) ||
             ArgOk(cast<MemTransferInst>(MI)->getSource())))
          continue;
        return phaseRefuse(*M, "startup helper " + F.getName() +
                                   " copies to or from memory that is not its "
                                   "own");
      }
      if (Callee && (phaseLibcOk(Callee->getName()) ||
                     Spec->StartupHelpers.contains(Callee->getName()) ||
                     Callee->isIntrinsic())) {
        if (!Callee->isIntrinsic())
          for (const Value *A : phaseCallPtrArgs(*CB))
            if (!ArgOk(A))
              return phaseRefuse(*M, "startup helper " + F.getName() +
                                         " passes memory that is not its own "
                                         "to " +
                                         Callee->getName());
        continue;
      }
      if (PhaseDerive && Callee && !Callee->isDeclaration())
        PhaseDerive->HelperCallCands.insert(Callee->getName());
      return phaseRefuse(*M, "startup helper " + F.getName() + " calls " +
                                 (Callee ? Callee->getName()
                                         : StringRef("through a pointer")));
    }
  }
}

/// A start routine's start-up region: every instruction reachable from its
/// entry without passing one that may release (an unlock, a cond wait, a
/// semaphore post, a barrier, a release atomic or fence). The runtime counts a
/// thread whose routine is attested as acknowledged from its first release, so
/// nothing in the region may touch memory the main thread could skip a check
/// of: only its own stack, constants, objects excluded for the access's kind,
/// a lock-scoped object under its mutex, a registered mutex's lock, or a call
/// to a library function of phaseLibcOk or a startup helper. Returns how many
/// instructions fail that; with Latches, each failing one gets a latch in front
/// (and a startup helper's argument that may point to shared memory one when
/// it is not null), so the guard goes off before such a thread ever releases.
unsigned ThreadSanitizer::phaseStartRegion(Function &F, bool Latches) {
  const PhaseSpec *Spec = phaseSpec();
  const DataLayout &DL = M->getDataLayout();
  auto Releases = [](const Instruction &I) {
    if (auto *SI = dyn_cast<StoreInst>(&I))
      return SI->isAtomic() && isReleaseOrStronger(SI->getOrdering());
    if (auto *RMW = dyn_cast<AtomicRMWInst>(&I))
      return isReleaseOrStronger(RMW->getOrdering());
    if (auto *CX = dyn_cast<AtomicCmpXchgInst>(&I))
      return isReleaseOrStronger(CX->getSuccessOrdering());
    // Not a fence: TSan does not model one, so the thread's quiet period
    // begins only at its next real release (A45b M3).
    const auto *CB = dyn_cast<CallBase>(&I);
    const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
    if (!Callee)
      return false;
    static const StringSet<> Rel = {
        "pthread_mutex_unlock",  "pthread_cond_wait",    "pthread_cond_timedwait",
        "pthread_cond_clockwait", "pthread_rwlock_unlock", "pthread_spin_unlock",
        "sem_post",              "pthread_barrier_wait"};
    return Rel.contains(Callee->getName());
  };
  SmallVector<Instruction *, 32> Region;
  PhaseRegionEnds.clear();
  SmallPtrSet<BasicBlock *, 16> Seen{&F.getEntryBlock()};
  SmallVector<BasicBlock *, 8> Work{&F.getEntryBlock()};
  while (!Work.empty()) {
    BasicBlock *BB = Work.pop_back_val();
    bool Stopped = false;
    for (Instruction &I : *BB) {
      if (Releases(I)) {
        PhaseRegionEnds.push_back(&I);
        Stopped = true;
        break;
      }
      Region.push_back(&I);
    }
    if (Stopped)
      continue;
    for (BasicBlock *Succ : successors(BB))
      if (Seen.insert(Succ).second)
        Work.push_back(Succ);
  }
  FunctionCallee Latch =
      phaseEntry(*M, "__tsan_phase_latch_off", Type::getVoidTy(M->getContext()));
  // A lock-scoped access the lock set proves to be under its mutex (an
  // unlocked one fails like any shared access: A47b H4).
  auto LockScopedOk = [&](const Instruction &I) {
    return PhaseLsInsts.count(&I) > 0;
  };
  unsigned Fails = 0;
  auto Fail = [&](Instruction *I) {
    ++Fails;
    if (PhaseFailsOut)
      PhaseFailsOut->push_back({I, false});
    if (Latches)
      IRBuilder<>(I).CreateCall(Latch);
  };
  for (Instruction *I : Region) {
    if (I->isDebugOrPseudoInst())
      continue;
    if (Value *Ptr = const_cast<Value *>(getLoadStorePointerOperand(I))) {
      const bool IsWrite = isa<StoreInst>(I);
      const uint64_t Size = DL.getTypeStoreSize(getLoadStoreType(I));
      const auto *GV = dyn_cast<GlobalVariable>(getUnderlyingObject(Ptr));
      // A read keeps the main thread's writes checked (excluded for writes or
      // for all); a write needs its reads checked too (excluded for all).
      if (phaseStackLocal(Ptr) || LockScopedOk(*I) ||
          (!IsWrite && GV && GV->isConstant()) ||
          (!IsWrite && phaseLibcData(getUnderlyingObject(Ptr))) ||
          phaseOnlyExcluded(Ptr, Size, /*NeedAll=*/IsWrite))
        continue;
      Fail(I);
      continue;
    }
    if (isa<AtomicRMWInst>(I) || isa<AtomicCmpXchgInst>(I) || isa<FenceInst>(I)) {
      Fail(I);
      continue;
    }
    auto *CB = dyn_cast<CallBase>(I);
    if (!CB || isa<DbgInfoIntrinsic>(CB) || phaseLatchIfCall(CB))
      continue;
    if (auto *MI = dyn_cast<MemIntrinsic>(CB)) {
      if (phaseStackLocal(MI->getDest()) &&
          (!isa<MemTransferInst>(MI) ||
           phaseStackLocal(cast<MemTransferInst>(MI)->getSource())))
        continue;
      Fail(I);
      continue;
    }
    const Function *Callee = CB->getCalledFunction();
    const StringRef Name = Callee ? Callee->getName() : "";
    if (Callee && Callee->isIntrinsic())
      continue;
    if (Name == "pthread_mutex_lock" &&
        phaseLocOf(CB->getArgOperand(0), PhaseMutexLocs))
      continue;
    // A library call reads, and may write, through its pointer arguments,
    // which its interceptor records (A45b H2).
    if (Callee && phaseLibcOk(Name)) {
      if (llvm::all_of(phaseCallPtrArgs(*CB),
                       [](const Value *A) { return phaseLibArgOk(A); }))
        continue;
      Fail(I);
      continue;
    }
    if (Callee && Spec->StartupHelpers.contains(Name)) {
      for (const Value *A : phaseCallPtrArgs(*CB))
        if (!phaseStackLocal(A) && !phaseConstData(A)) {
          ++Fails;
          if (PhaseFailsOut)
            PhaseFailsOut->push_back({CB, true});
          if (Latches)
            PhaseCondLatches.push_back({CB, const_cast<Value *>(A)});
        }
      continue;
    }
    Fail(I);
  }
  if (Latches && Fails)
    errs() << "remark: tsan phase guard: " << F.getName() << "'s start has "
           << Fails << " latch(es): the guard goes off if one runs\n";
  return Fails;
}

/// A thread start routine defined here (a function this module passes to
/// pthread_create, or one the spec names "start-routine") whose start-up region
/// is safe is attested kind 1. One the spec names gets latches in front of what
/// fails and is attested anyway: a latched path turns the guard off before the
/// thread's first release. One found only through pthread_create is attested
/// only if nothing fails (the automatic start rule).
void ThreadSanitizer::phaseStartRoutine(Function &F) {
  const PhaseSpec *Spec = phaseSpec();
  if (F.isDeclaration())
    return;
  // An attestation names @F: a body the linker may replace is not the one
  // checked (A47b M4).
  if (F.isInterposable() || !F.hasExactDefinition())
    return;
  const bool Named = Spec->StartRoutines.contains(F.getName());
  bool Created = Named;
  for (const User *U : F.users())
    if (const auto *CB = dyn_cast<CallBase>(U))
      if (const Function *C = CB->getCalledFunction();
          C && C->getName() == "pthread_create" && CB->arg_size() >= 3 &&
          CB->getArgOperand(2)->stripPointerCasts() == &F)
        Created = true;
  if (!Created)
    return;
  if (phaseStartRegion(F, /*Latches=*/Named) == 0 || Named) {
    // Where the region ends statically, the runtime ends the waiver even if
    // the instruction releases nothing at run time (an inner unlock of a
    // recursive mutex, an unlock under ignore_sync: A45a M2).
    FunctionCallee End = phaseEntry(*M, "__tsan_phase_startup_end",
                                    Type::getVoidTy(M->getContext()));
    for (Instruction *I : PhaseRegionEnds)
      IRBuilder<>(I).CreateCall(End);
    phaseAttest(*M, 1, F, phaseProgramHash());
  }
}

/// The source name of a global or function (its debug info's; the linked
/// module may have renamed a static).
static std::string phaseSourceName(const GlobalValue &V) {
  if (const auto *F = dyn_cast<Function>(&V))
    if (const DISubprogram *SP = F->getSubprogram())
      return SP->getName().str();
  if (const auto *G = dyn_cast<GlobalVariable>(&V)) {
    SmallVector<DIGlobalVariableExpression *, 1> GVEs;
    G->getDebugInfo(GVEs);
    if (!GVEs.empty())
      return GVEs[0]->getVariable()->getName().str();
  }
  return V.getName().str();
}

/// The member path holding bytes [Off, Off+Size) of G's element (G an array:
/// of any element), by G's debug info: "member.sub", or "" when the bytes lie
/// in no single member. ElemOff: the offset in the element.
static std::string phaseMemberPath(const GlobalVariable &G, uint64_t Off,
                                   uint64_t Size) {
  SmallVector<DIGlobalVariableExpression *, 1> GVEs;
  G.getDebugInfo(GVEs);
  if (GVEs.empty())
    return "";
  DIType *T = stripPhaseDIType(GVEs[0]->getVariable()->getType());
  if (auto *CT = dyn_cast_or_null<DICompositeType>(T);
      CT && CT->getTag() == dwarf::DW_TAG_array_type) {
    T = stripPhaseDIType(CT->getBaseType());
    const uint64_t ES = T ? T->getSizeInBits() / 8 : 0;
    if (!ES)
      return "";
    Off %= ES;
  }
  std::string Path;
  for (;;) {
    auto *CT = dyn_cast_or_null<DICompositeType>(T);
    if (!CT || (CT->getTag() != dwarf::DW_TAG_structure_type &&
                CT->getTag() != dwarf::DW_TAG_union_type))
      break;
    DIDerivedType *In = nullptr;
    for (DINode *E : CT->getElements())
      if (auto *D = dyn_cast<DIDerivedType>(E);
          D && D->getTag() == dwarf::DW_TAG_member && !D->getName().empty()) {
        const uint64_t MO = D->getOffsetInBits() / 8;
        const uint64_t MS = divideCeil(D->getSizeInBits(), 8);
        if (MO <= Off && Off + Size <= MO + MS) {
          In = D;
          break;
        }
      }
    if (!In)
      break;
    Path += (Path.empty() ? "" : ".") + In->getName().str();
    Off -= In->getOffsetInBits() / 8;
    T = stripPhaseDIType(In->getBaseType());
    // Stop at the member whose bytes are exactly those read.
    if (Off == 0 && divideCeil(In->getSizeInBits(), 8) == Size)
      break;
  }
  return Path;
}

/// Whether a derived line may name V (A60 L1, L6): V has a unit (debug info
/// naming its source file), and its IR name is its source name, so the line
/// binds in the defining unit to V. A function-local static, a C++ name, an
/// asm label or a static renamed by the link is not named.
static bool phaseDeriveNameOk(const GlobalValue &V) {
  const DIFile *U = nullptr;
  if (const auto *F = dyn_cast<Function>(&V))
    U = phaseUnitOf(*F);
  else if (const auto *G = dyn_cast<GlobalVariable>(&V))
    U = phaseUnitOf(*G);
  return U && phaseSourceName(V) == V.getName();
}

std::vector<std::string> ThreadSanitizer::phaseDeriveSpec(Module &Mod) {
  // Rounds: a routine without a clean start (no path from its entry to a
  // release free of failures) is left to the automatic rule, and a lock scope
  // under which no access lands is dropped; each such decision starts the
  // derivation again without it, so nothing derived only for it remains.
  StringSet<> NoRoutine, NoExcl;
  std::set<std::pair<std::string, std::string>> NoLs;
  // The notes of the rounds before the last, which say why a routine, a lock
  // scope, an exclusion or a table was dropped.
  std::vector<std::string> Earlier;
  for (unsigned Round = 0;; ++Round) {
    bool Again = false;
    std::vector<std::string> Out =
        phaseDeriveRound(Mod, NoRoutine, NoLs, NoExcl, Again);
    // Unsettled: its candidates are not all validated (A60 L4).
    if (Again && Round == 16)
      Out.push_back("# error: the derivation did not settle in 16 rounds");
    if (!Again || Round == 16) {
      for (const std::string &N : Earlier)
        if (!is_contained(Out, N))
          Out.push_back(N);
      return Out;
    }
    for (const std::string &L : Out)
      if (StringRef(L).starts_with("# note: ") && !is_contained(Earlier, L))
        Earlier.push_back(L);
  }
}

std::vector<std::string>
ThreadSanitizer::phaseDeriveRound(Module &Mod, StringSet<> &NoRoutine,
                                  std::set<std::pair<std::string, std::string>> &NoLs,
                                  StringSet<> &NoExcl, bool &Again) {
  M = &Mod;
  const DataLayout &DL = Mod.getDataLayout();
  const PhaseSpec *Given = phaseSpec();
  PhaseSpec S = Given ? *Given : PhaseSpec();
  const PhaseSpec Base = S;
  PhaseDeriveState St;
  PhaseDerive = &St;
  auto Done = make_scope_exit([&] {
    PhaseDerive = nullptr;
    PhaseSpecOverride = nullptr;
    PhaseFailsOut = nullptr;
  });
  // Every routine the program starts a thread with (pthread_create's third
  // argument, a function defined here and not replaceable at link time).
  SmallVector<Function *, 4> Routines;
  for (Function &F : Mod) {
    if (F.isDeclaration() || F.isInterposable() || !F.hasExactDefinition())
      continue;
    for (const User *U : F.users())
      if (const auto *CB = dyn_cast<CallBase>(U))
        if (const Function *C = CB->getCalledFunction();
            C && C->getName() == "pthread_create" && CB->arg_size() >= 3 &&
            CB->getArgOperand(2)->stripPointerCasts() == &F) {
          if (NoRoutine.contains(F.getName()) || !phaseDeriveNameOk(F))
            break;
          Routines.push_back(&F);
          S.StartRoutines.insert(F.getName());
          break;
        }
  }
  // Static default mutex arrays (or scalars) per unit: lock-scope candidates.
  DenseMap<const DIFile *, SmallVector<GlobalVariable *, 4>> UnitMutexes;
  for (Function &F : Mod)
    for (Instruction &I : instructions(F))
      if (auto *CB = dyn_cast<CallBase>(&I))
        if (const Function *C = CB->getCalledFunction();
            C && C->getName() == "pthread_mutex_lock" && CB->arg_size() == 1)
          if (auto *G = dyn_cast<GlobalVariable>(
                  getUnderlyingObject(CB->getArgOperand(0)));
              G && G->hasLocalLinkage() && G->hasInitializer() &&
              G->getInitializer()->isNullValue() &&
              phaseMutexType(G->getValueType(), DL) && phaseDeriveNameOk(*G)) {
            auto &V = UnitMutexes[phaseUnitOf(*G)];
            if (!is_contained(V, G))
              V.push_back(G);
          }
  StringSet<> BadHelpers, BadFresh, BadLsHelpers;
  std::set<std::pair<std::string, std::string>> TriedLs, BadLs;
  // Every static, non-constant global of a unit with such a mutex, with the
  // unit's first mutex not yet ruled out for it (the plan's program-wide rule:
  // the mutex held at its accesses; those outside keep their checks).
  // Only in the units of the routines derived for (the quiet threads' own
  // units), and never a global the program admits as a park object (a cond,
  // a mutex, an atomic word: registered, every access checked).
  SmallPtrSet<const DIFile *, 4> RoutineUnits;
  for (Function *R : Routines)
    RoutineUnits.insert(phaseUnitOf(*R));
  SmallPtrSet<const GlobalVariable *, 32> AdmittedG;
  for (GlobalVariable &G : Mod.globals())
    if (!G.isDeclaration() && !G.isConstant() && phaseAdmissible(G))
      AdmittedG.insert(&G);
  StringSet<> Validated;
  auto ProposeLs = [&] {
    bool Any = false;
    for (GlobalVariable &G : Mod.globals()) {
      if (G.isDeclaration() || G.isConstant() || !G.hasLocalLinkage() ||
          S.LockScoped.count(G.getName()) || AdmittedG.contains(&G) ||
          !RoutineUnits.contains(phaseUnitOf(G)) || !phaseDeriveNameOk(G))
        continue;
      for (GlobalVariable *Mx : UnitMutexes.lookup(phaseUnitOf(G))) {
        const std::pair<std::string, std::string> Cand{G.getName().str(),
                                                       Mx->getName().str()};
        if (Mx == &G || is_contained(UnitMutexes.lookup(phaseUnitOf(G)), &G) ||
            TriedLs.count(Cand) || NoLs.count(Cand))
          continue;
        TriedLs.insert(Cand);
        S.LockScoped[G.getName()] = Mx->getName().str();
        Any = true;
        break;
      }
    }
    return Any;
  };
  ProposeLs();
  // Region reads already turned into exclusions: (global, offset, size).
  std::set<std::tuple<std::string, uint64_t, uint64_t>> Excl;
  std::vector<std::string> Notes;

  auto Setup = [&] {
    PhaseSpecOverride = &S;
    PhaseExcl.clear();
    PhaseMutexLocs.clear();
    for (const auto &[R, All] : S.Excluded) {
      std::string Why;
      const PhaseLoc L = resolvePhaseRef(Mod, R, Why);
      if (Why.empty() && L.G)
        PhaseExcl.push_back({L, All});
    }
    // Every global the whole program admits (static or extern: the linked
    // module sees every use), as the per-unit compiles and the record do.
    for (GlobalVariable &G : Mod.globals()) {
      if (G.isDeclaration() || G.isConstant() || isNamedOutsideProgram(G))
        continue;
      std::optional<unsigned> K = phaseAdmissible(G);
      if (!K)
        continue;
      PhaseLoc L;
      L.G = &G;
      L.Size = G.isInterposable() || !G.getValueType()->isSized()
                   ? (uint64_t(1) << 62)
                   : DL.getTypeAllocSize(G.getValueType()).getFixedValue();
      L.Stride = L.Size;
      L.Whole = true;
      PhaseExcl.push_back({L, true});
      if (*K == 2)
        PhaseMutexLocs.push_back(L);
    }
  };

  bool Settled = false;
  for (unsigned Iter = 0; Iter < 32; ++Iter) {
    bool Changed = false;
    Setup();
    // The claims about functions, each checked where it is defined.
    StringSet<> Claimed;
    for (const auto &E : S.StartupHelpers)
      Claimed.insert(E.getKey());
    for (const auto &E : S.Fresh)
      Claimed.insert(E.getKey());
    for (const auto &E : S.LockScopedHelpers)
      Claimed.insert(E.getKey());
    for (const auto &E : Claimed) {
      Function *F = Mod.getFunction(E.getKey());
      if (!F || F->isDeclaration())
        continue;
      St.Refusals.clear();
      St.FreshCands.clear();
      St.HelperCallCands.clear();
      phaseCheckHelpers(*F);
      if (St.Refusals.empty())
        continue;
      bool Asked = false;
      auto NameOk = [&](StringRef N) {
        const Function *F = Mod.getFunction(N);
        return F && phaseDeriveNameOk(*F);
      };
      for (const auto &C : St.FreshCands)
        if (!S.Fresh.contains(C.getKey()) && !BadFresh.contains(C.getKey()) &&
            NameOk(C.getKey())) {
          S.Fresh.insert(C.getKey());
          Asked = Changed = true;
        }
      if (S.StartupHelpers.contains(E.getKey()))
        for (const auto &C : St.HelperCallCands)
          if (!S.StartupHelpers.contains(C.getKey()) &&
              !BadHelpers.contains(C.getKey()) && NameOk(C.getKey())) {
            S.StartupHelpers.insert(C.getKey());
            Asked = Changed = true;
          }
      if (Asked)
        continue;
      Notes.push_back("dropped " + E.getKey().str() + ": " + St.Refusals.front());
      if (S.StartupHelpers.erase(E.getKey()))
        BadHelpers.insert(E.getKey());
      if (S.Fresh.erase(E.getKey()))
        BadFresh.insert(E.getKey());
      if (S.LockScopedHelpers.erase(E.getKey()))
        BadLsHelpers.insert(E.getKey());
      Changed = true;
    }
    // Lock scope over every function that touches a lock-scoped global.
    if (!S.LockScoped.empty())
      for (Function &F : Mod) {
        if (F.isDeclaration())
          continue;
        St.Refusals.clear();
        St.HelperCands.clear();
        St.FreshCands.clear();
        PhaseLsInsts.clear();
        PhaseNoSkipInsts.clear();
        phaseLockScope(F);
        if (St.Refusals.empty())
          continue;
        bool Asked = false;
        auto NameOk = [&](StringRef N) {
          const Function *Fn = Mod.getFunction(N);
          return Fn && phaseDeriveNameOk(*Fn);
        };
        for (const auto &[C, A] : St.HelperCands)
          if (!BadLsHelpers.contains(C) && NameOk(C) &&
              !is_contained(S.LockScopedHelpers[C], A)) {
            S.LockScopedHelpers[C].push_back(A);
            Asked = true;
          }
        for (const auto &C : St.FreshCands)
          if (!S.Fresh.contains(C.getKey()) && !BadFresh.contains(C.getKey()) &&
              NameOk(C.getKey())) {
            S.Fresh.insert(C.getKey());
            Asked = true;
          }
        if (Asked) {
          Changed = true;
          continue;
        }
        // Refused for another reason: the lock-scoped global F touches whose
        // scope alone makes the refusal; failing one, all F touches.
        const std::string Why = St.Refusals.front();
        SmallVector<std::string, 4> Touched;
        for (Instruction &I : instructions(F))
          for (const Value *Op : I.operands())
            if (auto *G = dyn_cast<GlobalVariable>(getUnderlyingObject(Op));
                G && S.LockScoped.count(G->getName()) &&
                !is_contained(Touched, G->getName().str()))
              Touched.push_back(G->getName().str());
        SmallVector<std::string, 4> Culprits;
        for (const std::string &G : Touched) {
          const std::string Mx = S.LockScoped[G];
          S.LockScoped.erase(G);
          St.Refusals.clear();
          phaseLockScope(F);
          const bool Clears = St.Refusals.empty();
          S.LockScoped[G] = Mx;
          if (Clears)
            Culprits.push_back(G);
        }
        // No single culprit: the candidates not yet through a whole pass go
        // first; all of them only if every one had been.
        if (Culprits.empty())
          for (const std::string &G : Touched)
            if (!Validated.contains(G))
              Culprits.push_back(G);
        if (Culprits.empty())
          Culprits = Touched;
        for (const std::string &G : Culprits) {
          Notes.push_back("lock scope of " + G + " dropped in " +
                          F.getName().str() + ": " + Why);
          BadLs.insert({G, S.LockScoped[G]});
          NoLs.insert({G, S.LockScoped[G]});
          S.LockScoped.erase(G);
        }
        Changed = true;
      }
    if (Changed)
      continue;
    for (const auto &E : S.LockScoped)
      Validated.insert(E.getKey());
    if (ProposeLs())
      continue;
    // The start regions.
    for (Function *R : Routines) {
      St.Refusals.clear();
      PhaseLsInsts.clear();
      PhaseNoSkipInsts.clear();
      phaseLockScope(*R);
      std::vector<std::pair<Instruction *, bool>> Fails;
      PhaseFailsOut = &Fails;
      phaseStartRegion(*R, /*Latches=*/false);
      PhaseFailsOut = nullptr;
      // The region's blocks, those holding a failure other than a read of a
      // global (which an exclusion may yet admit) or a helper's argument, and
      // those holding a release.
      SmallPtrSet<const BasicBlock *, 32> Bad, Ends;
      for (Instruction *I : PhaseRegionEnds)
        Ends.insert(I->getParent());
      auto GlobalRead = [&](Instruction *I, GlobalVariable *&G, int64_t &Off,
                            uint64_t &Size) {
        auto *LI = dyn_cast<LoadInst>(I);
        if (!LI)
          return false;
        APInt O(DL.getIndexTypeSizeInBits(LI->getPointerOperandType()), 0);
        G = dyn_cast<GlobalVariable>(
            LI->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, O, true));
        Off = O.getSExtValue();
        Size = DL.getTypeStoreSize(LI->getType());
        return G && !G->isDeclaration() && Off >= 0;
      };
      for (const auto &[I, Cond] : Fails) {
        GlobalVariable *G;
        int64_t Off;
        uint64_t Size;
        if (!Cond && !GlobalRead(I, G, Off, Size))
          Bad.insert(I->getParent());
      }
      // A read is excluded only on a path from the entry to a release that no
      // other failure blocks: one an error path alone reaches stays a latch.
      auto Clean = [&](const BasicBlock *B) {
        if (Bad.contains(B))
          return false;
        SmallPtrSet<const BasicBlock *, 32> Fwd{B}, Back{B};
        SmallVector<const BasicBlock *, 16> W{B};
        bool ReachesEnd = Ends.contains(B);
        while (!W.empty() && !ReachesEnd) {
          const BasicBlock *X = W.pop_back_val();
          for (const BasicBlock *Y : successors(X))
            if (!Bad.contains(Y) && Fwd.insert(Y).second) {
              if (Ends.contains(Y))
                ReachesEnd = true;
              W.push_back(Y);
            }
        }
        if (!ReachesEnd)
          return false;
        W = {B};
        while (!W.empty()) {
          const BasicBlock *X = W.pop_back_val();
          if (X->isEntryBlock())
            return true;
          for (const BasicBlock *Y : predecessors(X))
            if (!Bad.contains(Y) && !Ends.contains(Y) && Back.insert(Y).second)
              W.push_back(Y);
        }
        return false;
      };
      for (const auto &[I, Cond] : Fails) {
        if (Cond)
          continue;
        // A call to a function defined here: a startup-helper candidate.
        if (auto *CB = dyn_cast<CallBase>(I)) {
          const Function *C = CB->getCalledFunction();
          if (C && !C->isDeclaration() && !C->isIntrinsic() &&
              !BadHelpers.contains(C->getName()) &&
              !S.StartupHelpers.contains(C->getName()) && phaseDeriveNameOk(*C)) {
            S.StartupHelpers.insert(C->getName());
            Changed = true;
          }
          continue;
        }
        // An access to a static global of the routine's unit, possibly under
        // a static mutex of that unit: a lock-scope candidate.
        if (const Value *Ptr = getLoadStorePointerOperand(I)) {
          const GlobalVariable *EG;
          (void)phaseElementIndex(Ptr, EG, DL);
          auto *G = const_cast<GlobalVariable *>(EG);
          bool Tried = false;
          if (G && G->hasLocalLinkage() && !G->isConstant() &&
              !S.LockScoped.count(G->getName()) && !AdmittedG.contains(G))
            for (GlobalVariable *Mx : UnitMutexes.lookup(phaseUnitOf(*G))) {
              const std::pair<std::string, std::string> Cand{
                  G->getName().str(), Mx->getName().str()};
              if (Mx == G || TriedLs.count(Cand) || NoLs.count(Cand))
                continue;
              TriedLs.insert(Cand);
              S.LockScoped[G->getName()] = Mx->getName().str();
              Tried = Changed = true;
              break;
            }
          if (Tried)
            continue;
        }
        GlobalVariable *G;
        int64_t Off;
        uint64_t Size;
        if (!GlobalRead(I, G, Off, Size) || !Clean(I->getParent()) ||
            !phaseDeriveNameOk(*G))
          continue;
        const std::string Path = phaseMemberPath(*G, Off, Size);
        if (NoExcl.contains(phaseSourceName(*G) + "." + Path))
          continue;
        const auto Key = std::make_tuple(phaseSourceName(*G), uint64_t(Off), Size);
        if (Excl.count(Key))
          continue;
        Excl.insert(Key);
        PhaseSpec::ObjRef Ref{phaseSourceName(*G), Path, std::nullopt};
        if (!Path.empty()) {
          // The member as the spec names it, at the place it was read.
          std::string Why;
          const PhaseLoc L = resolvePhaseRef(Mod, Ref, Why);
          if (!Why.empty() || !L.G) {
            Notes.push_back("no exclusion for " + Ref.Global + "." + Path + ": " + Why);
            continue;
          }
          Ref.At = {L.Offset, L.Size};
        }
        S.Excluded.push_back({Ref, false});
        Changed = true;
      }
    }
    if (!Changed) {
      Settled = true;
      break;
    }
  }
  // A lock scope under which no access lands (every access outside the
  // mutex) gives nothing: drop it, and derive again without it.
  Setup();
  StringMap<unsigned> LsUses;
  for (Function &F : Mod) {
    if (F.isDeclaration())
      continue;
    PhaseLsInsts.clear();
    PhaseNoSkipInsts.clear();
    St.Refusals.clear();
    phaseLockScope(F);
    for (const Instruction *I : PhaseLsInsts) {
      const GlobalVariable *G = nullptr;
      if (const Value *Ptr = getLoadStorePointerOperand(I))
        (void)phaseElementIndex(Ptr, G, DL);
      if (G)
        ++LsUses[G->getName()];
    }
  }
  for (const auto &E : S.LockScoped)
    if (!LsUses.lookup(E.getKey())) {
      NoLs.insert({E.getKey().str(), E.getValue()});
      Again = true;
    }
  // A routine is named (latches in front of what fails) only if some path
  // from its entry to a release passes no failure but a helper's argument:
  // one that fails on every start would turn the guard off every run.
  for (Function *R : Routines) {
    PhaseLsInsts.clear();
    PhaseNoSkipInsts.clear();
    St.Refusals.clear();
    phaseLockScope(*R);
    std::vector<std::pair<Instruction *, bool>> Fails;
    PhaseFailsOut = &Fails;
    phaseStartRegion(*R, /*Latches=*/false);
    PhaseFailsOut = nullptr;
    SmallPtrSet<const BasicBlock *, 32> Bad, Ends;
    for (Instruction *I : PhaseRegionEnds)
      Ends.insert(I->getParent());
    for (const auto &[I, Cond] : Fails)
      if (!Cond)
        Bad.insert(I->getParent());
    bool Clean = false;
    SmallPtrSet<const BasicBlock *, 32> Seen{&R->getEntryBlock()};
    SmallVector<const BasicBlock *, 16> W{&R->getEntryBlock()};
    while (!W.empty() && !Clean) {
      const BasicBlock *X = W.pop_back_val();
      if (Bad.contains(X))
        continue;
      if (Ends.contains(X)) {
        Clean = true;
        break;
      }
      for (const BasicBlock *Y : successors(X))
        if (Seen.insert(Y).second)
          W.push_back(Y);
    }
    if (!Clean) {
      NoRoutine.insert(R->getName());
      Again = true;
      Notes.push_back("start-routine " + R->getName().str() +
                      " left to the automatic rule: no clean start");
    }
  }

  // Config tables: a global whose initializer holds the address of an
  // excluded member, at a constant field of its entries.
  StringMap<SmallVector<std::string, 2>> TableExcl;
  for (const auto &RA : S.Excluded) {
    const PhaseSpec::ObjRef &R = RA.first;
    std::string Why;
    const PhaseLoc L = resolvePhaseRef(Mod, R, Why);
    if (!Why.empty() || !L.G)
      continue;
    for (GlobalVariable &T : Mod.globals()) {
      if (!T.hasInitializer() || &T == L.G)
        continue;
      bool Holds = false;
      // Walk the initializer for a pointer into [Offset, Offset+Size) of L.G.
      std::function<void(const Constant *, uint64_t)> Walk =
          [&](const Constant *C, uint64_t At) {
            if (Holds)
              return;
            if (C->getType()->isPointerTy()) {
              APInt O(DL.getIndexTypeSizeInBits(C->getType()), 0);
              const Value *B = C->stripAndAccumulateConstantOffsets(DL, O, true);
              if (B == L.G && O.getZExtValue() >= L.Offset &&
                  O.getZExtValue() < L.Offset + L.Size) {
                uint64_t Stride, Count;
                std::string W;
                if (!phaseTableLayout(T, Stride, Count, W) || !Stride)
                  return;
                const std::string Field =
                    phaseMemberPath(T, (At % Stride), DL.getPointerSize());
                const std::string Top = StringRef(Field).split('.').first.str();
                if (!Top.empty() && !S.ConfigTables.count(phaseSourceName(T)))
                  S.ConfigTables[phaseSourceName(T)] = Top;
                TableExcl[phaseSourceName(T)].push_back(R.Global + "." + R.Field);
                Holds = true;
              }
              return;
            }
            if (const auto *CS = dyn_cast<ConstantStruct>(C)) {
              const StructLayout *SL = DL.getStructLayout(CS->getType());
              for (unsigned K = 0; K < CS->getNumOperands(); ++K)
                Walk(CS->getOperand(K), At + SL->getElementOffset(K));
            } else if (const auto *CA = dyn_cast<ConstantArray>(C)) {
              const uint64_t ES = DL.getTypeAllocSize(CA->getType()->getElementType());
              for (unsigned K = 0; K < CA->getNumOperands(); ++K)
                Walk(CA->getOperand(K), At + K * ES);
            }
          };
      Walk(T.getInitializer(), 0);
    }
  }

  // A derived table is kept only if every unit's use check accepts it (the
  // check config.c's compile runs, over the whole program here) and, under
  // -tsan-phase-config-table-proof, the whole-program proof proves it (A60
  // M1). Otherwise the exclusions that named it are dropped (their reads keep
  // their latches) and the derivation starts again.
  for (const auto &E : S.ConfigTables) {
    if (Base.ConfigTables.count(E.getKey()))
      continue;
    PhaseSpec One;
    One.ConfigTables[E.getKey()] = E.getValue();
    St.Refusals.clear();
    SmallPtrSet<const Value *, 16> Checked;
    phaseCheckConfigTable(Mod, One, Checked, /*OnlyUnit=*/true);
    std::string Why = St.Refusals.empty() ? "" : St.Refusals.front();
    if (Why.empty() && ClPhaseConfigTableProof) {
      GlobalVariable *TG = Mod.getGlobalVariable(E.getKey(), true);
      const auto F = TG ? phaseConfigField(Mod, S, E.getKey()) : std::nullopt;
      if (!TG || !F ||
          !phaseProveConfigTable(Mod, *TG, F->first, F->second, Why))
        Why = "not proved over the whole program: " +
              (Why.empty() ? std::string("the table or its field is not found")
                           : Why);
    }
    if (Why.empty())
      continue;
    for (const std::string &X : TableExcl.lookup(E.getKey()))
      NoExcl.insert(X);
    Notes.push_back("config-table " + E.getKey().str() +
                    " dropped with its exclusions: " + Why);
    Again = true;
  }
  // The checks the derivation does not iterate on, over the final spec: the
  // escapes of every spec object, every claim and every lock scope (A60 M2).
  // A refusal a single derived exclusion or lock scope causes drops it and
  // starts again; any other leaves no derived spec.
  bool Refused = false;
  std::string RefusedWhy;
  if (!Again) {
    auto Validate = [&] {
      Setup();
      St.Refusals.clear();
      phaseCheckEscapes(Mod, S);
      SmallPtrSet<const Value *, 16> Checked;
      phaseCheckConfigTable(Mod, S, Checked, /*OnlyUnit=*/true);
      for (Function &F : Mod) {
        if (F.isDeclaration())
          continue;
        PhaseLsInsts.clear();
        PhaseNoSkipInsts.clear();
        phaseCheckHelpers(F);
        phaseLockScope(F);
      }
      return St.Refusals.empty() ? std::string() : St.Refusals.front();
    };
    if (std::string Why = Validate(); !Why.empty()) {
      bool Found = false;
      for (size_t K = 0; K < S.Excluded.size() && !Found; ++K) {
        const PhaseSpec::ObjRef &R = S.Excluded[K].first;
        if (none_of(Base.Excluded, [&](const auto &E) {
              return E.first.Global == R.Global && E.first.Field == R.Field;
            })) {
          const auto Saved = S.Excluded[K];
          S.Excluded.erase(S.Excluded.begin() + K);
          if (Validate().empty()) {
            NoExcl.insert(Saved.first.Global + "." + Saved.first.Field);
            Notes.push_back("exclusion " + Saved.first.Global + "." +
                            Saved.first.Field + " dropped: " + Why);
            Found = true;
          }
          S.Excluded.insert(S.Excluded.begin() + K, Saved);
        }
      }
      for (auto It = S.LockScoped.begin(); It != S.LockScoped.end() && !Found;
           ++It) {
        if (Base.LockScoped.count(It->getKey()))
          continue;
        const std::string G = It->getKey().str(), Mx = It->getValue();
        S.LockScoped.erase(G);
        if (Validate().empty()) {
          NoLs.insert({G, Mx});
          Notes.push_back("lock scope of " + G + " dropped: " + Why);
          Found = true;
        }
        S.LockScoped[G] = Mx;
        if (Found)
          break;
        It = S.LockScoped.find(G);
      }
      if (Found)
        Again = true;
      else {
        Refused = true;
        RefusedWhy = Why;
      }
    }
  }

  // The derived lines, in the spec's syntax.
  std::vector<std::string> Out;
  if (!Settled)
    Out.push_back("# error: the derivation did not settle in 32 iterations");
  if (Refused)
    Out.push_back("# error: the derived spec is refused: " + RefusedWhy);
  auto Fn = [&](StringRef IRName) {
    const Function *F = Mod.getFunction(IRName);
    return F ? phaseSourceName(*F) : IRName.str();
  };
  auto GV = [&](StringRef IRName) {
    const GlobalVariable *G = Mod.getGlobalVariable(IRName, true);
    return G ? phaseSourceName(*G) : IRName.str();
  };
  for (const auto &E : S.StartRoutines)
    if (!Base.StartRoutines.contains(E.getKey()))
      Out.push_back("start-routine " + Fn(E.getKey()));
  for (const auto &E : S.StartupHelpers)
    if (!Base.StartupHelpers.contains(E.getKey()))
      Out.push_back("startup-helper " + Fn(E.getKey()));
  for (const auto &RA : S.Excluded) {
    const PhaseSpec::ObjRef &R = RA.first;
    const bool All = RA.second;
    if (none_of(Base.Excluded, [&](const auto &E) {
          return E.first.Global == R.Global && E.first.Field == R.Field &&
                 E.second == All;
        }))
      Out.push_back(std::string(All ? "exclude-all " : "exclude-writes ") +
                    R.Global + (R.Field.empty() ? "" : "." + R.Field) +
                    (R.At ? " @" + std::to_string(R.At->first) + ":" +
                                std::to_string(R.At->second)
                          : ""));
  }
  for (const auto &E : S.ConfigTables)
    if (!Base.ConfigTables.count(E.getKey()))
      Out.push_back("config-table " + E.getKey().str() +
                    (E.getValue().empty() ? "" : " " + E.getValue()));
  for (const auto &E : S.LockScoped)
    if (!Base.LockScoped.count(E.getKey()))
      Out.push_back("lock-scoped " + GV(E.getKey()) + " " + GV(E.getValue()));
  for (const auto &E : S.LockScopedHelpers)
    for (unsigned A : E.getValue())
      Out.push_back("lock-scoped-helper " + Fn(E.getKey()) + " " +
                    std::to_string(A));
  for (const auto &E : S.Fresh)
    if (!Base.Fresh.contains(E.getKey()))
      Out.push_back("fresh " + Fn(E.getKey()));
  // The latches each routine's region keeps under the derived spec.
  Setup();
  for (Function *R : Routines) {
    PhaseLsInsts.clear();
    PhaseNoSkipInsts.clear();
    St.Refusals.clear();
    phaseLockScope(*R);
    std::vector<std::pair<Instruction *, bool>> Fails;
    PhaseFailsOut = &Fails;
    const unsigned N = phaseStartRegion(*R, /*Latches=*/false);
    PhaseFailsOut = nullptr;
    Out.push_back("# " + phaseSourceName(*R) + ": " + std::to_string(N) +
                  " latch(es)");
    for (const auto &[I, Cond] : Fails) {
      std::string Txt;
      raw_string_ostream OS(Txt);
      I->print(OS);
      const DebugLoc &DLoc = I->getDebugLoc();
      Out.push_back("#   " + std::string(Cond ? "if-nonnull " : "") +
                    (DLoc ? (DLoc->getFilename() + ":" + Twine(DLoc.getLine()) +
                             " ").str()
                          : std::string()) +
                    StringRef(Txt).trim().substr(0, 110).str());
    }
  }
  for (const std::string &N : Notes)
    Out.push_back("# note: " + N);
  return Out;
}

/// A signal handler that returns (spec "handler"), and any function such a
/// handler calls: on the paths that return, it may read only excluded objects
/// (whose writes the main thread keeps checked), frozen pointees, its own
/// arguments' pointees and its stack, write only objects excluded for every
/// access and its stack (or its arguments' pointees, which its callers check
/// to be their stack), and call only phaseLibcOk functions and other handlers.
/// Paths that end in exit or abort are left to ASYNC-TERM.
bool ThreadSanitizer::phaseCheckHandler(Function &F) {
  const PhaseSpec *Spec = phaseSpec();
  if (!Spec->Handlers.contains(F.getName()) || F.isDeclaration())
    return false;
  if (F.isInterposable() || !F.hasExactDefinition()) {
    phaseRefuse(*M, "handler " + F.getName() +
                        " may be replaced at link time");
    return false;
  }
  const DataLayout &DL = M->getDataLayout();
  SmallPtrSet<const BasicBlock *, 16> CanReturn;
  SmallVector<const BasicBlock *, 8> Work;
  for (BasicBlock &BB : F)
    if (isa<ReturnInst>(BB.getTerminator()))
      CanReturn.insert(&BB), Work.push_back(&BB);
  while (!Work.empty())
    for (const BasicBlock *P : predecessors(Work.pop_back_val()))
      if (CanReturn.insert(P).second)
        Work.push_back(P);
  auto FrozenLoad = [&](const Value *V) {
    auto *LI = dyn_cast<LoadInst>(V);
    if (!LI)
      return false;
    for (const PhaseSpec::ObjRef &R : Spec->Frozen) {
      std::string Why;
      const PhaseLoc L = resolvePhaseRef(*M, R, Why);
      if (!L.G)
        continue;
      APInt Off(DL.getIndexTypeSizeInBits(LI->getPointerOperand()->getType()), 0);
      if (LI->getPointerOperand()->stripAndAccumulateConstantOffsets(DL, Off, true) ==
              L.G &&
          Off.getZExtValue() == L.Offset)
        return true;
    }
    return false;
  };
  auto Refuse = [&](const Instruction &I, const Twine &What) {
    std::string Where;
    if (const DebugLoc &D = I.getDebugLoc())
      Where = (Twine(" (line ") + Twine(D.getLine()) + ")").str();
    phaseRefuse(*M, "handler " + F.getName() + " " + What + Where);
    return false;
  };
  // A handler that cannot return, or that leaves by a long jump, keeps T quiet
  // on paths the check below does not see (A45b H3).
  if (!CanReturn.count(&F.getEntryBlock()))
    return Refuse(F.getEntryBlock().front(), "has no path that returns");
  static const StringSet<> LongJumps = {"longjmp", "_longjmp", "siglongjmp",
                                        "__longjmp_chk"};
  for (Instruction &I : instructions(F))
    if (const auto *CB = dyn_cast<CallBase>(&I))
      if (const Function *Callee = CB->getCalledFunction();
          Callee && LongJumps.contains(Callee->getName()))
        return Refuse(I, "leaves by " + Callee->getName());
  // What a library call or a memory intrinsic may read or write through a
  // pointer argument (A45b H3, as R2): to write, this thread's own stack; to
  // read, also constant data, a frozen pointee or a pointer the handler was
  // given (its callers are checked to give only stack or constant data).
  static const StringSet<> ReadOnlyArgs = {
      "strlen",  "strnlen", "strcmp",  "strncmp", "strcasecmp", "strncasecmp",
      "strchr",  "strrchr", "strstr",  "strspn",  "strcspn",    "memcmp",
      "memchr",  "atoi",    "atol",    "atoll",   "open",       "open64",
      "write",   "fopen",   "fopen64", "fputs",   "printf"};
  auto WriteOk = [&](const Value *A) {
    return phaseLibArgOk(A, &Spec->Handlers);
  };
  auto ReadOk = [&](const Value *A) {
    if (WriteOk(A))
      return true;
    SmallVector<const Value *, 4> Objs;
    getUnderlyingObjects(A, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
    return !Objs.empty() && llvm::all_of(Objs, [&](const Value *O) {
      const auto *GV = dyn_cast<GlobalVariable>(O);
      return isa<Argument>(O) || FrozenLoad(O) || (GV && GV->isConstant());
    });
  };
  auto PassThrough = [](const Value *A) {
    SmallVector<const Value *, 4> Objs;
    getUnderlyingObjects(A, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
    return !Objs.empty() &&
           llvm::all_of(Objs, [](const Value *O) { return isa<Argument>(O); });
  };
  for (BasicBlock &BB : F) {
    if (!CanReturn.count(&BB))
      continue;
    for (Instruction &I : BB) {
      if (I.isDebugOrPseudoInst())
        continue;
      if (Value *Ptr = const_cast<Value *>(getLoadStorePointerOperand(&I))) {
        const uint64_t Size = DL.getTypeStoreSize(getLoadStoreType(&I));
        const Value *Obj = getUnderlyingObject(Ptr);
        if (phaseStackLocal(Ptr) || isa<Argument>(Obj))
          continue;
        if (isa<LoadInst>(I) &&
            (phaseOnlyExcluded(Ptr, Size, /*NeedAll=*/false) || FrozenLoad(Obj) ||
             (isa<GlobalVariable>(Obj) && cast<GlobalVariable>(Obj)->isConstant())))
          continue;
        if (isa<StoreInst>(I) && phaseOnlyExcluded(Ptr, Size, /*NeedAll=*/true))
          continue;
        return Refuse(I, isa<LoadInst>(I) ? "reads memory the main thread "
                                            "may skip writing"
                                          : "writes memory the main thread "
                                            "may skip reading");
      }
      if (isa<AtomicRMWInst>(I) || isa<AtomicCmpXchgInst>(I))
        return Refuse(I, "has an atomic read-modify-write");
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB || isa<DbgInfoIntrinsic>(CB) || phaseLatchIfCall(CB))
        continue;
      const Function *Callee = CB->getCalledFunction();
      if (auto *MI = dyn_cast<MemIntrinsic>(CB)) {
        if (!WriteOk(MI->getDest()) ||
            (isa<MemTransferInst>(MI) &&
             !ReadOk(cast<MemTransferInst>(MI)->getSource())))
          return Refuse(I, "copies to or from memory the main thread may "
                           "skip");
        continue;
      }
      if (Callee && Callee->isIntrinsic())
        continue;
      if (Callee && phaseLibcOk(Callee->getName())) {
        const bool RO = ReadOnlyArgs.contains(Callee->getName());
        for (const Value *A : phaseCallPtrArgs(*CB))
          if (!(RO ? ReadOk(A) : WriteOk(A)))
            return Refuse(I, "passes a shared pointer to " + Callee->getName());
        continue;
      }
      if (Callee && Spec->Handlers.contains(Callee->getName())) {
        for (const Value *A : phaseCallPtrArgs(*CB))
          if (!WriteOk(A) && !phaseConstData(A) && !PassThrough(A))
            return Refuse(I, "passes a shared pointer to " + Callee->getName());
        continue;
      }
      if (CB->isInlineAsm())
        return Refuse(I, "runs inline assembly");
      return Refuse(I, "calls " + (Callee ? Callee->getName()
                                          : StringRef("through a pointer")));
    }
  }
  // The paths that cannot return are left to the run-time check: entering one
  // ends T's quiet period, loudly if M skips (A45b R3).
  FunctionCallee QuietEnd = phaseEntry(*M, "__tsan_phase_quiet_end",
                                       Type::getVoidTy(M->getContext()));
  for (BasicBlock &BB : F)
    if (!CanReturn.count(&BB) &&
        llvm::any_of(predecessors(&BB), [&](const BasicBlock *P) {
          return CanReturn.count(P) > 0;
        }))
      IRBuilder<>(&*BB.getFirstInsertionPt()).CreateCall(QuietEnd);
  return true;
}

/// A frozen pointer member (spec "frozen"): its pointee is written through no
/// pointer loaded from it, in any module; such a pointer goes only to library
/// functions of phaseLibcOk.
void ThreadSanitizer::phaseCheckFrozen(Function &F) {
  const PhaseSpec *Spec = phaseSpec();
  if (Spec->Frozen.empty() || F.isDeclaration())
    return;
  const DataLayout &DL = M->getDataLayout();
  SmallVector<PhaseLoc, 2> Locs;
  for (const PhaseSpec::ObjRef &R : Spec->Frozen) {
    std::string Why;
    const PhaseLoc L = resolvePhaseRef(*M, R, Why);
    if (!Why.empty())
      return phaseRefuse(*M, Why);
    if (L.G)
      Locs.push_back(L);
  }
  if (Locs.empty())
    return;
  SmallPtrSet<const Value *, 8> Frozen;
  for (Instruction &I : instructions(F))
    if (auto *LI = dyn_cast<LoadInst>(&I); LI && LI->getType()->isPointerTy()) {
      APInt Off(DL.getIndexTypeSizeInBits(LI->getPointerOperand()->getType()), 0);
      const Value *Base = LI->getPointerOperand()->stripAndAccumulateConstantOffsets(
          DL, Off, true);
      for (const PhaseLoc &L : Locs)
        if (Base == L.G && Off.getZExtValue() == L.Offset)
          Frozen.insert(LI);
    }
  if (Frozen.empty())
    return;
  for (Instruction &I : instructions(F)) {
    if (auto *SI = dyn_cast<StoreInst>(&I)) {
      if (Frozen.count(getUnderlyingObject(SI->getPointerOperand())))
        return phaseRefuse(*M, F.getName() + " writes through a frozen pointer");
      continue;
    }
    if (isa<AtomicRMWInst>(I) || isa<AtomicCmpXchgInst>(I)) {
      if (Frozen.count(getUnderlyingObject(getPointerOperand(&I))))
        return phaseRefuse(*M, F.getName() + " writes through a frozen pointer");
      continue;
    }
    auto *CB = dyn_cast<CallBase>(&I);
    if (!CB)
      continue;
    // A copy or fill into the pointee writes it: with the range skip on, M's
    // would go unchecked while an attested handler reads the bytes without
    // ending its quiet period (A47a M2). Reading from it is fine.
    if (auto *MI = dyn_cast<MemIntrinsic>(CB)) {
      if (Frozen.count(getUnderlyingObject(MI->getDest())))
        return phaseRefuse(*M, F.getName() + " writes through a frozen pointer "
                                             "with " +
                                   MI->getCalledFunction()->getName());
      continue;
    }
    // A library call may only read a frozen pointee (free writes it too).
    static const StringSet<> Reads = {
        "strlen", "strnlen",    "strcmp", "strncmp", "strcasecmp",
        "strncasecmp", "strchr", "strrchr", "strstr", "strspn",
        "strcspn", "memcmp",    "memchr", "atoi",    "atol",
        "atoll",   "open",      "open64", "fopen",   "fopen64",
        "write",   "fputs",     "printf", "fprintf"};
    const Function *Callee = CB->getCalledFunction();
    for (const Value *A : CB->args())
      if (Frozen.count(getUnderlyingObject(A)) &&
          !(Callee && (Reads.contains(Callee->getName()) ||
                       Callee->isIntrinsic())))
        return phaseRefuse(*M, F.getName() + " passes a frozen pointer to " +
                                   (Callee ? Callee->getName()
                                           : StringRef("a call through a "
                                                       "pointer")));
  }
}

/// The latches guarded by a pointer being non-null (split, so that only the
/// non-null path takes the call).
void ThreadSanitizer::phaseInsertCondLatches() {
  if (PhaseCondLatches.empty())
    return;
  FunctionCallee Latch = phaseEntry(*M, "__tsan_phase_latch_off",
                                    Type::getVoidTy(M->getContext()));
  for (auto [Before, Ptr] : PhaseCondLatches) {
    IRBuilder<> IRB(Before);
    Instruction *Then = SplitBlockAndInsertIfThen(
        IRB.CreateIsNotNull(Ptr), Before->getIterator(), false);
    IRBuilder<>(Then).CreateCall(Latch);
  }
  PhaseCondLatches.clear();
}

/// Phase guard: whether the check of Size bytes at Addr must stay when the
/// main thread skips, as it may touch an excluded object: one at a constant
/// offset in the object's global that overlaps one of its copies, or one that
/// may be in that global at all (through any number of GEPs, phis and selects:
/// every underlying object is looked at, so a store SimplifyCFG sank through a
/// select of two members is recognised, audit A45b H1). Accesses through other
/// pointers cannot reach an excluded object, whose address does not escape
/// (checked separately).
bool ThreadSanitizer::phaseExcluded(Value *Addr, uint64_t Size, bool IsWrite) {
  SmallVector<const Value *, 4> Objs;
  getUnderlyingObjects(Addr, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
  // The config table's module reaches excluded members through pointers it
  // loads from the table: every access there through a loaded pointer stays.
  if (PhaseConfigModule)
    for (const Value *Obj : Objs)
      if (!isa<AllocaInst>(Obj) && !isa<GlobalVariable>(Obj))
        return true;
  if (PhaseExcl.empty())
    return false;
  const DataLayout &DL = M->getDataLayout();
  APInt Off(DL.getIndexTypeSizeInBits(Addr->getType()), 0);
  const Value *Base =
      Addr->stripAndAccumulateConstantOffsets(DL, Off, /*AllowNonInbounds=*/true);
  for (const auto &[L, All] : PhaseExcl) {
    if (!All && !IsWrite)
      continue;
    if (Base != L.G) {
      if (llvm::is_contained(Objs, L.G))
        return true; // may be in the global, at an offset not known here
      continue;
    }
    const int64_t Lo = Off.getSExtValue();
    for (uint64_t K = 0; K < L.Count; ++K) {
      const int64_t CLo = int64_t(L.Offset + K * L.Stride);
      if (Lo < CLo + int64_t(L.Size) && CLo < Lo + int64_t(Size))
        return true;
    }
  }
  return false;
}

/// Phase guard: whether an access of Size bytes at Addr touches only bytes whose
/// accesses by the main thread stay checked: for a read, M's writes (excluded
/// for writes or for all, or registered); for a write (NeedAll), M's reads too
/// (excluded for all, or registered). The start-up region's and a returning
/// handler's acceptance (A53 H1). phaseExcluded answers "may it touch any",
/// which is M's front test; this needs containment: at a constant offset from
/// a global, the whole access inside one copy of such an exclusion; at an
/// unknown offset, every underlying object excluded whole. The config table's
/// module gets no exemption here.
bool ThreadSanitizer::phaseOnlyExcluded(Value *Addr, uint64_t Size,
                                        bool NeedAll) {
  if (PhaseExcl.empty() || !Size)
    return false;
  const DataLayout &DL = M->getDataLayout();
  APInt Off(DL.getIndexTypeSizeInBits(Addr->getType()), 0);
  const Value *Base =
      Addr->stripAndAccumulateConstantOffsets(DL, Off, /*AllowNonInbounds=*/true);
  if (isa<GlobalVariable>(Base)) {
    const int64_t Lo = Off.getSExtValue();
    for (const auto &[L, All] : PhaseExcl) {
      if (L.G != Base || (NeedAll && !All) || !L.Stride || !L.Count)
        continue;
      if (Lo < int64_t(L.Offset))
        continue;
      const uint64_t K = (uint64_t(Lo) - L.Offset) / L.Stride;
      if (K >= L.Count)
        continue;
      const uint64_t CLo = L.Offset + K * L.Stride;
      if (uint64_t(Lo) + Size <= CLo + L.Size)
        return true;
    }
    return false;
  }
  SmallVector<const Value *, 4> Objs;
  getUnderlyingObjects(Addr, Objs, /*LI=*/nullptr, /*MaxLookup=*/0);
  if (Objs.empty())
    return false;
  for (const Value *O : Objs)
    if (!llvm::any_of(PhaseExcl, [&](const auto &E) {
          return E.first.G == O && E.first.Whole && (!NeedAll || E.second);
        }))
      return false;
  return true;
}

void ThreadSanitizer::emitCheck(IRBuilder<> &IRB, Instruction *Access,
                                bool Verified, FunctionCallee OnAccessFunc,
                                Value *Addr, int Idx, bool IsWrite,
                                bool Plain, Instruction *HoistAt) {
  // -tsan-inline-hit-test inlines the test everywhere (or in its chosen
  // loops); -tsan-de-verified only where dominance covers the access.
  bool Wanted =
      Verified || (ClInlineHitTest && (!ClInlineHitTestMaxLoop ||
                                       InlineHitTestSites.contains(Access)));
  // -tsan-inline-hot-list places the tests -tsan-inline-hit-test adds; those
  // -tsan-de-verified makes stay where they are.
  if (Wanted && !Verified)
    if (const HotList *HL = getHotList();
        HL && !HL->contains(Access->getDebugLoc().get())) {
      Wanted = false;
      NumHotListCold++;
    }
  if (!InlineHitTestTarget || !Plain || Idx < 0 ||
      Idx + 1 >= static_cast<int>(kNumberOfAccessSizes) || !Wanted) {
    // R3: where the inline =fs test would skip this access (Plain, sizes 1-8,
    // neither excluded nor kept for a reason of its own), call the phase
    // entry, which skips it on the same bit; every other access keeps its
    // plain entry, checked while the main thread skips. Only here: a
    // loop-guarded access, a batch member, a merged run and a _keep entry
    // never reach this fallback, and the inline test never skips them.
    if (PhaseEntryTarget && Plain && Idx >= 0 &&
        Idx + 1 < static_cast<int>(kNumberOfAccessSizes) &&
        !phaseExcluded(Addr, 1ULL << Idx, IsWrite) &&
        !PhaseNoSkipInsts.count(Access)) {
      OnAccessFunc = IsWrite ? TsanPhaseWrite[Idx] : TsanPhaseRead[Idx];
      NumPhaseEntryCalls++;
    }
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
  // -tsan-phase-hoist-front: branch on the bit as last read before this access
  // (phaseHoistSingle) and load the thread's state only where the test runs.
  Value *Hoisted = nullptr;
  if (ClInlineHitTestSkipSingle == SkipSingle::Fs && !PhaseSingleAt.empty() &&
      !phaseExcluded(Addr, 1ULL << Idx, IsWrite) &&
      !PhaseNoSkipInsts.count(Access))
    Hoisted = PhaseSingleAt.lookup(Access);
  if (Hoisted) {
    Instruction *Term = SplitBlockAndInsertIfThen(
        IRB.CreateICmpEQ(Hoisted, ConstantInt::get(I32, 0), "tsan.multi.h"),
        &*IRB.GetInsertPoint(), /*Unreachable=*/false,
        MDBuilder(C).createLikelyBranchWeights());
    IRB.SetInsertPoint(Term);
    NumSkipSingleTests++;
  }
  Value *Thr = loadThr(IRB, /*Volatile=*/false);
  // DynSTC-RT's single mode (ThreadState::dynstc_single, byte 12): the runtime
  // does nothing for an access then -- a hit returns, and a miss returns in
  // MemoryAccessGivenTest before tracing or checking -- so the test and its
  // miss call, or the miss call alone, are skipped. Read at every test: only
  // this thread writes the flag, inside runtime calls (its start, its own
  // pthread_create, fiber creation and joins, pthread_tryjoin_np and
  // pthread_timedjoin_np included, and fork), and no call lies between this
  // read and the access. Volatile, as the fast state below. Code runs where
  // the flag is clear, so the branch favours the test.
  // =fs reads the flag's copy instead: bit 30 of the fast state, which the
  // runtime writes together with the flag (SetDynstcSingle), so the test adds
  // no load. The bit is Shadow's read bit; a word that carries it reaches the
  // runtime only in single mode, where it is never used.
  constexpr uint64_t SingleBit = 0x40000000;
  auto SkipIfSingle = [&](Value *FS) {
    Value *Single;
    if (ClInlineHitTestSkipSingleUnsoundControl) {
      static bool Warned = false;
      if (!Warned) {
        errs() << "warning: -tsan-inline-hit-test-skip-single-unsound-control "
                  "is UNSOUND; for negative-test controls only\n";
        Warned = true;
      }
      if (!SingleAtEntry) {
        Function &F = *Access->getFunction();
        BasicBlock::iterator IP = F.getEntryBlock().getFirstNonPHIIt();
        while (isa<AllocaInst>(*IP) || isa<DbgInfoIntrinsic>(*IP))
          ++IP;
        IRBuilder<> EB(&*IP);
        Value *ETP = EB.CreateThreadLocalAddress(TsanThreadPlaceholder);
        Value *EThr = Mark(EB.CreateLoad(
            EB.getPtrTy(),
            EB.CreateConstInBoundsGEP1_64(EB.getInt8Ty(), ETP, 40),
            "tsan.thr.entry"));
        if (FS)
          SingleAtEntry = EB.CreateAnd(
              Mark(EB.CreateLoad(I32, EThr, /*isVolatile=*/true,
                                 "tsan.fs.entry")),
              ConstantInt::get(I32, SingleBit), "tsan.single.entry");
        else
          SingleAtEntry = Mark(EB.CreateLoad(
              I32, EB.CreateConstInBoundsGEP1_64(EB.getInt8Ty(), EThr, 12),
              /*isVolatile=*/true, "tsan.single.entry"));
      }
      Single = SingleAtEntry;
    } else if (FS) {
      Single = IRB.CreateAnd(FS, ConstantInt::get(I32, SingleBit),
                             "tsan.single");
    } else {
      Single = Mark(IRB.CreateLoad(
          I32, IRB.CreateConstInBoundsGEP1_64(IRB.getInt8Ty(), Thr, 12),
          /*isVolatile=*/true, "tsan.single"));
    }
    Instruction *Term = SplitBlockAndInsertIfThen(
        IRB.CreateICmpEQ(Single, ConstantInt::get(I32, 0), "tsan.multi"),
        &*IRB.GetInsertPoint(), /*Unreachable=*/false,
        MDBuilder(C).createLikelyBranchWeights());
    IRB.SetInsertPoint(Term);
    NumSkipSingleTests++;
  };
  if (ClInlineHitTestSkipSingle == SkipSingle::Front)
    SkipIfSingle(nullptr);
  // Volatile: a synchronous signal's handler runs at the faulting access, not
  // in a runtime call, and a release there moves the thread's epoch between
  // two tests with no call between them; a reused fast state would then match
  // a record of the old epoch.
  Value *FastState = Mark(IRB.CreateLoad(I32, Thr, /*isVolatile=*/true, "tsan.fs"));
  // The phase guard sets the same bit on the main thread; a check of an
  // excluded object (one a parked thread's region may touch) stays. Bit 30 is
  // also a shadow word's "read" bit: a word built from a fast state that
  // carries it would hit on the thread's own read record and, on a miss, be
  // checked and stored as a read (audit A43, H1). Outside single mode (where
  // the runtime returns before using the word) it is set only by the phase
  // guard, so an excluded access drops it.
  uint32_t Drop = 0;
  if (ClInlineHitTestSkipSingle == SkipSingle::Fs) {
    // A hoisted test has run already; the word still drops the bit, which a
    // shadow word reads as is_read.
    if (!Hoisted && !phaseExcluded(Addr, 1ULL << Idx, IsWrite) &&
        !PhaseNoSkipInsts.count(Access))
      SkipIfSingle(FastState);
    else
      Drop |= 1u << 30;
  }
  // -tsan-phase-quiet-words: the ignore bit (bit 31) is a shadow word's
  // is_atomic; a word that carries it can equal the thread's own atomic record
  // of the same epoch, and the hit would bypass the runtime's trap. Bit 30 goes
  // too, in every module built so, front test or not: the main thread runs such
  // a module's code while it skips, and a word with bit 30 is a read (A43 H1,
  // A45b M2); the runtime returns before using the word in single mode.
  if (ClPhaseQuietWords)
    Drop |= (1u << 31) | (1u << 30);
  if (Drop)
    FastState = IRB.CreateAnd(FastState, uint64_t(uint32_t(~Drop)),
                              Drop & (1u << 31) ? "tsan.fs.word"
                                                : "tsan.fs.noskip");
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
  // =miss: a hit costs nothing more; single mode still runs the test, which
  // always misses there, but not the call.
  if (ClInlineHitTestSkipSingle == SkipSingle::Miss)
    SkipIfSingle(nullptr);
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
    // A cover of deleted checks calls its keep-on-race entry (audit A38, F1).
    if (DEKeepCover.count(I))
      continue;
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

/// -tsan-lo-obj-version: the metadata that marks the plain copy's accesses.
static constexpr StringLiteral kLoObjPlainMD = "tsan.lo.plain";

/// One of the runtime's thread-locals, by its exported name (tsan_rtl.cpp).
/// Code for an executable (a module with a PIE level) names the hidden
/// definition instead: it is dso_local, so the access is local-exec, a fixed
/// offset from the thread pointer. The exported name is a symbol of the
/// dynamic list in every executable, and an access through it loads the offset
/// from the GOT. Code that may go into a shared library keeps the exported
/// name, which is all it can reach.
static GlobalVariable *runtimeTLS(Module &M, StringRef Name, Type *Ty) {
  bool Hidden = ClTlsHidden && M.getPIELevel() != PIELevel::Default;
  std::string N = Hidden ? (Name + "_local").str() : Name.str();
  return cast<GlobalVariable>(M.getOrInsertGlobal(N, Ty, [&] {
    auto *GV = new GlobalVariable(M, Ty, /*isConstant=*/false,
                                  GlobalValue::ExternalLinkage, nullptr, N,
                                  nullptr, GlobalValue::InitialExecTLSModel);
    if (Hidden)
      GV->setVisibility(GlobalValue::HiddenVisibility);
    return GV;
  }));
}

/// One of the runtime's thread-locals for the tests (tsan_rtl.cpp).
static GlobalVariable *loObjTLS(Module &M, StringRef Name, Type *Ty) {
  return runtimeTLS(M, Name, Ty);
}

/// -tsan-lo-obj-spec. Which checked accesses the spec's lock guards, and the
/// run-time tests that decide, per execution, whether their checks run.
///
/// A test at an access A0 loads A0's root's owner and its lock and asks the
/// runtime whether this thread holds the lock. A later access A with the same
/// root reuses it when A0 dominates A and no path from A0 to A, nor from A
/// back to itself, may release a lock (DE's path scan: a release, or a call
/// that may synchronize). Every other access gets its own test. On the
/// function's original CFG, before any instrumentation changes it.
void ThreadSanitizer::planLoObj(Function &F,
                                ArrayRef<InstructionInfo> Accesses,
                                const TargetLibraryInfo &TLI,
                                DominatorTree *DT, LoopInfo *LI,
                                ScalarEvolution *SE) {
  LoObjGuards.clear();
  LoObjGuardOf.clear();
  const LoObjModel &Model = loObjModel(*F.getParent());
  if (!Model.Valid) {
    NumLoObjSpecUnresolved++;
    return;
  }
  // The runtime defines the tests' thread-locals on ELF targets only.
  if (Triple(F.getParent()->getTargetTriple()).isOSDarwin())
    return;
  LoObjClassifier Classify(Model, F.getParent()->getDataLayout());

  // A test answers for the owner field's value and that owner's lock field
  // as they were when it ran. Where this function may write the owner field
  // of an object of a root type, answers are not reused for roots of that
  // type; where it may write the lock field, not at all (audit A24, finding
  // 2). A write of a lock field also clears the thread's cached owner right
  // after it (A24b, N1): a cache hit does not re-read the lock. Writes
  // through untyped pointers are the debug-typing premise's. These fields
  // are written where objects are set up, so little is lost.
  const DataLayout &DL = F.getParent()->getDataLayout();
  SmallDenseSet<unsigned, 4> OwnerWrittenTypes;
  bool LockWritten = false;
  SmallVector<Instruction *, 4> LockWriters;
  // Whether a write through Ptr may reach an owner field (of which root
  // types) or a lock field.
  auto Consider = [&](Value *Ptr, std::optional<uint64_t> Size,
                      SmallDenseSet<unsigned, 4> &OwnerTypes) {
    bool Lock = false;
    SmallVector<const Value *, 4> Objs;
    // A base classify types stands for the object written, with an exact
    // range: a store through a typed merge writes that object's field, and
    // the merge's incoming values are that same object (audit A39, finding
    // 2). Otherwise the underlying objects, whose range is dropped when the
    // base is not one of them.
    if (Value *B = Classify.decompose(Ptr).Base; B && Classify.typeOfBase(B))
      Objs.push_back(B);
    else
      getUnderlyingObjects(Ptr, Objs, /*LI=*/nullptr, /*MaxLookup=*/12);
    for (const Value *O : Objs) {
      const auto K = Classify.typeOfBase(const_cast<Value *>(O));
      if (!K)
        continue;
      const auto &R = Model.Roots[*K];
      std::optional<std::pair<uint64_t, uint64_t>> Range;
      if (Size) {
        const auto D = Classify.decompose(Ptr);
        if (D.Base == O)
          Range = Classify.inBounds(*K, D, *Size);
      }
      auto Hits = [&Range](uint64_t B) {
        return !Range || (Range->first < B + 8 && Range->second > B);
      };
      if (!R.OwnerIsSelf && Hits(R.OwnerOffset))
        OwnerTypes.insert(*K);
      if (R.Name == Model.LockTypeName && Hits(Model.LockOffset))
        Lock = true;
    }
    return Lock;
  };
  for (Instruction &I : instructions(F)) {
    SmallDenseSet<unsigned, 4> OwnerTypes;
    bool Lock = false;
    bool Syncs = false;
    if (auto *SI = dyn_cast<StoreInst>(&I)) {
      Lock = Consider(SI->getPointerOperand(),
                      DL.getTypeStoreSize(SI->getValueOperand()->getType())
                          .getFixedValue(),
                      OwnerTypes);
    } else if (auto *MI = dyn_cast<AnyMemIntrinsic>(&I)) {
      Lock = Consider(MI->getRawDest(), std::nullopt, OwnerTypes);
    } else if (auto *CB = dyn_cast<CallBase>(&I); CB && !CB->onlyReadsMemory()) {
      for (Value *Arg : CB->args())
        if (Arg->getType()->isPointerTy())
          Lock |= Consider(Arg, std::nullopt, OwnerTypes);
      // A call that may synchronize ends reuse where it is already.
      Syncs = classifySyncEffect(CB, TLI, SFI) & (SYNC_RELEASE | SYNC_UNKNOWN);
    }
    if (Lock)
      LockWriters.push_back(&I);
    if (!Syncs) {
      LockWritten |= Lock;
      OwnerWrittenTypes.insert(OwnerTypes.begin(), OwnerTypes.end());
    }
  }

  // No cached answer survives a write of a lock field (A24b, N1): clear it
  // right after each, now, while the writers are the program's own
  // instructions (a memory intrinsic is replaced later). A store and no new
  // block: the planning below still sees the original CFG. Clearing is
  // always safe, so every successor of a terminator gets it.
  for (Instruction *W : LockWriters) {
    SmallVector<BasicBlock::iterator, 2> At;
    if (W->isTerminator()) {
      for (BasicBlock *Succ : successors(W->getParent()))
        if (auto It = Succ->getFirstInsertionPt(); It != Succ->end())
          At.push_back(It);
    } else {
      At.push_back(std::next(W->getIterator()));
    }
    for (BasicBlock::iterator It : At) {
      InstrumentationIRBuilder B(&*It);
      auto *Clear = B.CreateStore(
          Constant::getNullValue(B.getPtrTy()),
          B.CreateThreadLocalAddress(loObjTLS(
              *F.getParent(), "__tsan_lo_obj_cached_owner", B.getPtrTy())));
      Clear->setMetadata(LLVMContext::MD_nosanitize,
                         MDNode::get(F.getContext(), {}));
      // G-EA: a private answer is about the lock field's value too.
      if (loObjPrivateMode()) {
        auto *ClearP = B.CreateStore(
            Constant::getNullValue(B.getPtrTy()),
            B.CreateThreadLocalAddress(loObjTLS(*F.getParent(),
                                                "__tsan_lo_obj_cached_private",
                                                B.getPtrTy())));
        ClearP->setMetadata(LLVMContext::MD_nosanitize,
                            MDNode::get(F.getContext(), {}));
      }
      NumLoObjCacheClears++;
    }
  }

  // A second return from setjmp enters the function past a release that the
  // CFG does not show, with a test's old answer.
  if (functionCallsReturnsTwice(F))
    return;
  std::optional<DominatorTree> LocalDT;
  if (!DT) {
    LocalDT.emplace(F);
    DT = &*LocalDT;
  }
  DenseMap<const Instruction *, unsigned> Order;
  unsigned N = 0;
  for (BasicBlock *BB : ReversePostOrderTraversal<Function *>(&F))
    for (Instruction &I : *BB)
      Order[&I] = N++;

  SmallVector<std::pair<Instruction *, LoObjRoot>, 16> Guarded;
  for (const InstructionInfo &II : Accesses) {
    Instruction *I = II.Inst;
    if (!Order.count(I) || isVtableAccess(I))
      continue;
    if (auto *L = dyn_cast<LoadInst>(I); L && !L->isSimple())
      continue;
    if (auto *S = dyn_cast<StoreInst>(I); S && !S->isSimple())
      continue;
    // The plain copy runs only while the thread holds no mutex: no test.
    if (I->hasMetadata(kLoObjPlainMD))
      continue;
    if (const auto R = Classify.classify(I))
      Guarded.push_back({I, *R});
  }
  llvm::sort(Guarded, [&Order](const auto &A, const auto &B) {
    return Order.lookup(A.first) < Order.lookup(B.first);
  });

  std::optional<raw_fd_ostream> Report;
  if (!ClLoObjReport.empty()) {
    std::error_code EC;
    Report.emplace(ClLoObjReport.getValue(), EC, sys::fs::OF_Append);
    if (EC)
      Report.reset();
  }
  for (const auto &[A, R] : Guarded) {
    int Use = -1;
    for (int G = int(LoObjGuards.size()) - 1; G >= 0 && Use < 0; --G) {
      const LoObjGuard &Cand = LoObjGuards[G];
      if (LockWritten || OwnerWrittenTypes.contains(R.Type) ||
          Cand.Root != R.Root || Cand.Type != R.Type ||
          !DT->dominates(Cand.At, A))
        continue;
      const unsigned Effect =
          scanPaths(Cand.At, A, A, TLI, LI, SE, /*NeedTermination=*/false);
      if (!(Effect & (SYNC_RELEASE | SYNC_UNKNOWN)))
        Use = G;
    }
    if (Use < 0) {
      LoObjGuards.push_back({A, R.Root, R.Type});
      Use = LoObjGuards.size() - 1;
    }
    LoObjGuardOf[A] = Use;
    if (Report) {
      const DebugLoc &Loc = A->getDebugLoc();
      *Report << (Loc ? Loc->getFilename() : StringRef("?")) << ":"
              << (Loc ? Loc.getLine() : 0) << ":" << (Loc ? Loc.getCol() : 0)
              << "\t" << F.getName() << "\t"
              << (isa<StoreInst>(A) ? "write" : "read") << "\t"
              << Model.Roots[R.Type].Name << "\t" << Use << "\n";
    }
  }
}

/// -tsan-lo-obj-spec: each planned test that a wrapped check uses, in front of
/// its access.
///   if the thread holds no mutex (__tsan_lo_obj_any_held == 0): not held
///   owner = root, or the root's owner field
///   else if owner != null && owner == __tsan_lo_obj_cached_owner: held (the
///     runtime said so and the thread has released nothing since)
///   else held = __tsan_lo_obj_held(owner, lock offset, lock is a pointer)
/// The root is the object the access itself touches, or the one its bytes
/// pointer was loaded from, so reading its owner field normally cannot fault
/// (the exception is a root pointer to a smaller object, A24 finding 4). The
/// owner may not be set yet (a cursor being initialised): the runtime reads
/// its lock only inside a live primary-allocator block. Tests whose accesses are all
/// checked another way (merged, loop-guarded, batched, or removed) are not
/// emitted.
void ThreadSanitizer::emitLoObjGuards(Function &F,
                                      ArrayRef<InstructionInfo> Accesses) {
  if (LoObjGuards.empty())
    return;
  SmallVector<bool, 8> Used(LoObjGuards.size(), false);
  for (const InstructionInfo &II : Accesses)
    if (const auto It = LoObjGuardOf.find(II.Inst);
        It != LoObjGuardOf.end() && !II.MergedSize &&
        !LoopGuardFlag.count(II.Inst) && !BatchOf.count(II.Inst))
      Used[It->second] = true;
  const LoObjModel &Model = loObjModel(*F.getParent());
  Module &Mod = *F.getParent();
  LLVMContext &C = F.getContext();
  auto *NoSanitize = MDNode::get(C, {});
  Type *I8 = Type::getInt8Ty(C);
  Type *I32 = Type::getInt32Ty(C);
  Type *Ptr = PointerType::getUnqual(C);
  GlobalVariable *AnyHeld = loObjTLS(Mod, "__tsan_lo_obj_any_held", I32);
  GlobalVariable *Cached = loObjTLS(Mod, "__tsan_lo_obj_cached_owner", Ptr);
  auto Mark = [&](Instruction *I) {
    I->setMetadata(LLVMContext::MD_nosanitize, NoSanitize);
    return I;
  };
  if (LoObjGuards.empty())
    return;
  // G-EA: every test runs (a thread with private owners holds no mutex):
  //   owner = root, or the root's owner field
  //   elide if owner != null and owner == the cached held owner, or if
  //     owner == the cached private owner, the root is that owner or lies in
  //     the root block cached with it, no free of a private owner happened
  //     since (the global epoch), every 'private null' global is still null,
  //     and the owner's lock pointer is still null
  //   else elide = __tsan_lo_obj_held_or_private(owner, lock offset, lock is
  //     a pointer, the conditions, their count, root, the lock type's size)
  // The cached private owner and root block were live primary-allocator
  // blocks of this thread when the runtime cached them, so reading the lock
  // field again cannot fault. A unit that cannot name every condition gets
  // LO-OBJ-G's test below.
  if (loObjPrivateMode() && Model.PrivateOk) {
    Type *I64 = Type::getInt64Ty(C);
    GlobalVariable *CachedP =
        loObjTLS(Mod, "__tsan_lo_obj_cached_private", Ptr);
    // The runtime's kLoObjPrivateRoots {beg, end} pairs (tsan_rtl.h).
    constexpr unsigned LoObjPrivateRoots = 4;
    auto *RootsTy = ArrayType::get(I64, 2 * LoObjPrivateRoots);
    GlobalVariable *CachedRoots =
        loObjTLS(Mod, "__tsan_lo_obj_cached_proots", RootsTy);
    GlobalVariable *CachedEp =
        loObjTLS(Mod, "__tsan_lo_obj_cached_pepoch", I64);
    auto *Epoch = cast<GlobalVariable>(
        Mod.getOrInsertGlobal("__tsan_lo_obj_private_epoch", I64));
    // The conditions for the runtime: {address, size, must be null}.
    StructType *CondTy = StructType::get(C, {Ptr, I64, I64});
    SmallVector<Constant *, 4> Conds;
    for (const auto &PC : Model.PrivateConds)
      Conds.push_back(ConstantStruct::get(
          CondTy, {ConstantExpr::getInBoundsGetElementPtr(
                       I8, PC.GV, ConstantInt::get(I64, PC.Offset)),
                   ConstantInt::get(I64, PC.Size),
                   ConstantInt::get(I64, PC.WantNull)}));
    ArrayType *CondsTy = ArrayType::get(CondTy, Conds.size());
    auto *CondsGV = cast<GlobalVariable>(
        Mod.getOrInsertGlobal("tsan.loobj.private.conds", CondsTy, [&] {
          auto *GV = new GlobalVariable(Mod, CondsTy, /*isConstant=*/true,
                                        GlobalValue::PrivateLinkage,
                                        ConstantArray::get(CondsTy, Conds),
                                        "tsan.loobj.private.conds");
          return GV;
        }));
    for (unsigned GI = 0; GI < LoObjGuards.size(); ++GI) {
      if (!Used[GI])
        continue;
      LoObjGuard &G = LoObjGuards[GI];
      const auto &R = Model.Roots[G.Type];
      if (auto *A = dyn_cast<Argument>(G.Root)) {
        A->removeAttr(Attribute::ReadNone);
        A->removeAttr(Attribute::WriteOnly);
      }
      BasicBlock *Head = G.At->getParent();
      InstrumentationIRBuilder B1(G.At);
      Value *Owner = G.Root;
      if (!R.OwnerIsSelf)
        Owner = Mark(B1.CreateAlignedLoad(
            Ptr, B1.CreateConstInBoundsGEP1_64(I8, G.Root, R.OwnerOffset),
            Align(1), "tsan.loobj.owner"));
      Value *NotNull = B1.CreateIsNotNull(Owner);
      Value *LastH = Mark(B1.CreateLoad(Ptr, B1.CreateThreadLocalAddress(Cached),
                                        "tsan.loobj.cached"));
      Value *LastP = Mark(B1.CreateLoad(
          Ptr, B1.CreateThreadLocalAddress(CachedP), "tsan.loobj.cachedp"));
      Value *HitH = B1.CreateAnd(B1.CreateICmpEQ(Owner, LastH), NotNull);
      Value *IsP = B1.CreateAnd(B1.CreateICmpEQ(Owner, LastP), NotNull,
                                "tsan.loobj.isp");
      // Read only when the owner matched.
      Instruction *TP = SplitBlockAndInsertIfThen(IsP, G.At,
                                                  /*Unreachable=*/false);
      InstrumentationIRBuilder BP(TP);
      // The root is the owner, or lies in one of the cached root blocks
      // (an empty pair {0, 0} holds nothing).
      Value *RootI = BP.CreatePtrToInt(G.Root, I64);
      Value *RootsP = BP.CreateThreadLocalAddress(CachedRoots);
      Value *InRange = BP.CreateICmpEQ(G.Root, Owner);
      for (unsigned K = 0; K < LoObjPrivateRoots; ++K) {
        Value *RB = Mark(BP.CreateAlignedLoad(
            I64, BP.CreateConstInBoundsGEP2_64(RootsTy, RootsP, 0, 2 * K),
            Align(8), "tsan.loobj.prb"));
        Value *RE = Mark(BP.CreateAlignedLoad(
            I64, BP.CreateConstInBoundsGEP2_64(RootsTy, RootsP, 0, 2 * K + 1),
            Align(8), "tsan.loobj.pre"));
        InRange = BP.CreateOr(InRange,
                              BP.CreateAnd(BP.CreateICmpULE(RB, RootI),
                                           BP.CreateICmpULT(RootI, RE)));
      }
      InRange->setName("tsan.loobj.proot");
      Value *EpC = Mark(BP.CreateLoad(I64, BP.CreateThreadLocalAddress(CachedEp),
                                      "tsan.loobj.pepoch"));
      Value *EpG = Mark(BP.CreateAlignedLoad(I64, Epoch, Align(8),
                                             "tsan.loobj.gepoch"));
      Value *Ok =
          BP.CreateAnd(InRange, BP.CreateICmpEQ(EpC, EpG, "tsan.loobj.pepeq"),
                       "tsan.loobj.pok");
      for (const auto &PC : Model.PrivateConds)
        if (PC.WantNull)
          Ok = BP.CreateAnd(
              Ok,
              BP.CreateIsNull(Mark(BP.CreateAlignedLoad(I64, PC.GV, Align(1),
                                                        "tsan.loobj.pnull")),
                              "tsan.loobj.pnullok"),
              "tsan.loobj.pok");
      Value *Lock = Mark(BP.CreateAlignedLoad(
          Ptr, BP.CreateConstInBoundsGEP1_64(I8, Owner, Model.LockOffset),
          Align(1), "tsan.loobj.plock"));
      Ok = BP.CreateAnd(Ok, BP.CreateIsNull(Lock, "tsan.loobj.plockok"),
                        "tsan.loobj.pok");
      PHINode *HitP = PHINode::Create(BP.getInt1Ty(), 2, "tsan.loobj.hitp");
      HitP->insertBefore(G.At->getParent()->begin());
      HitP->addIncoming(BP.getFalse(), Head);
      HitP->addIncoming(Ok, TP->getParent());
      InstrumentationIRBuilder B2(G.At);
      Value *Hit = B2.CreateOr(HitH, HitP, "tsan.loobj.hit");
      BasicBlock *Mid = G.At->getParent();
      Instruction *T2 = SplitBlockAndInsertIfThen(B2.CreateNot(Hit), G.At,
                                                  /*Unreachable=*/false);
      InstrumentationIRBuilder B3(T2);
      Value *Held = B3.CreateICmpNE(
          B3.CreateCall(TsanLoObjHeldOrPrivate,
                        {Owner, B3.getInt64(Model.LockOffset),
                         B3.getInt32(Model.LockIsPointer), CondsGV,
                         B3.getInt64(Conds.size()), G.Root,
                         B3.getInt64(Model.LockTypeSize)}),
          B3.getInt32(0));
      PHINode *Elide = PHINode::Create(B3.getInt1Ty(), 2, "tsan.loobj.elide");
      Elide->insertBefore(G.At->getParent()->begin());
      Elide->addIncoming(B3.getTrue(), Mid);
      Elide->addIncoming(Held, T2->getParent());
      G.Elide = Elide;
      NumLoObjGuards++;
    }
    return;
  }
  for (unsigned GI = 0; GI < LoObjGuards.size(); ++GI) {
    if (!Used[GI])
      continue;
    LoObjGuard &G = LoObjGuards[GI];
    const auto &R = Model.Roots[G.Type];
    InstrumentationIRBuilder IRB(G.At);
    Value *Any = Mark(IRB.CreateLoad(I32, IRB.CreateThreadLocalAddress(AnyHeld),
                                     "tsan.loobj.any"));
    BasicBlock *Head = G.At->getParent();
    Instruction *T1 = SplitBlockAndInsertIfThen(IRB.CreateICmpNE(Any, IRB.getInt32(0)),
                                                G.At, /*Unreachable=*/false);
    InstrumentationIRBuilder B1(T1);
    Value *Owner = G.Root;
    // The test reads through its root; a root argument the body itself
    // never reads (a param directive's) may say it is not read.
    if (auto *A = dyn_cast<Argument>(G.Root)) {
      A->removeAttr(Attribute::ReadNone);
      A->removeAttr(Attribute::WriteOnly);
    }
    if (!R.OwnerIsSelf)
      Owner = Mark(B1.CreateAlignedLoad(
          Ptr, B1.CreateConstInBoundsGEP1_64(I8, G.Root, R.OwnerOffset),
          Align(1), "tsan.loobj.owner"));
    Value *Last = Mark(B1.CreateLoad(Ptr, B1.CreateThreadLocalAddress(Cached),
                                     "tsan.loobj.cached"));
    Value *Hit = B1.CreateAnd(B1.CreateICmpEQ(Owner, Last),
                              B1.CreateIsNotNull(Owner), "tsan.loobj.hit");
    BasicBlock *Mid = T1->getParent();
    Instruction *T2 = SplitBlockAndInsertIfThen(B1.CreateNot(Hit), T1,
                                                /*Unreachable=*/false);
    InstrumentationIRBuilder B2(T2);
    Value *Held = B2.CreateICmpNE(
        B2.CreateCall(TsanLoObjHeld, {Owner, B2.getInt64(Model.LockOffset),
                                      B2.getInt32(Model.LockIsPointer)}),
        B2.getInt32(0));
    PHINode *Inner = PHINode::Create(B2.getInt1Ty(), 2, "tsan.loobj.held");
    Inner->insertBefore(&*T1->getParent()->begin());
    Inner->addIncoming(B2.getTrue(), Mid);
    Inner->addIncoming(Held, T2->getParent());
    PHINode *Elide = PHINode::Create(B2.getInt1Ty(), 2, "tsan.loobj.elide");
    Elide->insertBefore(&*G.At->getParent()->begin());
    Elide->addIncoming(B2.getFalse(), Head);
    Elide->addIncoming(Inner, T1->getParent());
    G.Elide = Elide;
    NumLoObjGuards++;
  }
}

/// A plain load or store, the only accesses a spec lock may guard.
static bool loObjCandidate(const Instruction &I) {
  if (I.hasMetadata(LLVMContext::MD_nosanitize))
    return false;
  if (const auto *L = dyn_cast<LoadInst>(&I))
    return L->isSimple();
  if (const auto *S = dyn_cast<StoreInst>(&I))
    return S->isSimple();
  return false;
}

/// Whether \p F can be given a plain copy, and has an access the spec guards.
static bool loObjVersionable(Function &F, const LoObjModel &Model) {
  if (F.isDeclaration() || !F.hasFnAttribute(Attribute::SanitizeThread) ||
      F.hasFnAttribute(Attribute::Naked) ||
      F.hasFnAttribute(Attribute::DisableSanitizerInstrumentation) ||
      F.isPresplitCoroutine() || F.callsFunctionThatReturnsTwice())
    return false;
  if (llvm::any_of(loObjDirectives(), [&F](const LoObjDirective &D) {
        return D.K == LoObjDirective::NoCopy && D.Type == F.getName();
      }))
    return false;
  LoObjClassifier Classify(Model, F.getParent()->getDataLayout());
  bool Guarded = false;
  unsigned N = 0;
  for (BasicBlock &BB : F) {
    // A block whose address is taken cannot be copied: the copy would have
    // none, and an indirect branch reaches only the original.
    if (BB.hasAddressTaken() || BB.isEHPad())
      return false;
    for (Instruction &I : BB) {
      if (++N > ClLoObjVersionMaxInsts)
        return false;
      // Exception handling, indirect branches and tokens are left alone.
      if (isa<InvokeInst>(I) || isa<CallBrInst>(I) || isa<IndirectBrInst>(I) ||
          I.getType()->isTokenTy())
        return false;
      if (const auto *AI = dyn_cast<AllocaInst>(&I); AI && !AI->isStaticAlloca())
        return false;
      if (const auto *CI = dyn_cast<CallInst>(&I)) {
        if (CI->isMustTailCall())
          return false;
        // The __tsan_disable/__tsan_enable counter runs over the blocks in
        // layout order, so a region left open in the guarded copy would
        // reach into the plain copy after it (audit A25, finding 1).
        if (const Function *Callee = CI->getCalledFunction();
            Callee && (Callee->getName() == "__tsan_disable" ||
                       Callee->getName() == "__tsan_enable"))
          return false;
        if (const auto *II = dyn_cast<IntrinsicInst>(CI);
            II && (II->getIntrinsicID() == Intrinsic::localescape ||
                   II->getIntrinsicID() == Intrinsic::localrecover))
          return false;
      }
      if (!Guarded && loObjCandidate(I))
        Guarded = Classify.classify(&I).has_value();
    }
  }
  return Guarded;
}

/// -tsan-lo-obj-spec's latch directives (audit A39b, B1): a function that
/// reads objects the spec guards without taking their lock calls
/// __tsan_lo_obj_latch at entry, and from then on, for the rest of the
/// process, every test answers "not held" and every check runs. That loses no
/// race with the function's unlocked reads if it takes and releases the
/// owner's lock between its entry and those reads, as sqlite3_serialize does
/// (sqlite3_file_control, then the page_count statement): a store not ordered
/// before such a read lies in a critical section entered after that release;
/// its thread's last unlock cleared its cached owner and ended the reuse of its
/// answers, and the release makes the latch visible to that section's first
/// test (lo-obj-g-design.md 6.16.1).
/// A latch that may not run is a compile error (audit A39c, C1): a copy of the
/// function inlined before this pass has no call, and a module whose objects
/// the spec guards must define the function itself, since no unit can see
/// whether another one gave it its call. The function is kept from being
/// inlined later.
static bool insertLoObjLatches(Module &M) {
  SmallVector<StringRef, 2> Names;
  for (const LoObjDirective &D : loObjDirectives())
    if (D.K == LoObjDirective::Latch)
      Names.push_back(D.Type);
  if (Names.empty())
    return false;
  auto Fail = [](const Twine &Msg) {
    report_fatal_error("-tsan-lo-obj-spec=" + Twine(ClLoObjSpec.getValue()) +
                           ": " + Msg,
                       /*gen_crash_diag=*/false);
  };
  for (Function &F : M)
    for (Instruction &I : instructions(F))
      for (const DILocation *L = I.getDebugLoc().get(); L;
           L = L->getInlinedAt()) {
        const DISubprogram *SP =
            L->getInlinedAt() ? L->getScope()->getSubprogram() : nullptr;
        if (SP && llvm::any_of(Names, [SP](StringRef N) {
              return SP->getName() == N || SP->getLinkageName() == N;
            }))
          Fail("latch function '" + SP->getName() + "' is inlined into '" +
               F.getName() + "', where it would not set the latch; mark it "
               "noinline");
      }
  const bool Guards = loObjModel(M).Valid;
  FunctionCallee Latch;
  bool Changed = false;
  for (StringRef Name : Names) {
    Function *F = M.getFunction(Name);
    if (!F || F->isDeclaration()) {
      if (Guards)
        Fail("latch function '" + Name + "' is not defined in this module, " +
             "whose objects the spec guards");
      continue;
    }
    if (F->hasFnAttribute(Attribute::AlwaysInline))
      Fail("latch function '" + Name + "' is always_inline");
    F->addFnAttr(Attribute::NoInline);
    if (!Latch) {
      // It writes the runtime's latch, the calling thread's cached owner and
      // the private epoch (a release): no memory or nosync attribute.
      LLVMContext &C = M.getContext();
      AttrBuilder B(C);
      B.addAttribute(Attribute::NoUnwind);
      B.addAttribute(Attribute::WillReturn);
      Latch = M.getOrInsertFunction(
          "__tsan_lo_obj_latch",
          AttributeList::get(C, AttributeList::FunctionIndex, B),
          Type::getVoidTy(C));
    }
    BasicBlock::iterator IP = F->getEntryBlock().getFirstNonPHIIt();
    while (isa<AllocaInst>(*IP) || isa<DbgInfoIntrinsic>(*IP))
      ++IP;
    InstrumentationIRBuilder IRB(&*IP);
    IRB.CreateCall(Latch, {});
    Changed = true;
  }
  return Changed;
}

/// Gives \p F its plain copy (see versionLoObjFunctions).
static void versionLoObjFunction(Function &F) {
  LLVMContext &C = F.getContext();
  Type *I32 = Type::getInt32Ty(C);

  // The entry block keeps the static allocas and the declares that describe
  // them, and does nothing else: both copies share them.
  BasicBlock *Entry = &F.getEntryBlock();
  SmallVector<AllocaInst *, 8> Allocas;
  Instruction *FirstOther = nullptr;
  for (Instruction &I : *Entry) {
    if (auto *AI = dyn_cast<AllocaInst>(&I); AI && AI->isStaticAlloca())
      Allocas.push_back(AI);
    else if (!FirstOther)
      FirstOther = &I;
  }
  for (AllocaInst *AI : Allocas)
    if (FirstOther->comesBefore(AI))
      AI->moveBefore(FirstOther);
  BasicBlock *Body = Entry->splitBasicBlock(FirstOther, "tsan.lo.guarded");
  for (AllocaInst *AI : Allocas) {
    for (DbgDeclareInst *DDI : findDbgDeclares(AI))
      DDI->moveBefore(Entry->getTerminator());
    for (DbgVariableRecord *DVR : findDVRDeclares(AI)) {
      DVR->removeFromParent();
      Entry->insertDbgRecordBefore(DVR, Entry->getTerminator()->getIterator());
    }
  }

  // The plain copy of everything else; its accesses get no test.
  SmallVector<BasicBlock *, 0> Orig, Plain;
  for (BasicBlock &BB : F)
    if (&BB != Entry)
      Orig.push_back(&BB);
  ValueToValueMapTy VMap;
  for (BasicBlock *BB : Orig) {
    BasicBlock *NB = CloneBasicBlock(BB, VMap, ".lo.plain", &F);
    VMap[BB] = NB;
    Plain.push_back(NB);
  }
  remapInstructionsInBlocks(Plain, VMap);
  auto *MD = MDNode::get(C, {});
  for (BasicBlock *BB : Plain)
    for (Instruction &I : *BB)
      if (isa<LoadInst>(I) || isa<StoreInst>(I))
        I.setMetadata(kLoObjPlainMD, MD);

  // The test at entry.
  Instruction *T = Entry->getTerminator();
  IRBuilder<> B(T);
  auto *Any = B.CreateLoad(
      I32,
      B.CreateThreadLocalAddress(
          loObjTLS(*F.getParent(), "__tsan_lo_obj_any_held", I32)),
      "tsan.loobj.entry");
  Any->setMetadata(LLVMContext::MD_nosanitize, MD);
  B.CreateCondBr(B.CreateICmpEQ(Any, B.getInt32(0)),
                 cast<BasicBlock>(VMap[Body]), Body);
  T->eraseFromParent();
  // Each static alloca now has its uses once per copy: capture tracking,
  // which gives up after a number of uses, scales that number by this (in
  // this pass and in escape analysis), so that each copy is analysed at least
  // as precisely as the function was. Any value is sound: running out of
  // uses still answers "captured".
  F.addFnAttr("tsan-lo-obj-copies", "2");
  NumLoObjVersioned++;
}

/// -tsan-lo-obj-version. A test answers "not held" whenever the thread holds
/// no mutex at all, and code that never holds one (SQLite's connections with
/// private caches) paid for every test and every wrapped check. So a function
/// with guarded accesses becomes
///   entry: allocas; if (__tsan_lo_obj_any_held == 0) plain else guarded
/// where guarded is the function as it was, planned and tested as before, and
/// plain is a copy whose accesses get no test and keep their plain checks.
/// The plain copy elides nothing. A lock taken inside a call that entered the
/// plain copy costs the elisions after it, never a check: moving to a
/// resume copy there, and back after a release, removed the rest of
/// walthread1's tests but joined each value across the copies (SQLite's
/// module took 45 times as long to instrument) and cost stress1 30 % of
/// its elisions.
static bool versionLoObjFunctions(Module &M, ModuleAnalysisManager &MAM) {
  const LoObjModel &Model = loObjModel(M);
  if (!Model.Valid || Triple(M.getTargetTriple()).isOSDarwin())
    return false;
  FunctionAnalysisManager &FAM =
      MAM.getResult<FunctionAnalysisManagerModuleProxy>(M).getManager();
  bool Changed = false;
  for (Function &F : M) {
    if (!loObjVersionable(F, Model))
      continue;
    versionLoObjFunction(F);
    FAM.invalidate(F, PreservedAnalyses::none());
    Changed = true;
  }
  return Changed;
}

/// -tsan-lo-obj-spec: a param directive's root parameter is read by the test
/// (its owner field, then that owner's lock field) although the body need not
/// read it at all. So neither the argument, nor the calls of its function, nor
/// the function's memory effects may say that it is not read, or that nothing
/// else is (audit A25b, finding 2).
static bool prepareLoObjParamRoots(Module &M) {
  const LoObjModel &Model = loObjModel(M);
  if (!Model.Valid)
    return false;
  bool Changed = false;
  for (const auto &[Ptr, RootAndType] : Model.ParamBytes) {
    Argument *Root = RootAndType.first;
    Function *F = Root->getParent();
    const unsigned No = Root->getArgNo();
    Root->removeAttr(Attribute::ReadNone);
    Root->removeAttr(Attribute::WriteOnly);
    if (F->hasFnAttribute(Attribute::Memory))
      F->setMemoryEffects(F->getMemoryEffects() | MemoryEffects::readOnly());
    for (User *U : F->users())
      if (auto *CB = dyn_cast<CallBase>(U); CB && CB->getCalledOperand() == F) {
        CB->removeParamAttr(No, Attribute::ReadNone);
        CB->removeParamAttr(No, Attribute::WriteOnly);
        if (CB->hasFnAttr(Attribute::Memory))
          CB->setMemoryEffects(CB->getMemoryEffects() |
                               MemoryEffects::readOnly());
      }
    Changed = true;
  }
  return Changed;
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
  if (!II.MergedSize && PhaseLsInsts.count(II.Inst)) {
    IRB.CreateCall(phaseEntry(*II.Inst->getModule(),
                              IsWrite ? "__tsan_phase_ls_write"
                                      : "__tsan_phase_ls_read",
                              IRB.getVoidTy(),
                              {IRB.getPtrTy(), IRB.getInt64Ty()}),
                   {Addr, IRB.getInt64(DL.getTypeStoreSize(OrigTy))});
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
  // A write that covers checks removal mode deleted keeps its record when it
  // reports a race, as those checks, run after it, would have stored theirs
  // (audit A38, F1). Declared only where needed.
  const bool KeepOnRace = IsWrite && !II.MergedSize && !IsCompoundRW &&
                          !IsVolatile && DEKeepCover.count(II.Inst);
  auto keepEntry = [&](bool Unaligned) {
    AttributeList Attr;
    Attr = Attr.addFnAttribute(IRB.getContext(), Attribute::NoUnwind);
    return II.Inst->getModule()->getOrInsertFunction(
        std::string(Unaligned ? "__tsan_unaligned_write" : "__tsan_write") +
            utostr(1U << Idx) + "_keep",
        Attr, IRB.getVoidTy(), IRB.getPtrTy());
  };
  FunctionCallee OnAccessFunc = nullptr;
  if (II.MergedSize) {
    assert(Idx >= 1 && Idx <= 3 && "a merged run is 2, 4 or 8 bytes");
    OnAccessFunc = IsWrite ? TsanWriteMerged[Idx] : TsanReadMerged[Idx];
  } else if (Alignment >= Align(8) ||
             (Alignment.value() % (TypeSize / 8)) == 0) {
    if (IsCompoundRW)
      OnAccessFunc = TsanCompoundRW[Idx];
    else if (IsVolatile)
      OnAccessFunc = IsWrite ? TsanVolatileWrite[Idx] : TsanVolatileRead[Idx];
    else if (KeepOnRace)
      OnAccessFunc = keepEntry(/*Unaligned=*/false);
    else
      OnAccessFunc = IsWrite ? TsanWrite[Idx] : TsanRead[Idx];
  } else {
    if (IsCompoundRW)
      OnAccessFunc = TsanUnalignedCompoundRW[Idx];
    else if (IsVolatile)
      OnAccessFunc = IsWrite ? TsanUnalignedVolatileWrite[Idx]
                             : TsanUnalignedVolatileRead[Idx];
    else if (KeepOnRace)
      OnAccessFunc = keepEntry(/*Unaligned=*/true);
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
                     !KeepOnRace &&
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
    // -tsan-lo-obj-spec: the check runs unless this thread holds the lock
    // that guards the object (a merged check covers more than this access).
    if (const auto It = LoObjGuardOf.find(II.Inst);
        It != LoObjGuardOf.end() && !II.MergedSize &&
        LoObjGuards[It->second].Elide) {
      Instruction *ThenTerm = SplitBlockAndInsertIfThen(
          IRB.CreateNot(LoObjGuards[It->second].Elide),
          &*IRB.GetInsertPoint(), /*Unreachable=*/false);
      IRB.SetInsertPoint(ThenTerm);
      NumLoObjWrapped++;
    }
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

/// The whole-program pass's list of the toggled C-library names the program
/// defines itself (EscapeAnalysis.cpp, writeLibcallDefs), read once; none
/// when this compile has no such summary.
static const std::optional<StringSet<>> &programLibcallDefs() {
  static const std::optional<StringSet<>> Defs =
      []() -> std::optional<StringSet<>> {
    std::ifstream In;
    if (!openSummary(In, EALibcallDefsFileName))
      return std::nullopt;
    StringSet<> S;
    for (std::string Line; std::getline(In, Line);)
      if (!Line.empty())
        S.insert(Line);
    return S;
  }();
  return Defs;
}

/// Whether the toggle may wrap a call that reaches the C library's \p Name:
/// no unit of the program defines a function of that name. A whole-program
/// module answers itself; a per-unit compile asks the whole-program pass's
/// list, and without one only -tsan-ea-toggle-without-summary lets it.
bool ThreadSanitizer::programLeavesLibcall(const Module &M, StringRef Name) {
  if (TsanWholeProgram) {
    const Function *F = M.getFunction(Name);
    return !F || F->isDeclaration();
  }
  const std::optional<StringSet<>> &Defs = programLibcallDefs();
  if (!Defs)
    return ClEAToggleWithoutSummary;
  return !Defs->contains(Name);
}

/// The thread's state as the runtime keeps it (declared on first use, so a
/// module that never needs it does not name it).
GlobalVariable *ThreadSanitizer::threadPlaceholder(Module &M) {
  if (!TsanThreadPlaceholder) {
    Type *PlaceholderTy = ArrayType::get(Type::getInt8Ty(M.getContext()), 0);
    TsanThreadPlaceholder =
        runtimeTLS(M, "__tsan_thread_placeholder", PlaceholderTy);
  }
  return TsanThreadPlaceholder;
}

void ThreadSanitizer::disableInterceptorForInstr(
    Instruction *I, InstrumentationIRBuilder &IRB) {
  // ThreadState::ignore_interceptors of the running state: the int at byte 8
  // of placeholder->current (byte 40), as the inline hit test reaches the
  // state; the runtime checks both offsets at start. Not the OS thread's own
  // placeholder: under the fiber API another OS thread may be running that
  // state, and this thread would silence its interceptors and atomics and
  // race with its own updates of the count. Every interceptor already tests
  // the count, so the runtime pays nothing when no code toggles. Nested
  // toggles and the runtime's own scopes compose, and a signal handler runs
  // with it at 0 (the runtime saves and restores it around the handler). The
  // toggled callee cannot switch fibers, so one load serves both updates.
  threadPlaceholder(*I->getModule());
  Value *Cnt = IRB.CreateConstGEP1_64(IRB.getInt8Ty(), emitThrLoad(IRB, false),
                                      8, "tsan.ignore.interceptors");
  IRB.CreateStore(IRB.CreateAdd(IRB.CreateLoad(IRB.getInt32Ty(), Cnt),
                                IRB.getInt32(1), "tsan.interceptors.off"),
                  Cnt);
  IRB.SetInsertPoint(++BasicBlock::iterator(I));
  IRB.CreateStore(IRB.CreateSub(IRB.CreateLoad(IRB.getInt32Ty(), Cnt),
                                IRB.getInt32(1), "tsan.interceptors.on"),
                  Cnt);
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

/// Whether no other thread can access the memory a memcpy/memmove reads at
/// \p Ptr, so that no race can involve that read (-tsan-memintrin-one-side):
/// - a constant global defined here with its final contents
///   (hasDefinitiveInitializer: not a declaration, not interposable, not
///   externally initialized) and in no explicit section. Clang marks such a
///   definition constant only when nothing writes it at run time. A mere
///   declaration is constant by its type alone -- a const view of a linker
///   set (extern const T __start_x[]) whose entries another thread updates,
///   or a C++ extern const whose definition elsewhere has a dynamic
///   initializer -- and a weak or common constant may be replaced by a
///   written one at link time; a sectioned object may be a linker-set
///   sentinel read past its end (audit A18, F1-F3). The definition must also
///   be exact (hasExactDefinition: not linkonce_odr or weak_odr): LLVM takes
///   every copy of an ODR constant to be equivalent, but a program that breaks
///   the ODR -- one unit initializing dynamically what another initializes
///   constantly, or a selectany constant overridden by a strong written
///   definition -- keeps a copy that is written at run time (A18b, K5). C has
///   no ODR linkage, so this costs nothing on C programs;
/// - an alloca whose address is never captured -- not stored, returned,
///   converted to an integer or passed to a capturing callee. Only this
///   activation's SSA values reach it, so only this thread does. This is the
///   rule by which stock TSan omits plain accesses to locals, and it applies
///   only where that omission does (-tsan-omit-by-pointer-capturing). Not in a
///   coroutine before it is split: such an alloca may live across a suspend
///   and be resumed on another thread. This pass meets presplit coroutines
///   with -sanitizer-early-opt-ep at -O0 and in the default ThinLTO pre-link
///   (-flto=thin at -O1 and above skips CoroSplit before the optimizer's
///   end-of-pipeline callbacks). An alloca that enters a coroutine only after
///   this pass, by ThinLTO post-link inlining, rests on the premise stock's
///   capture rule shares: one activation runs on one thread at a time, and a
///   migration synchronizes (audit A18 M2 and K4, A18b).
/// Escape analysis's verdict is not used: it lets an object be copied into
/// shared memory by the very memcpy in question (it follows the copy's bytes,
/// not its own address), so an object holding its own address would be
/// published by the copy while its read went unrecorded, and a racy reader of
/// the copy would then race with nothing. The both-sides toggle never meets
/// that case because it also requires the destination to be private.
static bool isUnsharedSource(Value *Ptr, const Function &F) {
  const Value *Obj = getUnderlyingObject(Ptr);
  if (auto *GV = dyn_cast<GlobalVariable>(Obj))
    return GV->isConstant() && GV->hasDefinitiveInitializer() &&
           GV->hasExactDefinition() && !GV->hasSection();
  // The use limit scales with LO-OBJ-G's copies, as in the other capture
  // queries: each copy repeats the alloca's uses (audit A42 L4).
  if (isa<AllocaInst>(Obj))
    return ClOmitNonCaptured && !F.isPresplitCoroutine() &&
           !PointerMayBeCaptured(
               Obj, /*ReturnCaptures=*/true, /*StoreCaptures=*/true,
               F.getFnAttributeAsParsedInteger("tsan-lo-obj-copies", 1) *
                   getDefaultMaxUsesToExploreForCaptureTracking());
  return false;
}

bool ThreadSanitizer::instrumentInterceptedCalls(
    CallInst *CI, const TargetLibraryInfo &TLI,
    EscapeAnalysisGlobalInfo *EAIGlobal) {
  // Check which intercepted function is being called
  // LLVM_DEBUG(dbgs() << "Check " << *CI << "\n");

  Function *Callee = CI->getCalledFunction();
  // The toggle raises the thread's ignore_interceptors count before the call
  // and lowers it in the instruction after. A call that unwinds never reaches
  // that instruction and leaves the thread's interceptors off for good,
  // losing every later intercepted access; only a call that cannot unwind may
  // be guarded. The count silences every interceptor and atomic the callee
  // reaches, so the callee must be the C library's function: a declaration
  // the target library knows, not a program's own function of that name.
  LibFunc LF;
  if (!CI->doesNotThrow() || !InterceptorToggleTarget || !Callee ||
      !Callee->isDeclaration() || !TLI.getLibFunc(*Callee, LF) ||
      !TLI.has(LF) ||
      !programLeavesLibcall(*CI->getModule(), Callee->getName()))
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
    EAToggledCalls.insert(CI);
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
/// Whether the module defines its own function under a memory intrinsic's
/// libcall name: the intrinsic may then lower to a call to it, and the toggle
/// would silence everything that function does.
static bool definesLibcall(const Module &M, StringRef Name) {
  const Function *F = M.getFunction(Name);
  return F && !F->isDeclaration();
}

/// -tsan-evconf-ranges: whether the \p Len bytes at \p P, \p Off bytes into
/// the object found, stay inside one object of the type a GEP names. Ranges
/// add no bounds premise beyond the one EVCONF's plain accesses already rest
/// on: every access through a pointer derived from a covered field, an
/// intrinsic's whole range included, stays inside the allocation that field
/// points to (audits A46 M2, A46b, A46c L4).
/// The walk goes back through constant non-negative offsets, and through phis
/// and selects whose every incoming value qualifies at the same offset, to a
/// GEP whose result element type holds the offset plus \p Len; that is the
/// object a plain access through the same pointer is taken to touch. Anything
/// else, and a walk deeper than 16 steps, fails closed.
static bool evconfRangeInType(const Value *P, uint64_t Off, uint64_t Len,
                              const DataLayout &DL,
                              SmallPtrSetImpl<const Value *> &Merges,
                              unsigned Depth = 0) {
  if (Depth > 16)
    return false;
  if (const auto *GEP = dyn_cast<GEPOperator>(P)) {
    Type *T = GEP->getResultElementType();
    if (T->isSized()) {
      const TypeSize Size = DL.getTypeAllocSize(T);
      if (!Size.isScalable() && Len <= Size.getFixedValue() &&
          Off <= Size.getFixedValue() - Len)
        return true;
    }
    APInt C(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
    if (!GEP->accumulateConstantOffset(DL, C) || C.isNegative() ||
        C.getActiveBits() > 32)
      return false;
    return evconfRangeInType(GEP->getPointerOperand(), Off + C.getZExtValue(),
                             Len, DL, Merges, Depth + 1);
  }
  if (const auto *Phi = dyn_cast<PHINode>(P))
    return Merges.insert(P).second &&
           llvm::all_of(Phi->incoming_values(), [&](const Value *V) {
             return evconfRangeInType(V, Off, Len, DL, Merges, Depth + 1);
           });
  if (const auto *Sel = dyn_cast<SelectInst>(P))
    return Merges.insert(P).second &&
           evconfRangeInType(Sel->getTrueValue(), Off, Len, DL, Merges,
                             Depth + 1) &&
           evconfRangeInType(Sel->getFalseValue(), Off, Len, DL, Merges,
                             Depth + 1);
  return false;
}

bool ThreadSanitizer::evconfGuardRange(Instruction *I, Value *Dst, Value *Src,
                                       InstrumentationIRBuilder &IRB) {
  if (!ClEvConfRanges || ClEvConfSpec.empty() || !ClInstrumentMemoryAccesses ||
      !InterceptorToggleTarget || cast<MemIntrinsic>(I)->isVolatile())
    return false;
  Module &Mod = *I->getModule();
  // The skipped form calls the libc function with the interceptors toggled
  // off, so the program must leave that function to libc (as for EA's
  // toggle): a definition of its own would run instrumented regardless.
  const StringRef Name = isa<MemSetInst>(I)    ? "memset"
                         : isa<MemMoveInst>(I) ? "memmove"
                                               : "memcpy";
  if (definesLibcall(Mod, Name) || !programLeavesLibcall(Mod, Name))
    return false;
  // Constant lengths only, inside the destination's typed object (A46 M2); a
  // source half is skipped on the same terms and otherwise keeps its read
  // range. Under -tsan-evconf-ranges-in-bounds any length: IN-BOUNDS keeps a
  // range through a covered pointer inside the allocation the covered field
  // points into, which the claim covers whole, as it keeps a plain access
  // through that pointer.
  const bool InBounds = ClEvConfRangesInBounds;
  const auto *LenC = dyn_cast<ConstantInt>(I->getOperand(2));
  if (!InBounds && (!LenC || LenC->getValue().getActiveBits() > 32))
    return false;
  const uint64_t Len = InBounds ? 0 : LenC->getZExtValue();
  const DataLayout &DL = Mod.getDataLayout();
  const EvConfSpec &S = evconfSpec();
  const EvConfModuleInfo &MI = evconfModuleInfo(Mod, S);
  SmallPtrSet<const Value *, 16> DstVisited, DstMerges;
  if (!evconfCovered(Dst, S, MI.Args, DstVisited) ||
      (!InBounds && !evconfRangeInType(Dst, 0, Len, DL, DstMerges)))
    return false;
  bool SrcCovered = false;
  if (Src) {
    SmallPtrSet<const Value *, 16> SrcVisited, SrcMerges;
    SrcCovered = evconfCovered(Src, S, MI.Args, SrcVisited) &&
                 (InBounds || evconfRangeInType(Src, 0, Len, DL, SrcMerges));
  }
  // The guard is read at the call (no hoisting for ranges): while it says a
  // hand-off path may be active, the intrinsic is checked as today.
  Value *CheckNow = evconfCheckNow(IRB, Mod);
  Instruction *ThenTerm = nullptr;
  Instruction *ElseTerm = nullptr;
  SplitBlockAndInsertIfThenElse(
      CheckNow, I, &ThenTerm, &ElseTerm,
      MDBuilder(I->getContext()).createUnlikelyBranchWeights());
  Value *LenV = I->getOperand(2);
  {
    InstrumentationIRBuilder TB(ThenTerm);
    Value *L = TB.CreateIntCast(LenV, IntptrTy, false);
    if (Src)
      TB.CreateCall(isa<MemCpyInst>(I) ? MemcpyFn : MemmoveFn, {Dst, Src, L});
    else
      TB.CreateCall(MemsetFn, {Dst,
                               TB.CreateIntCast(I->getOperand(1),
                                                TB.getInt32Ty(), false),
                               L});
  }
  // Otherwise the intrinsic itself, under EA's interceptor toggle, so that
  // the libc call it lowers to checks nothing either; a source the spec does
  // not cover is read-checked first, as the interceptor would.
  Instruction *Copy = I->clone();
  Copy->insertBefore(ElseTerm);
  InstrumentationIRBuilder EB(Copy);
  if (Src && !SrcCovered)
    EB.CreateCall(TsanReadRange,
                  {Src, EB.CreateIntCast(LenV, IntptrTy, false)});
  disableInterceptorForInstr(Copy, EB);
  // Named so that tests and the census can find the guarded intrinsics.
  Copy->setMetadata("tsan.evconf", MDNode::get(I->getContext(), {}));
  I->eraseFromParent();
  NumEvConfRanges++;
  return true;
}

bool ThreadSanitizer::evconfGuardCall(CallInst *CI,
                                      const TargetLibraryInfo &TLI) {
  if (!ClInstrumentMemoryAccesses || !InterceptorToggleTarget)
    return false;
  // As for EA's toggle (instrumentInterceptedCalls): a call that cannot
  // unwind, which would leave the count raised, to the C library's function,
  // which the program leaves to libc (A4, A12).
  const auto *Callee =
      dyn_cast<Function>(CI->getCalledOperand()->stripPointerCasts());
  LibFunc LF;
  if (!Callee || CI->getFunctionType() != Callee->getFunctionType() ||
      !CI->doesNotThrow() || !Callee->isDeclaration() ||
      !TLI.getLibFunc(*Callee, LF) || !TLI.has(LF) ||
      !programLeavesLibcall(*CI->getModule(), Callee->getName()))
    return false;
  Module &Mod = *CI->getModule();
  const EvConfSpec &S = evconfSpec();
  const EvConfModuleInfo &MI = evconfModuleInfo(Mod, S);
  auto covered = [&](const Value *V) {
    SmallPtrSet<const Value *, 16> Visited;
    return evconfCovered(V, S, MI.Args, Visited);
  };
  // memchr reads at most n bytes from its covered pointer, strlen up to its
  // NUL: under IN-BOUNDS inside the allocation the covered field points into.
  // bcmp and memcmp read n bytes on each side (strict_memcmp); an uncovered
  // side is checked explicitly, as the interceptor would.
  const StringRef Name = Callee->getName();
  Value *Keep = nullptr;
  if (Name == "memchr" || Name == "strlen") {
    if (CI->arg_size() != (Name == "memchr" ? 3u : 1u) ||
        !covered(CI->getArgOperand(0)))
      return false;
  } else if (Name == "bcmp" || Name == "memcmp") {
    if (CI->arg_size() != 3)
      return false;
    const bool C0 = covered(CI->getArgOperand(0));
    const bool C1 = covered(CI->getArgOperand(1));
    if (!C0 && !C1)
      return false;
    if (!C0)
      Keep = CI->getArgOperand(0);
    else if (!C1)
      Keep = CI->getArgOperand(1);
  } else {
    return false;
  }
  // The guard is read at the call, as for the ranges: while it says a
  // hand-off path may be active, the call runs as before and its interceptor
  // checks it.
  InstrumentationIRBuilder IRB(CI);
  Value *CheckNow = evconfCheckNow(IRB, Mod);
  Instruction *ThenTerm = nullptr;
  Instruction *ElseTerm = nullptr;
  SplitBlockAndInsertIfThenElse(
      CheckNow, CI, &ThenTerm, &ElseTerm,
      MDBuilder(CI->getContext()).createUnlikelyBranchWeights());
  auto *Checked = cast<CallInst>(CI->clone());
  Checked->insertBefore(ThenTerm);
  auto *Skipped = cast<CallInst>(CI->clone());
  Skipped->insertBefore(ElseTerm);
  InstrumentationIRBuilder EB(Skipped);
  if (Keep)
    EB.CreateCall(TsanReadRange,
                  {Keep, EB.CreateIntCast(CI->getArgOperand(2), IntptrTy,
                                          false)});
  disableInterceptorForInstr(Skipped, EB);
  // Named so that tests and the census can find the guarded calls.
  Skipped->setMetadata("tsan.evconf", MDNode::get(CI->getContext(), {}));
  if (!CI->getType()->isVoidTy()) {
    PHINode *Phi = PHINode::Create(CI->getType(), 2);
    Phi->insertBefore(CI);
    Phi->addIncoming(Checked, Checked->getParent());
    Phi->addIncoming(Skipped, Skipped->getParent());
    Phi->takeName(CI);
    CI->replaceAllUsesWith(Phi);
  }
  CI->eraseFromParent();
  NumEvConfIntercepted++;
  return true;
}

bool ThreadSanitizer::memIntrinsicToggleOK(Instruction *I,
                                           const TargetLibraryInfo &TLI,
                                           EscapeAnalysisGlobalInfo *EAIGlobal) {
  if (!InterceptorToggleTarget)
    return false;
  const Module &Mod = *I->getModule();
  if (auto *M = dyn_cast<MemSetInst>(I))
    return !definesLibcall(Mod, "memset") &&
           programLeavesLibcall(Mod, "memset") &&
           !isPointerEscaped(M->getArgOperand(0), I, TLI, EAIGlobal, CurLOI);
  if (auto *M = dyn_cast<MemTransferInst>(I)) {
    const StringRef Name = isa<MemMoveInst>(M) ? "memmove" : "memcpy";
    return !definesLibcall(Mod, Name) && programLeavesLibcall(Mod, Name) &&
           !isPointerEscaped(M->getArgOperand(0), I, TLI, EAIGlobal, CurLOI) &&
           !isPointerEscaped(M->getArgOperand(1), I, TLI, EAIGlobal, CurLOI);
  }
  return false;
}

bool ThreadSanitizer::instrumentMemIntrinsic(
    Instruction *I, const TargetLibraryInfo &TLI,
    EscapeAnalysisGlobalInfo *EAIGlobal) {
  InstrumentationIRBuilder IRB(I);
  // EA's verdict, taken before any intrinsic of the function was instrumented.
  // An intrinsic without one keeps its interceptor: asking EA now could name
  // a block a range split made, which EA has no state for (audit A46c L3).
  const auto Pre = MemIntrinToggle.find(I);
  const bool ToggleOK = Pre != MemIntrinToggle.end() && Pre->second;
  LLVM_DEBUG(dbgs() << "Instrumenting MemIntrinsic: " << *I << "\n");

  if (MemSetInst *M = dyn_cast<MemSetInst>(I)) {
    Value *Cast1 =
        IRB.CreateIntCast(M->getArgOperand(1), IRB.getInt32Ty(), false);
    Value *Cast2 = IRB.CreateIntCast(M->getArgOperand(2), IntptrTy, false);

    // Check if pointer is not escape
    if (ToggleOK) {
      LLVM_DEBUG(dbgs() << "MemIntrinsic does not escape any pointers\n");
      disableInterceptorForInstr(I, IRB);
      NumMemIntrinsicsInterceptorSkipped++;
      // The toggle is IR the pass added; report it as such.
      return true;
    }
    LLVM_DEBUG(dbgs() << "MemIntrinsic escapes pointers\n");

    if (evconfGuardRange(I, M->getArgOperand(0), nullptr, IRB))
      return true;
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
    if (ToggleOK) {
      disableInterceptorForInstr(I, IRB);
      NumMemIntrinsicsInterceptorSkipped++;
      // The toggle is IR the pass added; report it as such.
      return true;
    }

    if (evconfGuardRange(I, M->getArgOperand(0), M->getArgOperand(1), IRB))
      return true;

    // One side only: the source can race with nothing, so only the
    // destination is checked. The _nosrc entries are __tsan_memcpy and
    // __tsan_memmove without the source's read range: the destination is
    // checked in the same interceptor scope, with the same caller pc and
    // ignore handling; a report's top frame names the _nosrc entry.
    if (ClMemIntrinOneSide &&
        isUnsharedSource(M->getArgOperand(1), *I->getFunction())) {
      NumMemTransferSrcUnchecked++;
      IRB.CreateCall(
          isa<MemCpyInst>(M) ? MemcpyNoSrcFn : MemmoveNoSrcFn,
          {M->getArgOperand(0), M->getArgOperand(1),
           IRB.CreateIntCast(M->getArgOperand(2), IntptrTy, false)});
      I->eraseFromParent();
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
