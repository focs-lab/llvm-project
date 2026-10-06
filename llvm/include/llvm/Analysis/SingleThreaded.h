//==- SingleThreaded.h - --==//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements Single-threaded/Multiple-threaded analysis
// and Single-writer/Multiple-reader analysis.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_ANALYSIS_SINGLETHREADED_H
#define LLVM_ANALYSIS_SINGLETHREADED_H

#include "llvm/Analysis/CallGraph.h"
#include <fstream>
#include <memory>
#include "llvm/IR/PassManager.h"
#include "llvm/Support/CommandLine.h"

namespace llvm {

class GlobalValue;
class StoreInst;

class CallBase;
class TargetLibraryInfo;
class SWMRThreadRootModel;

/// Whether an analysis may seed itself from a summary written while compiling
/// an earlier translation unit.
///
/// Off by default, and deliberately. Reuse is only sound in a build that
/// analyses every module before instrumenting any of them: a global that is
/// consistently lock-protected in the module analysed first may be touched
/// without that lock in the next one, and a summary consulted midway through
/// an ordinary build reports the first answer for the second module. Reading
/// the file also made results depend on the compiler's working directory,
/// which is how one project's summary came to be applied to another's build.
extern cl::opt<bool> TsanUseAnalysisSummaries;
/// The module is the whole program: nothing outside it calls into it except
/// through addresses it takes itself (and main). Lifts the per-unit rule
/// that an externally visible function or variable may be used by code this
/// module cannot see. Meant for the linked whole-program IR from which the
/// summaries are produced; unsound for an ordinary per-unit compile.
extern cl::opt<bool> TsanWholeProgram;
/// Provenance stamp written into every summary and required to match when
/// one is read; a mismatch is a warning and the summary is ignored.
extern cl::opt<std::string> TsanSummaryId;
/// Directory summaries are written to and read from (-tsan-summary-dir).
std::string tsanSummaryDir();
/// First line of every summary file: the id it was written with.
const std::string SummaryIdPrefix = "# tsan-summary-id: ";
/// Second line: the writer's whole-program setting, for provenance. It is
/// not compared -- the reader is a per-unit compile by construction -- the
/// id is the check; a linked-IR hash cannot be verified by a unit that has
/// only itself.
const std::string SummaryFlagsPrefix = "# tsan-summary-flags: ";
/// Third line: the escape analysis' rule version and the flags that change
/// its verdicts (eaSummaryRules). A reader requires it to equal its own: a
/// summary written under another rule -- before a call that sends what it
/// reads published it, say -- would vouch for arguments the current rule
/// escapes (A29 finding 3). A missing line is a mismatch.
const std::string SummaryRulesPrefix = "# tsan-summary-rules: ";
/// Defined in EscapeAnalysis.cpp.
std::string eaSummaryRules();
/// The header lines every summary starts with.
std::string summaryHeader();
/// Open a summary for reading and check its stamp; false when the file is
/// missing or was written under a different -tsan-summary-id.
bool openSummary(std::ifstream &In, const std::string &FileName);
/// Whether -tsan-summary-mismatch-fatal is set: a compile that finds itself at
/// odds with a summary fails instead of warning.
bool tsanSummaryMismatchFatal();

const std::string SingleThreadedSummaryFileName = "st_summary.txt";
const std::string SummaryHeaderST = "--- Single-Threaded Functions ---";
const std::string SummaryHeaderSWMR =
    "--- Read-Only Global Variables (in Multi-Threaded Context) ---";

// Add names of known thread creation functions here
const SmallDenseSet<StringRef, 8> KnownThreadCreators = {
    "pthread_create",      "__pthread_create_2_1",
    "thrd_create",         "__kmpc_fork_call",
    "__kmpc_fork_teams",   "__kmpc_fork_call_if",
    // A fiber is a second logical thread of control in the same OS thread.
    // TSan models one as a thread, and so must we: without this, a program
    // whose concurrency is entirely fiber-based looked single-threaded
    // throughout (compiler-rt/test/tsan/fiber_race.cpp).
    "__tsan_create_fiber"};

/// Mangled-name prefixes of functions that start a thread. C++, C11 and OpenMP
/// thread creation only reaches pthread_create inside the runtime library, so
/// what is visible in this translation unit is the wrapper, not the creator.
/// Missing these made every function in a std::thread program look
/// single-threaded.
constexpr StringRef ThreadCreatorPrefixes[] = {
    "_ZNSt6thread15_M_start_thread", // libstdc++ std::thread
    "_ZNSt3__16thread6__start",      // libc++ std::thread
};

/// Whether \p F starts a thread, by exact name or mangled prefix.
bool isKnownThreadCreator(const Function &F);

/// Whether a function this module has no body for is known not to start a
/// thread: an intrinsic (other than the few that wrap a call to arbitrary
/// code), a library function TargetLibraryInfo recognises by name and
/// prototype, a callback carrier (whose callbacks are judged per call site,
/// see callbackParams), an exact name from the POSIX/glibc/runtime allowlist,
/// a closed runtime family by prefix, or a member of namespace std other than
/// the thread-starting ones. Everything else may start a thread: a call into
/// code this unit cannot see -- another unit of the program, libevent, a
/// plugin -- is exactly where the thread that races with the caller's next
/// access gets created (STC-3). Processes are not threads: fork, posix_spawn,
/// system and exec are thread-free.
bool isKnownThreadFree(const Function &F, const TargetLibraryInfo &TLI);

/// The parameter indices through which the library function \p F receives a
/// callback it may invoke -- qsort's comparator, signal's handler,
/// pthread_once's initialiser. Empty for a function that takes none (or one
/// whose callback arrives through memory, such as sigaction, which is then
/// not thread-free at all). A carrier's own body starts no thread; whether
/// the call does depends on the callback passed at each call site.
ArrayRef<unsigned> callbackParams(const Function &F);

/// Collect the instructions that access \p V, looking through constant
/// expressions.
///
/// A getelementptr on a field or element of a global is a ConstantExpr user,
/// not an Instruction. Enumerating only Instruction users therefore misses
/// every access to an aggregate global -- while the instrumentation pass still
/// resolves those accesses back to the global and acts on whatever was
/// concluded about it.
///
/// Returns false when the address reaches a user the walk cannot follow to
/// an instruction -- another global's initializer, directly or inside a
/// constant aggregate (`@slot = global ptr @g`, llvm.used). The address then
/// sits in memory any thread can load, and the accesses through the loaded
/// pointer are ones \p Out never lists; the caller must treat the object as
/// escaped.
bool collectAccessingInstrs(const Value *V,
                            SmallVectorImpl<const Instruction *> &Out,
                            SmallPtrSetImpl<const Value *> &Visited);

/// Whether \p SI stores \p GV's own address (or a constant built from it,
/// such as a field address or a ptrtoint) -- head.next = &head. Such a store
/// publishes the address inside the global, so it is not a plain write of it.
/// An address computed by an instruction needs no test: that instruction is a
/// use of the global of its own.
bool storesAddressOf(const StoreInst &SI, const GlobalValue &GV);

/// The assembler text of \p M: its top-level asm and every inline-asm string.
std::string collectModuleAsm(const Module &M);

/// Whether code this unit's IR does not show can reach \p GV although its
/// linkage is local: other units through the linker's __start_/__stop_
/// bounds of an explicit section, or through an alias (of it, or of an
/// address inside it) whose linkage is not local, and assembler text
/// (\p ModuleAsm) that names the symbol. None of these is a use in the IR, so
/// a walk over its uses cannot see them, and the linked IR does not show the
/// section bounds or the assembler's references either. Such a symbol is not
/// private to its unit, whatever its linkage says.
bool isReachableOutsideIR(const GlobalValue &GV, StringRef ModuleAsm);

/// Whether code outside the program can name \p GV: any symbol whose linkage
/// is not local, except under -tsan-whole-program, where only the names listed
/// in -tsan-external-symbols can (the symbols the plugins, UDFs and modules a
/// run loads import from the executable). A symbol that can be named keeps
/// "unknown callers" or "unknown accesses". An externally visible main always
/// can: the C runtime calls it. \p CountEntry false leaves that reason out,
/// for a question the runtime's one call to main at start does not bear on
/// (whether an opaque call the program makes can reach main).
bool isNamedOutsideProgram(const GlobalValue &GV, bool CountEntry = true);

/// Whether \p M opens a region in which TSan stops tracking synchronization
/// (AnnotateIgnoreSyncBegin). Inside one a mutex excludes but orders nothing,
/// and a thread created or joined there is not ordered with its creator or
/// joiner (ThreadCreate and ThreadJoin do nothing under ignore_sync).
bool moduleIgnoresSync(const Module &M);

/// Interface to access safety global (interprocedural) analysis results.
class SingleThreadedInfo {
public:
  /// Constructs SingleThreadedInfo using provided CallGraph and Module
  /// Performs initialization and analysis of thread contexts
  explicit SingleThreadedInfo(CallGraph &CG_, Module &M);

