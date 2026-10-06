//==- EscapeAnalysis.h - Generic Escape Analysis Implementation --==//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the generic Escape Analysis interface.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_ANALYSIS_ESCAPEANALYSIS_H
#define LLVM_ANALYSIS_ESCAPEANALYSIS_H

#include "ValueTracking.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/Hashing.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Analysis/CallGraph.h"
#include "llvm/Analysis/TargetLibraryInfo.h"

#include "llvm/IR/Instructions.h"
#include "llvm/IR/PassManager.h"

#include <bitset>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <variant>

namespace llvm {

class ModuleSlotTracker;
/// This is the implementation of simple escape analysis

using FieldPathTy = SmallVector<unsigned>;

/// The empty field path, used as the default and as a map key.
///
/// Must be inline: as a plain namespace-scope definition in a header, every
/// translation unit including this file emitted its own, and linking any two
/// of them together failed with a duplicate symbol. Incremental builds never
/// showed it because the archive members that collide were not all being
/// re-linked; a build from a clean tree did.
inline const FieldPathTy EmptyFieldPath;

// Because that's field-sensitive analysis, we distinguish accesses to different
// field of structures. That's why it's not enough to store a pointer to the
// object (e.g. escaped) but to the field within it (if the object is a
// structure)
struct ObjAndPath {
  // Object (can be variable, pointer, structure or array)
  const Value *Obj = nullptr;

  // GEP path to the field (if it's the structure field)
  FieldPathTy Path = EmptyFieldPath;

  bool operator<(const ObjAndPath &Other) const {
    if (Obj != Other.Obj)
      return Obj < Other.Obj;

    return Path < Other.Path;
  }

  bool operator==(const ObjAndPath &Other) const {
    return Obj == Other.Obj && Path == Other.Path;
  }
};

struct UnderlObjTy : ObjAndPath {
  bool Loaded;
};

/// ObjAndPath as a DenseMap key: the object's pointer and the path's
/// elements. The empty and tombstone keys are the pointer sentinels with an
/// empty path, which no real node has.
template <> struct DenseMapInfo<ObjAndPath> {
  static inline ObjAndPath getEmptyKey() {
    return {DenseMapInfo<const Value *>::getEmptyKey(), {}};
  }
  static inline ObjAndPath getTombstoneKey() {
    return {DenseMapInfo<const Value *>::getTombstoneKey(), {}};
  }
  static unsigned getHashValue(const ObjAndPath &OAP) {
    return hash_combine(OAP.Obj,
                        hash_combine_range(OAP.Path.begin(), OAP.Path.end()));
  }
  static bool isEqual(const ObjAndPath &A, const ObjAndPath &B) {
    return A == B;
  }
};

/// Interface to access escape analysis results for single function.
class EscapeAnalysisInfo {
  friend class EscapeAnalysisGlobalInfo;

public:
  /// Reasons of escaping for objects
  enum EscReasonBits {
    NO_ESCAPE        = 0,
    GPTR_ALIASING    = 1,
    PTR_ARG_ALIASING = 1 << 1,
    PASSING_TO_CALL  = 1 << 2,
    RET_PTR          = 1 << 3,
    VOLATILE         = 1 << 4,
    ESCAPED_CALL     = 1 << 5,
    OTHER            = 1 << 6,
    INVALID          = 1 << 7,
    // -tsan-ea-contents-escape: what the object holds has escaped (a value
    // loaded from it was published), not the object itself. Every rule that
    // propagates escapes reads it as escaped, so whatever the object holds or
    // comes to hold escapes; only the questions "may another thread reach
    // this object" (the TSan query, the top-down verdict for a caller's
    // object) leave it out.
    CONTENTS         = 1 << 8
  };
  // Wide enough for every EscReasonBits value. It was bitset<6> with the enum
  // reaching 1 << 7, so OTHER and INVALID truncated to no bits at all: an
  // object recorded as escaped for those reasons read back as not escaped.
  using EscReasonTy = std::bitset<9>;
  static_assert(EscReasonBits::CONTENTS < (1u << 9),
                "EscReasonTy must hold every EscReasonBits value");

  struct IPABottomTopInfoEntry {
    SmallDenseMap<unsigned, EscReasonTy> ArgEscapes; // for each argument
    bool IsRetEscape = false;   // whether return value is escaping or not
    bool IsRecursive = false;   // whether function is recursive or not
    bool IsPassedAsPtr = false; // whether function is passed as pointer
                                // to another call or not
    bool operator==(const IPABottomTopInfoEntry &Other) const {
      return ArgEscapes == Other.ArgEscapes && IsRetEscape == Other.IsRetEscape;
    }
    bool operator!=(const IPABottomTopInfoEntry &Other) const {
      return !(*this == Other);
    }
  };

  bool getIsRetEscape() const { return IsRetEscape; }

