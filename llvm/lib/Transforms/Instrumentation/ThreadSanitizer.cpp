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
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Type.h"
#include "llvm/ProfileData/InstrProf.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Instrumentation.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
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
#include <bitset>
#include "llvm/ADT/PostOrderIterator.h"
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
// the two notions: thread-creation arguments (release-like, soundly elidable)
// versus plain publication (not).
// The per-point escape check elides an access to an object that has not
// escaped on any path to it. That is sound only if no later escape can hand
// the object to a thread that then races with the elided access. It cannot if
// every escape site reachable after the access is release-like: a thread
// creation (the child starts after the access), a store to a global that lock
// ownership finds consistently protected (the reader takes the same lock), or
// an atomic release store to a global read only by acquire loads. A plain
// store, a call, a return, or a use the walk does not follow keeps the access.
// Off selects the bare per-point elision, which loses the report on the object
// when it is published by a plain store after the access.
// Upstream's name for the switch on the capture-tracking elision.
static cl::opt<bool> ClOmitNonCaptured(
    "tsan-omit-by-pointer-capturing", cl::init(true), cl::Hidden,
    cl::desc("Omit accesses to a local variable whose address is never "
             "captured"));

static cl::opt<bool> ClEASoundFlowSensitive(
    "tsan-ea-sound-flow-sensitive", cl::init(true), cl::Hidden,
    cl::desc("Elide an access to a not-yet-escaped object only if every escape "
             "reachable after it is a release-like publication"));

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
// Enable/disable the load/store fast-path that skips calling into TSan runtime
// when the runtime reports only one active thread.
static cl::opt<bool> ClTsanUseActiveThreadCountFastPath(
    "tsan-use-active-thread-count", cl::init(false),
    cl::desc("TSan: guard load/store instrumentation with a runtime check of "
             "__tsan_active_thread_count > 1"),
    cl::Hidden);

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
STATISTIC(NumLoopGuarded,
          "Number of accesses checked only until checked in their loop");