  /// Default constructor that initializes SingleThreadedInfo by reading
  /// analysis results from a previously written summary file.
  void print(raw_ostream &O) const;

  /// Reads analysis results from a previously written summary file. This allows
  /// reusing previously computed analysis results for single-threaded functions
  /// and read-only globals across different compilation units

  /// This is needed for using with OuterAnalysisManagerProxy
  bool invalidate(Module &, const PreservedAnalyses &,
                  ModuleAnalysisManager::Invalidator &) {
    return false;
  }

  /// Returns true if the given function is executed in a single-threaded
  /// context and doesn't create threads.
  ///
  /// Always false for main: main necessarily starts out single-threaded and
  /// then, in most programs, stops being so, and answering at function
  /// granularity would have to pick one of those. Its accesses are classified
  /// individually by the overload below.
  bool isSingleThreaded(const Function *F) const;

  /// Returns true if the given instruction is executed before the program has
  /// created any thread, and so cannot participate in a race.
  bool isSingleThreaded(const Instruction *I) const;

  /// Returns true if the given function is executed in a multithreaded context
  /// or creates threads
  bool isMultithreaded(const Function *F) const { return !isSingleThreaded(F); }

  /// Returns true if the given global variable is only read (not written to) in
  /// multithreaded functions
  bool isSWMRGlobal(const GlobalVariable *GV) const {
    return SWMRGlobals.contains(GV);
  }

private:
  Module &M;
  CallGraph *CG = nullptr;
  const bool ReadFromSummary = false;
  Function *MainFunc = nullptr;

