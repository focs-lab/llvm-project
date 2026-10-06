//==- LockOwnership.h - --==//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the generic Lock Ownership interface.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_ANALYSIS_LOCKOWNERSHIP_H
#define LLVM_ANALYSIS_LOCKOWNERSHIP_H

#include "SingleThreaded.h"

#include "llvm/Analysis/CallGraph.h"
#include "llvm/IR/PassManager.h"

namespace llvm {

const std::string LockOwnershipSummaryFileName = "lo_summary.txt";

// Represents the lock state for a single mutex
struct LockState {
  bool IsLocked = false;
  const Instruction *LockInstr = nullptr; // Where it was locked

  // Comparison operator needed for state comparison
  bool operator==(const LockState &Other) const {
    return IsLocked == Other.IsLocked && LockInstr == Other.LockInstr;
  }
  bool operator!=(const LockState &Other) const { return !(*this == Other); }
};

// Map of the lock to the instruction where it was locked
using LockStateTy = SmallDenseMap<const Value *, LockState>;

/// Interface to access safety global (interprocedural) analysis results.
class LockOwnershipInfo {
public:
  explicit LockOwnershipInfo(CallGraph &CG_, Module &M,
                             SingleThreadedInfo &STI);

  void print(raw_ostream &O) const;

  /// This is needed for using with OuterAnalysisManagerProxy
  bool invalidate(Module &, const PreservedAnalyses &,
                  ModuleAnalysisManager::Invalidator &) {
    return false;
  }

  /// Returns true if the given instruction is inside at least one critical
  /// section
  bool isInsideCriticalSection(const Instruction *I) const {
    const auto It = InstrToLockMap.find(I);
    return It != InstrToLockMap.end() && !It->second.empty();
  }

  /// Is the given global variable is protected by at least one lock
  bool isProtectedGV(const GlobalVariable *GV) const {
    return ProtectedGVs.contains(GV);
  }
  /// True if some lock is known to be held at \p I.
  bool isUnderAnyLock(const Instruction *I) const {
    return !getLocksProtecting(I).empty();
  }

private:
  Module &M;
  CallGraph *CG = nullptr;
  SmallPtrSet<const Function *, 4> LockFuncs, UnlockFuncs;

  // Whether this Instruction belongs to some critical section of some lock
  DenseMap<const Instruction *, SmallPtrSet<const Value *, 4>> InstrToLockMap;

  // List of GVs protected by at least one lock
  SmallPtrSet<const GlobalVariable *, 8> ProtectedGVs;
  /// Whole-program verdicts for externally visible variables, overlaid on
  /// the per-unit result. Returns whether a summary was loaded.
  bool loadSummary();
  bool SummaryLoaded = false;

  bool isLockFunc(const Function *F) const { return LockFuncs.contains(F); }

  /// True for an acquisition in shared mode. A reader lock serialises against
  /// writers but not against other readers, so it does not make an access to
  /// the object it guards safe: two threads can hold it at once and one of
  /// them can still write. Counting it as protection lost exactly those races
  /// -- see compiler-rt/test/tsan/write_in_reader_lock.cpp, whose whole
  /// subject is a write performed under a reader lock.
  static bool isSharedLockFunc(const Function *F);

  /// True for a conditional acquisition. A try-lock returns whether it
  /// succeeded, so on the failure path the lock is *not* held -- which is
  /// exactly the path compiler-rt/test/tsan/custom_mutex1.cpp exercises.
  /// Recording it as an acquisition made every access after a failed try-lock
  /// look protected.
  static bool isTryLockFunc(const Function *F);

  /// True for the __tsan_mutex_* annotation family, whose effect depends on
  /// flag arguments rather than on which function was called.
  static bool isAnnotationFunc(const Function *F);

  bool isUnLockFunc(const Function *F) const { return UnlockFuncs.contains(F); }

  enum class LockCallType { NONE, LOCK, UNLOCK };
  std::pair<LockCallType, const Value *>
  getLockCallInfo(const Instruction *I) const;

  // Dataflow state for each basic block
  using BBStateMap = SmallDenseMap<const BasicBlock *, LockStateTy>;
  struct FuncStateTy {
    BBStateMap InStates, OutStates;
    LockStateTy ExitState;
  };
  SmallDenseMap<const Function *, FuncStateTy> FuncStates;