  using IPABottomTopMap = DenseMap<const Function *, IPABottomTopInfoEntry>;
  /// Top-down, per argument of a function: bit 0 (ArgTDEscaped) when some
  /// caller's object escapes, bit 1 (ArgTDContents) when some caller's object
  /// carries CONTENTS alone (-tsan-ea-contents-escape): what it holds is
  /// published, so a pointer the callee stores through the argument escapes.
  using IPAArgEscFromCallsMap = DenseMap<const Function *, SmallVector<uint8_t>>;
  static constexpr uint8_t ArgTDEscaped = 1, ArgTDContents = 2;
  using NonEscapingFuncsMap = std::map<std::string, SmallSet<unsigned, 4>>;

  static void printEscReason(EscReasonTy EscReason);

  /// Run analysis for given function.
  /// ArgumentEscape is needed for IPA analysis (because we should ignore
  /// escaping by calls)
  explicit EscapeAnalysisInfo(
      const Function &Fn,
      const TargetLibraryInfo &TLI_,
      std::shared_ptr<NonEscapingFuncsMap> NonEscapingFuncs_ = nullptr,
      std::shared_ptr<IPABottomTopMap> IPAFuncEscInfo = nullptr,
      std::shared_ptr<IPAArgEscFromCallsMap> IPAArgEscFromCallers_ = nullptr);

  /// \p MST, if given, numbers the printed values; a caller printing many
  /// functions of one module shares one, since building a tracker per value
  /// numbers the module's metadata again every time.
  void print(raw_ostream &OS, ModuleSlotTracker *MST = nullptr) const;

  /// Recursively search in the instruction for the underlying objects which
  /// may escape.
  ///
  /// \p IsComplete, when given, reports whether the returned list actually
  /// accounts for everything \p V may point to. It does not when an
  /// unidentifiable object is reached, and an empty list then means "we do not
  /// know", not "nothing escapes" -- a distinction every caller has to make,
  /// because getting it wrong drops instrumentation.
  static SmallVector<UnderlObjTy> getUnderlyingMayEscObjs(
      const Value *V, const TargetLibraryInfo &TLI,
      unsigned MaxLookup = MaxUnderlObjLookup,
      std::shared_ptr<IPABottomTopMap> IPAFuncEscInfo = nullptr,
      bool *IsComplete = nullptr);

  /// The argument a library call returns a pointer into
  /// (TargetLibraryInfo::returnsPointerIntoArg, the callee vouched for by
  /// prototype and availability); null when \p Call is not such a call.
  static const Value *getLibCallArgReturnedInto(const CallBase *Call,
                                                const TargetLibraryInfo &TLI);

  /// Is Value V is escaping somewhere in the function
  bool isEscapedForFunc(const ObjAndPath &OAP,
                        EscReasonTy *EscReason = nullptr) const;

  EscReasonTy findObjInBBEscState(const BasicBlock *BB,
                                  const ObjAndPath &OAP) const;

  /// The escape reason for \p OAP anywhere in \p F: the union of every

  /// block's state. Serves -tsan-ea-flow-insensitive. Built once per

  /// function on first use.

  EscReasonTy findObjInFuncEscState(const Function *F,

              const ObjAndPath &OAP) const;

  /// Return escape reason for V in BB
  EscReasonTy getFullEscReasonForBB(const BasicBlock *BB,
                                    const ObjAndPath &OAP) const;

  /// Is Value V is escaping in some path from Entry to BB?
  bool isEscapedForBBImpl(const BasicBlock *BB, const ObjAndPath &OAP,
                          EscReasonTy *EscReason, bool UseIPA) const;
  bool isEscapedForBB(const BasicBlock *BB, const ObjAndPath &OAP,
                      EscReasonTy *EscReason = nullptr) const;
  bool isEscapedForBBIPA(const BasicBlock *BB, const ObjAndPath &OAP,
                         EscReasonTy *EscReason = nullptr) const;
  /// Like isEscapedForBBIPA, but for the whole function: true if \p OAP is
  /// escaped in any block of \p F. The per-object notion of escape.
  bool isEscapedInFuncIPA(const Function *F, const ObjAndPath &OAP,
                          EscReasonTy *EscReason = nullptr) const;

  /// -tsan-ea-contents-escape: whether \p R says the object itself may be
  /// reached by another thread (CONTENTS alone says only what it holds).
  static bool reachesObject(const EscReasonTy &R);

  /// The object that stands for "anything": recorded when an operand the
  /// object walk cannot resolve is stored, passed or returned. A state that
  /// holds it escaped answers escaped for every object; a slot that points to
  /// it yields an escaped pointer. A uniqued undef of pointer type, so it is
  /// a real Value for the maps and a Constant for every dyn_cast.
  const Value *UnknownObj = nullptr;

  /// Make action for each pointee, if given object points to something
  void
  forEachPointeeDo(const ObjAndPath &OAP, const BasicBlock *BB,
                   const std::function<void(const ObjAndPath &)> &Action) const;

private:
  // Types of object escaping states
  enum class EscKindTy { NO_ESCAPE, MAY_ESCAPE, MAY_ALIASING };
  static constexpr unsigned MaxUnderlObjLookup = 20;

  // Reference to the function being analyzed.
  const Function &AnalyzedFunc;