  enum class FuncContext {
    ThreadCreator, // Function that creates new threads
    MultiThreaded, // Function executed in multithreaded context
    SingleThreaded // Function executed in single-threaded context
  };

  static const char *toString(FuncContext FC);

  // Maps Function pointers to their threading context (whether they create
  // threads or are executed in a multithreaded environment)
  using FuncTypeMap = SmallDenseMap<const Function *, FuncContext>;
  FuncTypeMap FuncType;

  SmallPtrSet<const GlobalVariable *, 4> SWMRGlobals;
  /// Externally visible functions the whole-program summary marks
  /// single-threaded; the per-unit analysis treats them like local ones.
  SmallPtrSet<const Function *, 8> SummaryST;
  SmallPtrSet<const GlobalVariable *, 8> SummarySWMR;
  /// The statics among SummarySWMR (-tsan-summary-local-globals): taken only
  /// if this unit's own scan does not contradict them (audit A37d, D2).
  SmallPtrSet<const GlobalVariable *, 8> SummarySWMRLocal;
  /// Whether this unit's own scan forbids taking \p GV's summary verdict: its
  /// address escapes, a library call writes it, or code outside the IR can.
  bool unitScanRefuses(const GlobalVariable &GV,
                       const std::string &ModuleAsm) const;
  bool SummaryLoaded = false;
  /// Load SummaryST/SummarySWMR from the summary file, if any and if its
  /// stamp matches. Returns whether one was loaded.
  bool loadSummary();

  // Blocks of main that are already multi-threaded on entry. Blocks outside
  // this set may still turn multi-threaded part-way through, at a thread
  // creating call; isSingleThreaded(const Instruction *) accounts for that.
  SmallPtrSet<const BasicBlock *, 8> MTBlocksInMain;

  /// True if \p BB contains a call that may start a thread.
  bool blockCreatesThreads(const BasicBlock &BB) const;

  /// True if the call \p CB may start a thread, judged against \p Map (the
  /// map under construction during the fixpoint, or the final one): the
  /// callee is unknown (indirect call, inline asm), a known creator, mapped
  /// as a creator -- which after identifyBaseThreadCreators includes every
  /// declaration not known thread-free -- or a callback carrier handed a
  /// callback that is not a constant or is itself a creator.
  bool mayCreateThread(const CallBase &CB, const FuncTypeMap &Map) const;