  /// What a call may release. Computed syntactically over the call graph
  /// before the dataflow runs, because the dataflow analyses each callee from
  /// an empty state and so never sees it release a lock its caller holds.
  struct ReleaseSummaryTy {
    /// Locks it, or anything it calls, unlocks by identity.
    SmallPtrSet<const Value *, 4> MayRelease;
    /// It unlocks a mutex whose identity is unknown: may be any lock held.
    bool MayReleaseUnknown = false;
    /// It reaches a call whose effect on locks is unknown (indirect, or a
    /// declaration that is not a transparent library function).
    bool CallsOpaque = false;
  };
  DenseMap<const Function *, ReleaseSummaryTy> ReleaseSummaries;
  /// Declarations a call to which cannot release anything: intrinsics, the
  /// annotation family, and library functions that take no callback.
  SmallPtrSet<const Function *, 16> TransparentDecls;
  /// Locks released by some function an opaque call could call back into
  /// (address taken or externally visible).
  SmallPtrSet<const Value *, 8> ReleasedByCallbacks;
  bool CallbackMayReleaseUnknown = false;
  mutable DenseMap<const GlobalVariable *, bool> PrivateMutexCache;
  /// The module's assembler text, top-level and inline, gathered on first use.
  mutable std::optional<std::string> AsmText;
  StringRef moduleAsmText() const;

  void computeReleaseSummaries();
  /// A private mutex is a local-linkage global every use of which is the
  /// mutex operand of a lock, unlock, init, destroy or condition-wait call,
  /// so nothing outside this module can touch it and nothing inside can
  /// release it except through those calls.
  bool isPrivateMutex(const Value *Lock) const;
  void applyOpaqueCall(LockStateTy &State, const Instruction &I);
  void applyCalleeReleases(LockStateTy &State, const Instruction &I,
                           const ReleaseSummaryTy &RS);

  // Found lock/unlock pairs
  SmallDenseSet<std::pair<const Instruction *, const Instruction *>>
      LockUnlockPairs;

  static SmallVector<std::vector<CallGraphNode *>>
  getTopDownSCCList(CallGraph &CG);
  void buildSummary(const Function *F, bool InstrToLockFlag);

  /// Main analysis function
  void doIPALockOwnershipAnalysis(bool InstrToLockFlag);

  /// Meet Operator: Intersects the lock states from predecessors
  LockStateTy computeMeet(const BasicBlock *BB, BBStateMap &OutStates);

  /// Intersect lock states of two BBs
  LockStateTy intersectLockStates(LockStateTy MeetState,
                                  const LockStateTy &PredOutState);

  /// Transfer Function: Applies block's instructions to the in-state
  /// Returns true if the out-state *changes* as a result
  bool applyTransferFunc(const BasicBlock *BB, LockStateTy &InState,
                         LockStateTy &OutState, bool InstrToLockFlag);

  /// Process mutex lock and unlock, which we met
  void handleLock(LockStateTy &CurrState, const Instruction &Instr,
                  const Value *Lock);
  void handleUnlock(LockStateTy &CurrState, const Instruction &Instr,
                    const Value *Lock);

  /// Find pthread lock/unlock functions
  bool findLockUnlockFunctions();

  /// Analyzes the module to find global variables that are consistently
  /// protected by locks. A global variable is considered protected if all its
  /// accesses are guarded by at least one common mutex lock across all usage
  /// points.
  void findProtectedGlobalVariables(SingleThreadedInfo &STI);

  /// Returns the set of locks (mutexes) that are held when instruction I
  SmallPtrSet<const Value *, 4> getLocksProtecting(const Instruction *I) const;

  void writeSummary() const;
};

/// This pass performs the global (interprocedural) escape analysis.
class LockOwnership : public AnalysisInfoMixin<LockOwnership> {
  friend AnalysisInfoMixin<LockOwnership>;
  static AnalysisKey Key;

public:
  using Result = LockOwnershipInfo;
  static Result run(Module &M, ModuleAnalysisManager &AM);
};

/// Printer pass for the \c OwnershipAnalysis results.
class LockOwnershipPrinterPass
    : public PassInfoMixin<LockOwnershipPrinterPass> {
  raw_ostream &OS;

public:
  explicit LockOwnershipPrinterPass(raw_ostream &OS) : OS(OS) {}
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM) const;
  static bool isRequired() { return true; }
};

} // end namespace llvm

#endif // LLVM_ANALYSIS_LOCKOWNERSHIP_H