  // List of escaping objects corresponding to each path in the object
  using EscapedObjectsTy = std::map<ObjAndPath, EscReasonTy>;

  // IPA information about arguments escapes (bottom-top)
  std::shared_ptr<IPABottomTopMap> IPABottomTopInfo;

  // IPA information about arguments escapes from calls (top-bottom)
  std::shared_ptr<IPAArgEscFromCallsMap> IPATopDownInfo;

  // Whether return value is escaping or not (need it in IPA)
  bool IsRetEscape = false;
  /// Set when a budget (-tsan-ea-max-*) was exceeded: every block's state
  /// holds Top and every pointer argument, the return escapes.
  bool Abandoned = false;
  std::string AbandonReason;
  void abandon(StringRef Reason, unsigned Blocks, unsigned Evals);
  struct EscapeState;
  struct StateJournal;
  struct BlockState;
  class StateView;

  /// Every block's out-state: a base shared by pointer plus the journal of
  /// the block's own transfer on it (see BlockState).
  DenseMap<const BasicBlock *, BlockState> BBEscapeStates;
  /// The state every block starts from, one object shared by pointer.
  std::shared_ptr<const EscapeState> EmptyState;
  /// Per-function union of BBEscapeStates, filled lazily; see
  /// findObjInFuncEscState.
  mutable DenseMap<const Function *, EscapeState> FuncEscapeStates;

  /// List of functions whose arguments don't escape
  std::shared_ptr<NonEscapingFuncsMap> NonEscapingFuncs;

  /// By value: the function-analysis result this was copied from is freed
  /// when a pass returns PreservedAnalyses::none(), while this object, held
  /// by the module-level result whose invalidate() returns false, lives on.
  /// A reference here was a use-after-free on every later query.
  TargetLibraryInfo TLI;

  class PointsToRelTy {
  public:
    using PointeeListTy = SmallSet<ObjAndPath, 4>;
    using PathToPointeeMap = std::map<FieldPathTy, PointeeListTy>;

  private:
    DenseMap<const Value *, PathToPointeeMap> PointsToMap;
    /// The number of (pointer, path, pointee) triples, so that a relation
    /// can be sized without a walk. Pairs are never removed, so two equal
    /// counts mean the relation is the same; the escape-marking walk keys
    /// its "already walked" cache on it (see addEscObjImpl).
    unsigned NumPairs = 0;
    /// The pointers whose stored lists forEachPointee is iterating in
    /// place, innermost last; addPointsToPair asserts it is not adding to
    /// one of them.
    mutable SmallVector<const Value *, 8> IteratingObjs;

  public:
    /// Merge with other PointsToRel object (needed in basic data flow analysis)
    void merge(const PointsToRelTy &Other);

    /// Add an points-to relation between two objects; whether it was new.
    bool addPointsToPair(const ObjAndPath &Pointer, const ObjAndPath &Pointee);

    /// Check whether points-to relation contains Pointer-Pointee pair
    bool containsPointsToPair(const ObjAndPath &Pointer,
                              const ObjAndPath &Pointee) const;

    /// Call \p Action on every pointee recorded for \p Pointer: those under
    /// every stored path of the object that overlaps the query's path (the
    /// whole object covers every field, a field covers the whole object).
    /// When one stored path matches, the list is iterated in place; when
    /// several do, their union is built first, exactly as it always was, so
    /// the order \p Action sees is the same either way. \p Action may add
    /// pairs, but not for \p Pointer's object -- the list being iterated is
    /// that object's -- which is what addPointsTo's closure does: it only
    /// ever adds to its own pointer, and never iterates that pointer's list.
    void forEachPointee(const ObjAndPath &Pointer,
                        function_ref<void(const ObjAndPath &)> Action) const;

    /// Walk one of this relation's stored lists -- \p Obj's -- in place,
    /// guarded as forEachPointee guards it (see IteratingObjs); the single
    /// matching list of forEachPointee, or of forEachPointeeOver when it
    /// belongs to a base or to a journal.
    void walkList(const Value *Obj, const PointeeListTy &List,
                  function_ref<void(const ObjAndPath &)> Action) const;

    /// See NumPairs.
    unsigned getVersion() const { return NumPairs; }

    /// Add to \p Out every pointee recorded under a path of \p Pointer.Obj
    /// that overlaps \p Pointer.Path, in path order.
    void collectPointees(const ObjAndPath &Pointer, PointeeListTy &Out) const;

    /// The per-path pointee sets of \p Obj; null when it points to nothing.
    const PathToPointeeMap *pathMap(const Value *Obj) const {
      const auto It = PointsToMap.find(Obj);
      return It == PointsToMap.end() ? nullptr : &It->second;
    }

    /// Visit every (pointer, pointee) pair.
    template <class Fn> void forEachPair(Fn F) const {
      for (const auto &[PointerObj, PathToPointee] : PointsToMap)
        for (const auto &[Path, Pointees] : PathToPointee)
          for (const ObjAndPath &Pointee : Pointees)
            F(ObjAndPath{PointerObj, Path}, Pointee);
    }