  /// True if \p I may start a thread, against the final map.
  bool mayCreateThread(const Instruction &I) const;

  /// Whether a static constructor of this module may start a thread; then
  /// main is multi-threaded from its entry.
  bool ctorMayCreateThread() const;

  /// Propagate multi-threadedness forward through main's CFG, so that the
  /// prefix of main that runs before any thread exists can still be left
  /// uninstrumented while the rest is not.
  void computeMainMTBlocks();

  /// Mark everything main calls once it is multi-threaded, and everything
  /// those functions call, as multi-threaded too. Without this, a helper
  /// invoked directly from main after a thread has started -- rather than as
  /// the thread body, so its address is never taken -- was classified
  /// single-threaded and left uninstrumented.
  void propagateMTFromMain();

  /// Consider only defined functions
  bool needToSkipFunc(const Function *F) {
    return !F || F->isDeclaration() || F == MainFunc;
  }

  /// Performs single-threaded/multi-threaded analysis on the module
  /// This function analyzes the call graph to identify:
  /// - Thread creator functions (functions that create new threads)
  /// - Multi-threaded functions (functions that run in multiple threads)
  /// - Single-threaded functions (functions that run in a single thread)
  ///
  /// The analysis works by:
  /// 1. Starting with main() as single-threaded
  /// 2. Identifying thread creators based on function signatures
  /// 3. Propagating thread creation information through the call graph
  /// 4. Iterating until a fixed point is reached (no new thread creators found)
  ///
  /// @return false on success, true if analysis cannot be performed
  bool runSTMTAnalysis();

  /// Seed the map: every function named as a thread creator, and every
  /// declaration that is not known thread-free (STC-3) -- the latter so that
  /// the fixpoint's ordinary "calls a creator" propagation makes their callers
  /// creators. Must run after loadSummary: a declaration the whole-program
  /// summary found single-threaded is thereby known not to create threads.
  void identifyBaseThreadCreators();

  /// Recursively marks all callees of a function as multi-threaded in the
  /// function type map. This is used when a function is identified as a thread
  /// creator or multi-threaded, and we need to propagate that status to all
  /// functions it can call.
  void markFuncAndAllCalleesAsMultithreaded(const Function *CallerFunc,
                                            const CallGraphNode &CGN,
                                            FuncTypeMap &FuncTypeNew);
  /// Mark every callee of CGN multi-threaded (and their callees), without
  /// touching the node itself -- used at a thread creator, which stays a
  /// creator while everything it calls runs concurrently.
  void markCalleesMT(const CallGraphNode &CGN, FuncTypeMap &FuncTypeNew);

  /// Identifies global variables that are only read (not written to) in
  /// multithreaded functions This analysis helps identify global variables that
  /// can be safely accessed concurrently without synchronization in
  /// multithreaded contexts, since they are never modified.
  void findSWMRGlobals();

  /// SWMR's thread-root rule (-tsan-swmr-thread-roots): whether every write in
  /// \p Stores runs before the creation of each thread that can reach one of
  /// \p Accesses, with no such thread already alive.
  bool storesPrecedeReaders(ArrayRef<const Instruction *> Stores,
                            ArrayRef<const Instruction *> Accesses,
                            StringRef ModuleAsm);
  /// Built on the first query of the rule above.
  std::shared_ptr<SWMRThreadRootModel> RootModel;

  /// Writes analysis results to a summary file. The summary includes lists of
  /// single-threaded functions and read-only global variables that are safe
  /// in multi-threaded contexts
  void writeSummary() const;
};

/// This pass performs the global (interprocedural) escape analysis.
class SingleThreaded : public AnalysisInfoMixin<SingleThreaded> {
  friend AnalysisInfoMixin<SingleThreaded>;
  static AnalysisKey Key;

public:
  using Result = SingleThreadedInfo;
  static Result run(Module &M, ModuleAnalysisManager &AM);
};

/// Printer pass for the \c OwnershipAnalysis results.
class SingleThreadedPrinterPass
    : public PassInfoMixin<SingleThreadedPrinterPass> {
  raw_ostream &OS;

public:
  explicit SingleThreadedPrinterPass(raw_ostream &OS) : OS(OS) {}
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM) const;
  static bool isRequired() { return true; }
};

} // end namespace llvm

#endif // LLVM_ANALYSIS_SINGLETHREADED_H
