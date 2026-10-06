//===- Transforms/Instrumentation/ThreadSanitizer.h - TSan Pass -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file defines the thread sanitizer pass.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TRANSFORMS_INSTRUMENTATION_THREADSANITIZER_H
#define LLVM_TRANSFORMS_INSTRUMENTATION_THREADSANITIZER_H

#include <llvm/Analysis/EscapeAnalysis.h>

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/IR/PassManager.h"

#include <llvm/Analysis/TargetLibraryInfo.h>

namespace llvm {
class Function;
class Module;

/// A function pass for tsan instrumentation.
///
/// Instruments functions to detect race conditions reads. This function pass
/// inserts calls to runtime library functions. If the functions aren't declared
/// yet, the pass inserts the declarations. Otherwise the existing globals are
struct ThreadSanitizerPass : public PassInfoMixin<ThreadSanitizerPass> {
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &FAM);
  static bool isRequired() { return true; }
};

/// -tsan-evconf-spec, at the start of the pipeline: the entry of every lend
/// function named by the spec sets the event-loop confinement latch, before
/// the inliner can copy the function's body into its callers (a static lend
/// function with one call site is inlined before the TSan pass runs). Each
/// unit that inserts a latch defines a site symbol per lend function, which
/// every unit that reads the guard references: a lost site fails the link.
struct EvConfLatchPass : public PassInfoMixin<EvConfLatchPass> {
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

/// -tsan-evconf-spec under -tsan-whole-program, without instrumenting: compute
/// the closed-world verdicts (which externally visible functions' arguments
/// every call passes an owner-buffer pointer) and write evconf_summary.txt. For
/// summary generators that run only analyses on the linked IR.
struct EvConfSummaryPass : public PassInfoMixin<EvConfSummaryPass> {
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

/// The phase guard's whole-program admission record: on the linked program
/// (-tsan-whole-program), write phase_summary.txt, the extern globals whose
/// address every unit hands only to atomic operations, the pthread calls of
/// one kind, and plain loads and stores; every unit compiled with the summaries
/// then keeps its plain accesses to them checked, and the defining one
/// registers them. For summary generators that run only analyses.
struct PhaseSummaryPass : public PassInfoMixin<PhaseSummaryPass> {
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

/// A module pass for tsan instrumentation.
///
/// Create ctor and init functions.
class SyncFreeInfo;
struct ModuleThreadSanitizerPass
  : public PassInfoMixin<ModuleThreadSanitizerPass> {
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
  static bool isRequired() { return true; }
};

//===----------------------------------------------------------------------===//
// Sync-free analysis (needed by eliminateDominatingInstr)
//===----------------------------------------------------------------------===//

// Analysis pass to determine if functions are "dangerous" for TSan.
// A function is dangerous if it contains TSan-dangerous instructions
// or calls other dangerous functions.
class SyncFreeInfo {
public:
  explicit SyncFreeInfo(Module &M_, CallGraph &CG_,
                        AnalysisManager<Function> &AM_);
  bool invalidate(Module &, const PreservedAnalyses &,
                  ModuleAnalysisManager::Invalidator &) { return false; }
  /// True only if \p F is *known* not to synchronize. A function we have no
  /// body for is not known to be anything, so it answers false.
  bool isSyncFree(const Function *F) const {
    const auto It = IsFuncDangerousGlobal.find(F);
    return It != IsFuncDangerousGlobal.end() && !It->second;
  }

  /// True only if \p F is *known* to terminate, in the sense of containing no
  /// cycle -- a natural loop, a cycle with more than one entry, recursion --
  /// and calling nothing that may not return, directly or through a pointer.
  /// Post-dominance elimination relies on the covering access actually being
  /// reached, so an unknown answer must read as "may not terminate".
  ///
  /// Note the name: the map records whether a function *contains* loops, and
  /// this asks the opposite question. It was previously called
  /// isContainsLoops(), which read as the negation of what it returns and was
  /// used accordingly at its only call site.
  bool isLoopFree(const Function *F) const {
    const auto It = IsFuncContainsLoops.find(F);
    return It != IsFuncContainsLoops.end() && !It->second;
  }

  /// True if a body the linker may replace is reachable from \p F through
  /// direct calls. Attributes the optimizer inferred for \p F may rest on
  /// such a body and are not trusted then.
  bool mayReachReplaceableBody(const Function *F) const {
    return ReachesReplaceableBody.contains(F);
  }

  /// With -tsan-sfi-directional: the ways \p F may synchronize, as a mask of
  /// the instrumentation's acquire, release and unknown bits. A function with
  /// no recorded summary may do anything.
  unsigned getSyncEffect(const Function *F) const;

private:
  void findFunsContainsLoops();
  SmallDenseMap<const Function *, bool, 8> IsFuncDangerousGlobal;
  SmallDenseMap<const Function *, bool, 8> IsFuncContainsLoops;
  SmallPtrSet<const Function *, 8> ReachesReplaceableBody;
  SmallDenseMap<const Function *, unsigned, 8> SyncEffect;
  const Module &M;
  const CallGraph &CG;
  AnalysisManager<Function> &AM;
};

/// Module analysis wrapping SyncFreeInfo. The module pass computes it and
/// the function pass reads the cached result for its own module, so two
/// modules in one process can never see each other's answers; a function
/// pass run without the module pass finds no result and treats every call
/// into the program as synchronizing.
class SyncFreeAnalysis : public AnalysisInfoMixin<SyncFreeAnalysis> {
  friend AnalysisInfoMixin<SyncFreeAnalysis>;
  static AnalysisKey Key;

public:
  using Result = SyncFreeInfo;
  Result run(Module &M, ModuleAnalysisManager &AM);
};

} // namespace llvm
#endif /* LLVM_TRANSFORMS_INSTRUMENTATION_THREADSANITIZER_H */