    /// Visit every pair that \p Other does not have, with the lookups into
    /// \p Other done once per pointer and once per path.
    template <class Fn>
    void forEachPairNotIn(const PointsToRelTy &Other, Fn F) const {
      for (const auto &[PointerObj, PathToPointee] : PointsToMap) {
        const PathToPointeeMap *OtherPaths = Other.pathMap(PointerObj);
        for (const auto &[Path, Pointees] : PathToPointee) {
          const PointeeListTy *OtherPointees = nullptr;
          if (OtherPaths)
            if (const auto It = OtherPaths->find(Path); It != OtherPaths->end())
              OtherPointees = &It->second;
          for (const ObjAndPath &Pointee : Pointees)
            if (!OtherPointees || !OtherPointees->contains(Pointee))
              F(ObjAndPath{PointerObj, Path}, Pointee);
        }
      }
    }

    /// Replace the pointee set of (\p Obj, \p Path) by the same elements in
    /// the order of \p Ordered.
    void reorderPointees(const Value *Obj, const FieldPathTy &Path,
                         ArrayRef<ObjAndPath> Ordered) {
      PointeeListTy &Set = PointsToMap[Obj][Path];
      assert(Set.size() == Ordered.size() && "reorder changes the set");
      Set.clear();
      for (const ObjAndPath &Pointee : Ordered)
        Set.insert(Pointee);
    }

    unsigned size() const { return NumPairs; }
    bool empty() const { return NumPairs == 0; }

    /// We need it to check if something changed in the data-flow analysis
    bool operator==(const PointsToRelTy &Other) const;

    /// Print alias relation
    void print(raw_ostream &OS) const;
  };

  /// What the escape-marking walks of one transfer have established: an
  /// entry (Node -> (Version, Bits)) says that at points-to version Version
  /// -- the count of the pairs the state has, a base's and a journal's
  /// together for a StateView -- every object reachable from Node, Node
  /// included, was recorded escaped with every bit of Bits, so marking any
  /// of them with a subset of Bits again changes nothing (see
  /// addEscObjImpl). Held by the state the transfer runs on: EscapeState
  /// keeps one across its own transfer, a StateView one for its lifetime.
  using WalkCacheTy = DenseMap<ObjAndPath, std::pair<unsigned, EscReasonTy>>;

  struct EscapeState {
    /// Compare EscapeStates (need in data flow analysis)
    bool operator==(const EscapeState &ES) const;
    bool operator!=(const EscapeState &ES) const { return !(*this == ES); }

    /// Make list of escaping object + its aliases, and add them to the list
    /// of escaping object
    void addEscObj(const ObjAndPath &EscObj, EscReasonTy EscReason,
                   const Instruction *I);

    /// Adds an object to the list of escaped objects with a specified escape
    /// reason. If the object is already in the list, update escape reason.
    void addEscObjOrReason(const ObjAndPath &OAP, EscReasonTy EscReason,
                           const Instruction *I);

    /// Check CheckedObj escape status (as [maybe] external object)
    /// and update AffectedObj if needed
    void checkAndUpdEscStatus(const ObjAndPath &Pointer,
                              const ObjAndPath &Pointee,
                              const EscapeAnalysisInfo *EAI,
                              const Instruction *I);

    void forEachPointeeDo(
        const ObjAndPath &OAP,
        const std::function<void(const ObjAndPath &)> &Action) const;

    /// Adds an alias relationship between a given alias and a pointee value
    /// in the escape analysis information. If the pointee value has previously
    /// escaped or if the alias itself is an escaping pointer, the alias is
    /// also marked as escaping.
    void addPointsTo(const UnderlObjTy &Pointer, const UnderlObjTy &Pointee,
                     const EscapeAnalysisInfo *EAI, const Instruction *I);

    void merge(const EscapeState &OtherES, const EscapeAnalysisInfo *EAI) {
      PointsTo.merge(OtherES.PointsTo);
      mergeEscapedObjects(OtherES.EscapedObjs);
      // A merge inserts entries without the whole-object rule of
      // addEscObjOrReason, so what the walks recorded no longer holds.
      WalkedClosure.clear();
    }

    /// Replay a journal that was recorded on top of this very state: the
    /// result is the state the journal stands for.
    void applyJournal(const StateJournal &J);

    /// Drop the walk cache, buckets included -- the state outlives the
    /// transfer, and a cleared DenseMap keeps its allocation; the transfer
    /// calls it once its block is done (the next evaluation starts from a
    /// fresh merge anyway).
    void forgetWalks() { decltype(WalkedClosure)().swap(WalkedClosure); }

    const EscapedObjectsTy &getEscObjs() const { return EscapedObjs; };
    const PointsToRelTy &getPointsTo() const { return PointsTo; }