STATISTIC(NumGuardedByThreadCount,
          "Number of accesses guarded by the active-thread-count check");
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
  /// interceptor toggles need it for the release-like escape test.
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
  for (size_t i = 0; i < kNumberOfAccessSizes; ++i) {
    const unsigned ByteSize = 1U << i;
    const unsigned BitSize = ByteSize * 8;
    std::string ByteSizeStr = utostr(ByteSize);
    std::string BitSizeStr = utostr(BitSize);
    SmallString<32> ReadName("__tsan_read" + ByteSizeStr);
    TsanRead[i] = M.getOrInsertFunction(ReadName, Attr, IRB.getVoidTy(),
                                        IRB.getPtrTy());

    SmallString<32> WriteName("__tsan_write" + ByteSizeStr);
    TsanWrite[i] = M.getOrInsertFunction(WriteName, Attr, IRB.getVoidTy(),
                                         IRB.getPtrTy());

    SmallString<64> UnalignedReadName("__tsan_unaligned_read" + ByteSizeStr);
    TsanUnalignedRead[i] = M.getOrInsertFunction(
        UnalignedReadName, Attr, IRB.getVoidTy(), IRB.getPtrTy());

    SmallString<64> UnalignedWriteName("__tsan_unaligned_write" + ByteSizeStr);
    TsanUnalignedWrite[i] = M.getOrInsertFunction(
        UnalignedWriteName, Attr, IRB.getVoidTy(), IRB.getPtrTy());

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
// before the reader's.
static bool allLoadsAcquire(const GlobalVariable *G) {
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
  return true;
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
  /// receive unordered -- including when nothing is reachable at all.
  bool allReleaseLike() const {
    auto Rest = Seen;
    Rest.reset(ThreadCreate);
    Rest.reset(StoreToProtectedGlobal);
    Rest.reset(AtomicPublishAcquired);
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
    if (isa<AllocaInst>(DObj)) { // into a local container: not followed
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
              Elide = !LE.ArgObject && !Volatile && LE.allReleaseLike();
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
  MTCondLeader.clear();
  MTCondValue.clear();
  LoopGuardFlag.clear();
  LoopGuardAllocas.clear();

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

      // Skip instructions inserted by another instrumentation.
      if (Inst.hasMetadata(LLVMContext::MD_nosanitize))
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
  //////////////////////////////////////////////////////////////////////////////

  // We have collected all loads and stores.
  // FIXME: many of these accesses do not need to be checked for races
  // (e.g. variables that do not escape, etc).

  // Before anything below replaces a call or an atomic: the flags are reset
  // after the original instructions.
  if (ClLoopGuard && ClInstrumentMemoryAccesses && SanitizeFunction && LI &&
      SE && !ClTsanUseActiveThreadCountFastPath &&
      !functionCallsReturnsTwice(F))
    planLoopGuards(F, AllLoadsAndStores, TLI, *LI, *SE);

  // After the loop guard has taken its accesses: merging leaves those alone
  // (a guarded access keeps its own check), and a range stream never is one
  // (its address steps; a guarded address is the same in every iteration).
  // Merging is part of dominance-based elimination: without it, the flag
  // leaves every configuration as it was.
  if (ClDEMerge && (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
                    ClUseDominanceAnalysisPostDom))
    mergeAdjacentAccesses(AllLoadsAndStores, TLI);
  // Only where accesses are checked at all: the range calls are checks.
  if (ClDELoopRanges && ClInstrumentMemoryAccesses && SanitizeFunction && DT &&
      LI && SE &&
      (ClUseDominanceAnalysis || ClUseDominanceAnalysisDom ||
       ClUseDominanceAnalysisPostDom))
    // A range call is a check like any other: the function keeps its
    // entry/exit hooks even when no per-access check is left, so that a race
    // found there is reported in this frame.
    Res |= rangeCheckLoops(AllLoadsAndStores, TLI, *DT, *LI, *SE);

  if (ClInstrumentMemIntrinsics && SanitizeFunction)
    for (auto *Inst : MemIntrinCalls) {
      Res |= instrumentMemIntrinsic(Inst, TLI, EAIGlobal);
    }

  for (CallInst *CI: InterceptedCalls)
    Res |= instrumentInterceptedCalls(CI, TLI, EAIGlobal);

  if (ClInstrumentMemoryAccesses && SanitizeFunction &&
      ClTsanUseActiveThreadCountFastPath) {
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

  // Instrument memory accesses only if we want to report bugs in the function.
  if (ClInstrumentMemoryAccesses && SanitizeFunction)
    for (const auto &II : AllLoadsAndStores) {
      Res |= instrumentLoadOrStore(II, DL);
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

  // Instrument function entry/exit points if there were instrumented accesses.
  const bool SkipEntryExit =
      ClStcSkipFuncEntryExit && ClUseSingleThreadedAnalysis &&
      (STI != nullptr) && STI->isSingleThreaded(&F);
  if ((Res || HasCalls) && ClInstrumentFuncEntryExit && !SkipEntryExit) {
    InstrumentationIRBuilder IRB(F.getEntryBlock().getFirstNonPHI());
    Value *ReturnAddress = IRB.CreateCall(
        Intrinsic::getDeclaration(F.getParent(), Intrinsic::returnaddress),
        IRB.getInt32(0));
    IRB.CreateCall(TsanFuncEntry, ReturnAddress);

    EscapeEnumerator EE(F, "tsan_cleanup", ClHandleCxxExceptions);
    while (IRBuilder<> *AtExit = EE.Next()) {
      InstrumentationIRBuilder::ensureDebugInfo(*AtExit, F);
      AtExit->CreateCall(TsanFuncExit, {});
    }
    Res = true;
  }
  return Res;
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

  if (ClTsanUseActiveThreadCountFastPath) {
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
  if (II.MergedSize && II.MergedLo)
    Addr = IRB.CreateConstGEP1_64(IRB.getInt8Ty(), II.MergedBase, II.MergedLo);
  else if (II.MergedSize)
    Addr = II.MergedBase;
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
    IRB.CreateCall(OnAccessFunc, Addr);
    IRB.CreateStore(SyncsNow, It->second.SeenSyncs);
    IRB.CreateStore(Gen, It->second.SeenGen);
    NumLoopGuarded++;
  } else {
    IRB.CreateCall(OnAccessFunc, Addr);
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
/// path to here, and every escape reachable afterwards must be release-like
/// (thread creation, a store to a lock-protected global, an acquire-only
/// atomic publication) -- a memcpy into a local that is later handed to an
/// opaque call is exactly the case the runtime must see.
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
  return LE.ArgObject || Volatile || !LE.allReleaseLike();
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