    /// The primitives the transfer is written over (StateView has the same
    /// six, plus getEscReason and addEscObjOrReason).
    void forEachPointee(const ObjAndPath &Pointer,
                        function_ref<void(const ObjAndPath &)> Action) const {
      PointsTo.forEachPointee(Pointer, Action);
    }
    bool containsPointsToPair(const ObjAndPath &Pointer,
                              const ObjAndPath &Pointee) const {
      return PointsTo.containsPointsToPair(Pointer, Pointee);
    }
    void addPointsToPair(const ObjAndPath &Pointer, const ObjAndPath &Pointee) {
      PointsTo.addPointsToPair(Pointer, Pointee);
    }
    /// The points-to version the walk cache is keyed on: the pair count.
    unsigned getVersion() const { return PointsTo.getVersion(); }
    WalkCacheTy &walkCache() { return WalkedClosure; }

    /// Try to find object in the EscapedObjects and return escape reason
    EscReasonTy getEscReason(const ObjAndPath &OAP) const;

  private:
    // Set of allocations that escape in this block.
    EscapedObjectsTy EscapedObjs;

    // map from Alloca aliases to the original Allocas
    // Note that a Value may be the alias of multiple Allocas
    PointsToRelTy PointsTo;

    /// What the escape-marking walks have established (WalkCacheTy). A
    /// cache, not state: not compared, not printed, dropped on merge, on a
    /// journal replay and at the end of a transfer.
    WalkCacheTy WalkedClosure;

    /// Merge a list of escaped objects into this state's: entries added,
    /// reasons OR'd, nothing erased -- the join's union.
    void mergeEscapedObjects(const EscapedObjectsTy &Other);
  };

  /// A state expressed relative to a base: what a block's transfer did to
  /// the state it ran on, or what a join adds to the first predecessor's
  /// base -- the effect, not the calls that produced it, and canonical with
  /// respect to that base --
  ///   Set      entries whose reason differs from the base's, with the
  ///            reason the state has (it replaces the base's: new entries,
  ///            base entries the transfer grew by OR, and base entries a
  ///            join sets from other predecessors' values alone);
  ///   Erased   base entries the state does not have: the field entries an
  ///            escape by the whole object removes, and the entries every
  ///            predecessor of a join dropped;
  ///   AddedPT  points-to pairs the base does not have.
  /// The base with the journal replayed is the state exactly, and two
  /// journals on one base are equal iff the two states are.
  struct StateJournal {
    EscapedObjectsTy Set;
    std::set<ObjAndPath> Erased;
    PointsToRelTy AddedPT;
    /// Entries of Set that are not in the base; the state has
    /// Base.size() + NumNewKeys - Erased.size() entries.
    unsigned NumNewKeys = 0;

    bool empty() const {
      return Set.empty() && Erased.empty() && AddedPT.empty();
    }
    unsigned numEntries() const {
      return Set.size() + Erased.size() + AddedPT.size();
    }
    bool operator==(const StateJournal &O) const {
      return Set == O.Set && Erased == O.Erased && AddedPT == O.AddedPT;
    }
    bool operator!=(const StateJournal &O) const { return !(*this == O); }

    /// Fold one predecessor's entry for \p OAP into a join over \p Base
    /// (mergePredEscapeStates): OR'd with what is there, replacing the base's
    /// value if every predecessor on the base excluded it.
    void fold(const EscapeState &Base, const ObjAndPath &OAP,
              EscReasonTy Reason);

    /// Reads through the journal over \p Base: what the materialised
    /// out-state answers.
    std::optional<EscReasonTy> find(const EscapeState &Base,
                                    const ObjAndPath &OAP) const;
    EscReasonTy getEscReason(const EscapeState &Base,
                             const ObjAndPath &OAP) const;
    void collectPointees(const EscapeState &Base, const ObjAndPath &Pointer,
                         PointsToRelTy::PointeeListTy &Out) const;

    /// The materialised escaped set, entry by entry in key order, without
    /// building it.
    struct Cursor {
      EscapedObjectsTy::const_iterator BI, BE, SI, SE;
      const std::set<ObjAndPath> *Erased;
      Cursor(const EscapeState &Base, const StateJournal &J);
      const EscapedObjectsTy::value_type *next();
    };
  };

  /// A block's out-state: the state its transfer last ran on, shared by
  /// pointer with whoever else holds that version (the predecessor it was
  /// taken from, that predecessor's other successors), and the journal of
  /// the transfer on top of it. Materialised only when a successor with no
  /// other predecessor takes it as its own base.
  struct BlockState {
    std::shared_ptr<const EscapeState> Base;
    StateJournal Journal;
    /// The materialised out-state, built on first demand; Base itself
    /// when the journal is empty.
    mutable std::shared_ptr<const EscapeState> Materialised;
    /// Bumped every time the block's out-state changes.
    unsigned Version = 0;

    size_t numEscObjs() const {
      return Base->getEscObjs().size() + Journal.NumNewKeys -
             Journal.Erased.size();
    }
    EscReasonTy getEscReason(const ObjAndPath &OAP) const {
      return Journal.getEscReason(*Base, OAP);
    }
    void forEachPointeeDo(
        const ObjAndPath &OAP,
        const std::function<void(const ObjAndPath &)> &Action) const;
    /// Every entry of the out-state in key order.
    void
    forEachEscObj(function_ref<void(const ObjAndPath &, EscReasonTy)> F) const;
    /// Whether the two out-states are equal, without materialising either.
    bool sameStateAs(const BlockState &O) const;
  };

  /// The transfer, written once over the state type: EscapeState (a
  /// materialised state; the reference path of -tsan-ea-verify-journal) or
  /// StateView (a base and the journal being recorded on it).
  /// Check if function returns escaped object, and update function return
  /// escape status
  template <class StateT>
  void updRetEscStatus(const StateT &ES, const BasicBlock *BB,
                       const SmallVectorImpl<UnderlObjTy> &UnderlObjs);
  template <class StateT> void addEscapedPtrArgs(StateT &ES) const;

  /// Compute the resulting escape state for BB
  template <class StateT>
  void compBBEscapeState(const BasicBlock *BB, StateT &ES);

  /// The transfer's composite mutators, over the same two state types.
  template <class StateT>
  static void addEscObjImpl(StateT &S, const ObjAndPath &EscObj,
                            EscReasonTy EscReason, const Instruction *I);
  template <class StateT>
  static void addPointsToImpl(StateT &S, const UnderlObjTy &Pointer,
                              const UnderlObjTy &Pointee,
                              const EscapeAnalysisInfo *EAI,
                              const Instruction *I);
  /// The transitive step of addPointsTo: record Pointer -> Pointee, then
  /// Pointer -> everything Pointee reaches (depth first, in the stored
  /// order), then the escape checks -- see the definition. \p Reached
  /// holds the objects already known to be pointees of Pointer at the
  /// closure's path, so an edge to one of them is skipped without a
  /// lookup.
  template <class StateT>
  static void addPointsToClosureImpl(StateT &S, const UnderlObjTy &Pointer,
                                     const UnderlObjTy &Pointee,
                                     const EscapeAnalysisInfo *EAI,
                                     const Instruction *I,
                                     SmallPtrSetImpl<const Value *> &Reached);
  /// Call \p Action on every pointee of \p Pointer in the state that is
  /// \p Base with \p J on top, in the order the materialised state's
  /// forEachPointee would: the one stored list -- the base's or the
  /// journal's -- that overlaps the query walked in place when there is
  /// exactly one, the union StateJournal::collectPointees builds otherwise.
  static void forEachPointeeOver(const EscapeState &Base,
                                 const StateJournal &J,
                                 const ObjAndPath &Pointer,
                                 function_ref<void(const ObjAndPath &)> Action);
  template <class StateT>
  static void checkAndUpdEscStatusImpl(StateT &S, const ObjAndPath &Pointer,
                                       const ObjAndPath &Pointee,
                                       const EscapeAnalysisInfo *EAI,
                                       const Instruction *I);

  /// The in-state of \p BB as a base and a journal: its only predecessor's
  /// base and journal, the predecessor's materialised state once that
  /// journal is large, or the join of several predecessors' expressed over
  /// the first one's base; the empty state for a block with none.
  BlockState mergePredEscapeStates(const BasicBlock *BB);

  /// A join with many predecessors is evaluated once per predecessor that
  /// changes; this remembers its in-state and what every predecessor
  /// contributed, so that the next evaluation folds only the predecessors
  /// that changed since (see mergePredEscapeStates).
  struct JoinCache {
    std::shared_ptr<const EscapeState> Base;
    StateJournal InJournal;
    struct PredEntry {
      /// Strong: a predecessor's superseded base stays alive until the
      /// predecessor is folded again, for the growth check. A weak pointer
      /// here saved a quarter of the extract's memory and cost 800 cache
      /// misses, each a fold over hundreds of bases (2-4x the time).
      std::shared_ptr<const EscapeState> Base;
      unsigned Version;
      StateJournal Journal;
    };
    SmallVector<PredEntry, 8> Preds;
  };
  DenseMap<const BasicBlock *, JoinCache> JoinCaches;
  /// The cached join brought up to date, or nothing if a predecessor
  /// changed in a way the incremental fold does not cover.
  std::optional<StateJournal>
  updateJoinCache(JoinCache &C, ArrayRef<const BlockState *> Preds,
                  unsigned BaseIdx);
  /// Fold a state's entries into a join over \p B (mergePredEscapeStates):
  /// the entries B covers and the journal has not touched are skipped by a
  /// walk over the sorted maps, without lookups; \p Skip names entries to
  /// leave out. Pairs are added to \p J.AddedPT; \p OnNewPair sees each
  /// pair that was new to it.
  static void foldStateInto(StateJournal &J, const EscapeState &B,
                            const EscapeState &X,
                            const std::set<ObjAndPath> &Skip,
                            function_ref<void(const ObjAndPath &)> OnNewPair);
  /// Whether \p New has every entry of \p Old with at least its reason bits
  /// and every pair of it.
  static bool subsumes(const EscapeState &New, const EscapeState &Old);
  /// The join done the old way -- every predecessor's materialised
  /// out-state merged in turn -- the reference of -tsan-ea-verify-journal.
  EscapeState mergePredEscapeStatesFromScratch(const BasicBlock *BB);
  /// A block's materialised out-state, cached per version of the block.
  static std::shared_ptr<const EscapeState> materialise(const BlockState &BS);

  /// Check if it's non-constant global variable (which can be modified)
  static bool isNonConstGV(const Value *V);

  /// Check if that's the object is "already escaped":
  /// e.g. pointer function argument or global variable.
  EscReasonTy getExtObjStatusWithArgLookup(const Value *V) const;
  static EscReasonTy getExtObjStatus(const Value *V);

  /// Get escape status of the object and if it's a pointer argument,
  /// lookup in the top-bottom argument escape analysis
  EscReasonTy getExtObjStatusIPA(const Value *V) const;

  /// Determine what kind of escape behaviour V may exhibit.
  struct EscInfoTy {
    EscKindTy EscKind;
    std::optional<std::variant<EscReasonTy, SmallVector<UnderlObjTy>>>
        EscDetails = std::nullopt;
  };

  /// Determine what kind of escape behaviour V may exhibit, return
  /// escape reason and list of aliases if applicable.
  EscInfoTy getEscInfoForOpnd(const Use &U) const;

  /// Functions to process operand/instruction pair to get escape status
  EscInfoTy getEscInfoCall(const Use &U, const Instruction *I) const;
  EscInfoTy getEscInfoLoad(const Instruction *I) const;
  EscInfoTy getEscInfoStore(const Use &U, const Instruction *I) const;
  EscInfoTy getEscInfoAtomicRMW(const Use &U, const Instruction *I) const;
  EscInfoTy getEscInfoAtomicCmpXchg(const Use &U, const Instruction *I) const;
  EscInfoTy getEscInfoGetElementPtr(const Instruction *I) const;
  EscInfoTy getEscInfoICmp(const Use &U, const Instruction *I) const;
  EscInfoTy getEscInfoRet(const Use &U) const;

  /// Print escaped objects in some path from Entry to BB
  void printEscapingForBB(const BasicBlock *BB, raw_ostream &OS,
                          ModuleSlotTracker *MST = nullptr) const;

  /// Taken from CaptureTracker
  static bool isDereferenceableOrNull(const Value *O, const DataLayout &DL);

  /// Check whether type contains pointers
  /// True if \p Ty is a pointer or an aggregate (struct, array or vector)
  /// that transitively contains one.
  static bool typeContainsPointerType(const Type *Ty);

  /// Find in ArgsEscapes given argument and return escape status
  EscReasonTy getArgEscBottomTopIPA(unsigned ArgNo, const Function *Func) const;

  /// Find argument in the from-callers (top-bottom) escape info
  EscReasonTy getArgEscTopDownIPA(unsigned ArgNo, const Function *Func) const;
};

/// EA's interceptor toggle (ThreadSanitizer.cpp) skips the interceptor of a
/// call to one of these C-library functions when every pointer it gets is
/// private. The whole-program pass lists the ones the program defines itself
/// in EALibcallDefsFileName; a per-unit compile toggles only the others.
ArrayRef<StringLiteral> eaToggleLibcalls();
inline constexpr const char *EALibcallDefsFileName = "ea_libcall_defs.txt";

/// Interface to access safety global (interprocedural) analysis results.
class EscapeAnalysisGlobalInfo {
  Module &M;
  DenseMap<const Function *, EscapeAnalysisInfo> FuncEscapeInfo;
  ModuleAnalysisManager &MAM;
  /// The module's assembler text, read once: a symbol it names (.symver, an
  /// asm alias) is reachable from code the IR does not show.
  std::string ModuleAsm;

  /// List of functions whose arguments don't escape
  static constexpr auto FuncWhiteListFileName = "ea_summary.txt";
  /// A summary was loaded for this module; do not overwrite it.
  bool SummaryLoaded = false;
  std::shared_ptr<EscapeAnalysisInfo::NonEscapingFuncsMap> NonEscapingFuncs =
      std::make_shared<EscapeAnalysisInfo::NonEscapingFuncsMap>();

  /// Map for escape information for function arguments from inside of the
  /// function (escape comes from inner objects).
  std::shared_ptr<EscapeAnalysisInfo::IPABottomTopMap> IPABottomTopEscInfo =
      std::make_shared<EscapeAnalysisInfo::IPABottomTopMap>();

  /// Map for escape information about argument from outside of the function
  /// (escape comes from passing parameters to the function calls)
  std::shared_ptr<EscapeAnalysisInfo::IPAArgEscFromCallsMap>
      IPATopDownArgEscInfo =
          std::make_shared<EscapeAnalysisInfo::IPAArgEscFromCallsMap>();

  /// Traverse SCCs in the call graph, find recursive functions and SCCs
  /// init IPAFuncEscInfo
  bool traverseSCCsAndInitIPAEscInfo(
      CallGraph &CG, SmallPtrSet<const Function *, 8> &RecursiveFuncs);

  /// Bottom-top traversal of SCCs of the callgraph, do local analysis,
  /// fill FuncEscapeInfo, IPAFuncEscInfo
  bool
  traverseCGBottomTop(CallGraph &CG,
                      const SmallPtrSetImpl<const Function *> &RecursiveFuncs,
                      SmallVector<std::vector<CallGraphNode *>> &SCCList);

  /// Init escape status of arguments and return
  static void
  setAllPtrArgsNotEscaped(EscapeAnalysisInfo::IPABottomTopMap &IPAFuncEscInfo,
                          const Function *F);

  /// Return map: Function -> list of call instructions
  DenseMap<const Function *, SmallVector<const CallBase *>>
  getFuncToCallSitesMap();

  /// Check weather function passed to the Objective C selector
  bool isFuncPassedToObjCSelector(const Function *F) const;

  /// Compute escape status for the function argument based on call instructions
  void traverseCGTopDown(
      const SmallVectorImpl<std::vector<CallGraphNode *>> &SCCList,
      const DenseMap<const Function *, SmallVector<const CallBase *>>
          &FuncCallSites,
      const SmallPtrSetImpl<const Function *> &RecursiveFuncs);

  void printArgEscStatus() const;

  /// Compute escape status for the function argument based on call instructions
  void evalTopDownArgEscStatus(
      const DenseMap<const Function *, SmallVector<const CallBase *>>
          &FuncCallSites,
      const Function *F) const;

  /// Check if call graph node is the recursive call
  /// (relevant for SCC with 1 node)
  static bool isRecursiveCallGraphNode(const CallGraphNode *CGN);
  void updIPAFuncEscInfo(const Function *F,
                         const EscapeAnalysisInfo &EAI) const;
  static void printSCC(const std::vector<CallGraphNode *> &SCC);

  /// Read function names whose arguments don't escape
  void readNonEscapingFuncs();

  /// Write information on program (non-library) functions whose arguments don't
  /// escape, based on the IPA analysis
  void writeIPASummary();
  void writeLibcallDefs();

public:
  explicit EscapeAnalysisGlobalInfo(CallGraph &CG, Module &M,
                                    ModuleAnalysisManager &MAM_);
  void print(Module &M, raw_ostream &O) const;

  /// For given pointer, get underlying objects, and get escape status for them
  bool isEscapedUndrlObjOrPointee(const Value *Addr,
                                  const TargetLibraryInfo &TLI,
                                  const BasicBlock *BB,
                                  EscapeAnalysisInfo::EscReasonTy &EscReason);
  /// isEscapedUndrlObjOrPointee with the per-object notion: does the object
  /// (or, if \p Addr was loaded, anything it may point to) escape anywhere in
  /// \p F. Used to attribute what the per-point notion elides beyond it.
  bool isEscapedUndrlObjOrPointeeAnywhere(
      const Value *Addr, const TargetLibraryInfo &TLI, const Function *F,
      EscapeAnalysisInfo::EscReasonTy &EscReason);

  /// Is Value V is escaping in some path from Entry to BB in the function F
  bool isEscapedForBBTSan(const Function *F, const BasicBlock *BB,
                          const UnderlObjTy &UnderlObj,
                          EscapeAnalysisInfo::EscReasonTy &EscReason);

  /// This is needed for using with OuterAnalysisManagerProxy
  bool invalidate(Module &, const PreservedAnalyses &,
                  ModuleAnalysisManager::Invalidator &) { return false; }

  static std::ofstream EscFuncsFile;
};

/// EscapeAnalysisInfo wrapper for the new pass manager.
class EscapeAnalysis : public AnalysisInfoMixin<EscapeAnalysis> {
  friend AnalysisInfoMixin<EscapeAnalysis>;
  static AnalysisKey Key;

public:
  using Result = EscapeAnalysisInfo;
  static Result run(Function &F, FunctionAnalysisManager &AM);
};

/// Printer pass for the \c EscapeAnalysis results.
class EscapeAnalysisPrinterPass
    : public PassInfoMixin<EscapeAnalysisPrinterPass> {
  raw_ostream &OS;

public:
  explicit EscapeAnalysisPrinterPass(raw_ostream &OS) : OS(OS) {}
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &AM) const;
  static bool isRequired() { return true; }
};

/// This pass performs the global (interprocedural) escape analysis.
class EscapeAnalysisGlobal : public AnalysisInfoMixin<EscapeAnalysisGlobal> {
  friend AnalysisInfoMixin<EscapeAnalysisGlobal>;
  static AnalysisKey Key;

public:
  using Result = EscapeAnalysisGlobalInfo;
  Result run(Module &M, ModuleAnalysisManager &AM);
};

/// Printer pass for the \c EscapeGlobalAnalysis results.
class EscapeAnalysisGlobalPrinterPass
    : public PassInfoMixin<EscapeAnalysisGlobalPrinterPass> {
  raw_ostream &OS;

public:
  explicit EscapeAnalysisGlobalPrinterPass(raw_ostream &OS) : OS(OS) {}
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM) const;
  static bool isRequired() { return true; }
};

} // end namespace llvm

#endif // LLVM_ANALYSIS_ESCAPEANALYSIS_H
