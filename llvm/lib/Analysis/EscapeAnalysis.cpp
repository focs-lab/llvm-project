//==- EscapeAnalysis.cpp - Generic Escape Analysis Implementation --==//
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

#include "llvm/Analysis/EscapeAnalysis.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Analysis/SingleThreaded.h"

#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SCCIterator.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/CaptureTracking.h"
#include "llvm/Analysis/MemoryBuiltins.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Analysis/TsanLibFacts.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/ModuleSlotTracker.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/Signals.h"

#include <deque>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace llvm;


// Which notion of "escaped" an access is judged by.
//
// The default is per program point: an access is elided if the object has not
// escaped on any path from the function entry to the access's block. That
// elides a write made before the object's address is published in a later
// block, and with it the report stock TSan would give on that object (the
// publication itself is still reported). The paper's escape proposition is
// stated per object -- an access is exempt only if no location it touches is
// marked escaping -- which is the flow-insensitive notion this flag selects:
// an object that escapes anywhere in the function is escaped everywhere in it.
// Measurement switches for two fail-closed rules, so their cost can be
// attributed. Both default on; turning either off is unsound.
static cl::opt<bool> ClEAContentsEscape(
    "tsan-ea-contents-escape", cl::init(true), cl::Hidden,
    cl::desc("A value loaded from an object and then published publishes "
             "what the object holds -- its recorded pointees escape, and the "
             "object is marked CONTENTS -- not the object itself, which "
             "stays local unless its own address escapes. A callee's argument "
             "marked CONTENTS alone makes the caller mark its object so, "
             "rather than escape it"));

static cl::opt<bool> ClEAUnknownTop(
    "tsan-ea-unknown-operand-is-top", cl::init(true), cl::Hidden,
    cl::desc("An operand the object walk cannot resolve, once stored, passed "
             "or returned, makes every object escaped (UNSOUND if off)"));
// Kept so that scripts passing it still run: a loaded pointer now counts as
// escaped whatever the slot's recorded pointees (isEscapedForBBTSan), so this
// no longer has an effect.
static cl::opt<bool> ClEAUnseenPointeeEscapes(
    "tsan-ea-unseen-pointee-escapes", cl::init(true), cl::Hidden,
    cl::desc("No effect: a pointer loaded from memory is always escaped"));
/// Pointer bytes that travel as non-pointer data: any value computed from
/// loaded bytes -- through arithmetic, at any width -- that is stored, passed
/// to a call or returned publishes the memory it was loaded from, as a loaded
/// pointer would (carriedLoads). Copying a pointer through an integer is
/// implementation-defined, not undefined, so it is not assumed away (proposed
/// Assumption A7 was not adopted). Its cost, estimated from the class runs:
/// +0.86 pp of FFmpeg's executed checks under all analyses (+1.01 with EA
/// alone), +0.04 on SQLite, +0.00 on memcached. Off (measurement only, and
/// unsound): only a store of at least 64 bits carrying loaded bytes directly or
/// through phi/select/freeze/bitcast counts.
static cl::opt<bool> ClEAIntegerCopiesEscape(
    "tsan-ea-integer-copies-escape", cl::init(true), cl::Hidden,
    cl::desc("Escape analysis: any value computed from bytes loaded from "
             "memory, stored, passed to a call or returned, publishes that "
             "memory like a loaded pointer"));
static cl::opt<bool> ClEAFlowInsensitive(
    "tsan-ea-flow-insensitive", cl::init(false), cl::Hidden,
    cl::desc("Treat an object that escapes anywhere in a function as escaped "
             "at every point of it (the per-object notion), instead of only "
             "from the point of escape on"));

/// Development check for the worklist: re-evaluate every block the dirty
/// test would skip and assert that its state and the return-escape bit come
/// out unchanged. Off by default; used by the gate runs.
static cl::opt<bool> ClEAVerifySkips(
    "tsan-ea-verify-skips", cl::init(false), cl::Hidden,
    cl::desc("Escape analysis: recompute every skipped block evaluation and "
             "assert it is a no-op (slow; for verification)"));

/// Development check for the shared-base representation of the block states
/// (BlockState, StateJournal): at every block evaluation, also compute the
/// in-state the old way (every predecessor's materialised out-state merged
/// in turn) and run the transfer on a copy of it, and check that the
/// shared-base join and the journal replayed on the base give the same state,
/// the same return-escape bit and the same change verdict. Off by default;
/// used by the gate runs.
static cl::opt<bool> ClEAVerifyJournal(
    "tsan-ea-verify-journal", cl::init(false), cl::Hidden,
    cl::desc("Escape analysis: recompute every block evaluation from "
             "materialised states and assert the journal representation "
             "agrees (slow; for verification)"));

/// A block with one predecessor takes that predecessor's base and a copy of
/// its journal, so that a chain of blocks stays relative to the base it
/// started from (the switch block's state, for a parser's cases) and a join
/// over the chains sees one base; once the journal is larger than this, the
/// block takes the predecessor's materialised state instead, so that a
/// journal does not keep growing along a long chain or around a loop.
static cl::opt<unsigned> ClEARebaseJournalEntries(
    "tsan-ea-rebase-journal-entries", cl::init(64), cl::Hidden,
    cl::desc("Escape analysis: a block with one predecessor copies the "
             "predecessor's journal when it has at most this many entries "
             "and takes its materialised state otherwise"));

/// The same for a join: its in-state is materialised when the journal over
/// the first predecessor's base is larger than this, so that neither its
/// successors (which copy or fold the journal) nor its own next evaluation
/// carry it around -- the parser's loop header, whose first predecessor is
/// the entry block on the empty base and whose other predecessor brings the
/// whole loop-carried state. Every materialisation is a base of its own,
/// which the blocks evaluated against it keep alive; without this rule the
/// extract takes five times longer (the successors re-base one by one).
static cl::opt<unsigned> ClEARebaseJoinJournalEntries(
    "tsan-ea-rebase-join-journal-entries", cl::init(64), cl::Hidden,
    cl::desc("Escape analysis: a join materialises its in-state when its "
             "journal has more than this many entries (0: never)"));

/// A join with at least this many predecessors keeps its last in-state and
/// folds only the predecessors that changed since (JoinCache).
static cl::opt<unsigned> ClEAJoinCacheMinPreds(
    "tsan-ea-join-cache-min-preds", cl::init(16), cl::Hidden,
    cl::desc("Escape analysis: a join with at least this many predecessors "
             "is updated incrementally between evaluations"));

/// Budgets. A function that exceeds one is not analysed: every object in it
/// is treated as escaped (see EscapeAnalysisInfo::abandon), which keeps all
/// of its accesses instrumented -- no race lost, only reach. The defaults
/// are several times the largest values seen on the benchmark programs
/// (sqlite3.c, memcached, MySQL's sql_yacc.cc), so nothing there trips them.
static cl::opt<unsigned> ClEAMaxBlocks(
    "tsan-ea-max-blocks", cl::init(50000), cl::Hidden,
    cl::desc("Escape analysis: give up (everything escaped) on a function "
             "with more basic blocks than this"));
static cl::opt<unsigned> ClEAMaxEvalsPerBlock(
    "tsan-ea-max-evals-per-block", cl::init(64), cl::Hidden,
    cl::desc("Escape analysis: give up when the fixpoint has evaluated more "
             "than this many times the number of blocks"));
static cl::opt<unsigned> ClEAMaxStateEntries(
    "tsan-ea-max-state-entries", cl::init(1u << 20), cl::Hidden,
    cl::desc("Escape analysis: give up when a block's escaped set grows "
             "beyond this many entries"));
static cl::opt<bool> ClEAReportAbandoned(
    "tsan-ea-report-abandoned", cl::init(false), cl::Hidden,
    cl::desc("Escape analysis: print a line for every function it gave up "
             "on"));

/// Measurement switches for the two exact compile-time cuts in the state's
/// pointee handling. Off restores the old code paths: every pointee list is
/// copied before it is walked, and the closure and the escape-marking walk
/// take every step, including the ones that cannot change anything. The
/// verdicts and the printed states are the same either way (pinned by
/// escape-pointee-chain.ll); the switches exist to attribute the time.
static cl::opt<bool> ClEAPointeeViews(
    "tsan-ea-pointee-views", cl::init(true), cl::Hidden,
    cl::desc("Escape analysis: walk a pointer's stored pointee list in place "
             "instead of copying it (off: the old copying path)"));
static cl::opt<bool> ClEAClosureCuts(
    "tsan-ea-closure-cuts", cl::init(true), cl::Hidden,
    cl::desc("Escape analysis: skip the steps of the points-to closure and "
             "of the escape-marking walk that provably change nothing (off: "
             "take every step)"));

#define DEBUG_TYPE "ea"

STATISTIC(NumEAContentsMarks,
          "Objects marked CONTENTS (-tsan-ea-contents-escape): what they "
          "held escaped, not they");
STATISTIC(NumEAContentsBesideFields,
          "CONTENTS-only whole-object entries kept beside field entries");
STATISTIC(NumEATopDownContentsFallback,
          "Parameters whose top-down CONTENTS was overridden by a reaching "
          "bottom-up summary (the A33c M-c1 premise failing, fail closed)");

STATISTIC(NumEAAbandoned,
          "Escape analysis: functions given up on (budget exceeded; every "
          "object treated as escaped)");
STATISTIC(NumEAPops, "Escape analysis: worklist pops");
STATISTIC(NumEAEvals, "Escape analysis: block evaluations (merge + transfer)");
STATISTIC(NumEASkippedPops,
          "Escape analysis: pops skipped because no predecessor changed");
STATISTIC(NumEAPredMerges, "Escape analysis: predecessor states merged");
STATISTIC(NumEAStateChanges, "Escape analysis: block states that changed");
STATISTIC(NumEAMaxStateEntries,
          "Escape analysis: largest escaped set of a block state");
STATISTIC(NumEAMaxBlocks, "Escape analysis: most blocks in one function");
STATISTIC(NumEAJoinPredsDeduped,
          "Escape analysis: join predecessors whose base was already merged");
STATISTIC(NumEAJournalReplays, "Escape analysis: journals replayed in joins");
STATISTIC(NumEASharedBases,
          "Escape analysis: in-states taken from the predecessor by pointer");
STATISTIC(NumEAMaterialised,
          "Escape analysis: out-states materialised (copied) for a successor");
STATISTIC(NumEAJoinBasesFolded,
          "Escape analysis: join bases folded in as a difference from the "
          "first predecessor's");
STATISTIC(NumEAJournalEntriesFolded,
          "Escape analysis: journal entries folded in joins");
STATISTIC(NumEAJoinsIncremental,
          "Escape analysis: joins brought up to date from the cache");
STATISTIC(NumEAJoinCacheMisses,
          "Escape analysis: cached joins recomputed from scratch");
STATISTIC(NumEAJoinsRebased,
          "Escape analysis: joins materialised because the journal grew "
          "past -tsan-ea-rebase-join-journal-entries");
STATISTIC(NumEAMaxPointsToPairs,
          "Escape analysis: most points-to pairs in a block state");
STATISTIC(NumEAMaxJournalEntries,
          "Escape analysis: largest journal of a block state");
STATISTIC(NumEAUnknownOperands,
          "Escape analysis: operands the object walk could not resolve");
STATISTIC(NumEAUnresolvedIntToPtr, "  unresolved: inttoptr");
STATISTIC(NumEAUnresolvedNull, "  unresolved: null");
STATISTIC(NumEAUnresolvedUndef, "  unresolved: undef/poison");
STATISTIC(NumEAUnresolvedConstExpr, "  unresolved: constant expression");
STATISTIC(NumEAUnresolvedPHI, "  unresolved: phi");
STATISTIC(NumEAUnresolvedSelect, "  unresolved: select");
STATISTIC(NumEAUnresolvedLoad, "  unresolved: load");
STATISTIC(NumEAUnresolvedExtractValue, "  unresolved: extractvalue");
STATISTIC(NumEAUnresolvedGEP, "  unresolved: gep (lookup limit)");
STATISTIC(NumEAUnresolvedOther, "  unresolved: other");
STATISTIC(NumEAUnseenPointeeLoads,
          "Escape analysis: queries answered escaped because the address was "
          "loaded from memory");
STATISTIC(NumEAPointeeViews,
          "Escape analysis: pointee lists walked in place (one stored path "
          "matched the query)");
STATISTIC(NumEAPointeeSnapshots,
          "Escape analysis: pointee lists copied before the walk (several "
          "stored paths overlap the query, or -tsan-ea-pointee-views=0)");
STATISTIC(NumEAClosureSteps,
          "Escape analysis: points-to pairs added by addPointsTo (direct and "
          "transitive)");
STATISTIC(NumEAClosureSkipped,
          "Escape analysis: closure edges to an object already reached, "
          "skipped without a lookup");
STATISTIC(NumEAEscWalkNodes,
          "Escape analysis: nodes visited by the escape-marking walks");
STATISTIC(NumEAEscWalkPruned,
          "Escape analysis: escape-marking subtrees pruned (walked already at "
          "this points-to version with these bits)");

#define PRINT_ESCAPING_CALLEES "ea-escaping-callees"

//===----------------------------------------------------------------------===//
// For debug
//===----------------------------------------------------------------------===//

bool EscapeAnalysisInfo::reachesObject(const EscReasonTy &R) {
  if (!ClEAContentsEscape)
    return R.any();
  return (R & ~EscReasonTy(EscReasonBits::CONTENTS)).any();
}

/// -tsan-ea-contents-escape: CONTENTS belongs to the slot contentsEscape marks
/// and to nothing else. Anything that escapes because of such a slot -- stored
/// into it, reached from it -- escapes as it would have with the slot escaped
/// in full, so the reason it carries is a full one.
static EscapeAnalysisInfo::EscReasonTy
fullReason(EscapeAnalysisInfo::EscReasonTy R) {
  const EscapeAnalysisInfo::EscReasonTy Contents(
      EscapeAnalysisInfo::EscReasonBits::CONTENTS);
  if ((R & Contents).any()) {
    R &= ~Contents;
    R |= EscapeAnalysisInfo::EscReasonTy(EscapeAnalysisInfo::OTHER);
  }
  return R;
}

/// -tsan-ea-contents-escape: CONTENTS on the object that stands for "anything"
/// would turn "everything escaped" into "nothing escaped" (A33 H1).
static bool isContentsOnTop(const ObjAndPath &OAP,
                            const EscapeAnalysisInfo::EscReasonTy &R) {
  return isa<UndefValue>(OAP.Obj) &&
         (R & EscapeAnalysisInfo::EscReasonTy(
                  EscapeAnalysisInfo::EscReasonBits::CONTENTS))
             .any();
}

void EscapeAnalysisInfo::printEscReason(EscReasonTy EscReason) {
  if (EscReason[0]) dbgs() << "GPTR_ALIASING ";
  if (EscReason[1]) dbgs() << "PTR_ARG_ALIASING ";
  if (EscReason[2]) dbgs() << "PASSING_TO_CALL ";
  if (EscReason[3]) dbgs() << "RET_PTR ";
  if (EscReason[4]) dbgs() << "VOLATILE ";
  if (EscReason[5]) dbgs() << "ESCAPED_CALL ";
  if (EscReason[6]) dbgs() << "OTHER ";
  if (EscReason[7]) dbgs() << "INVALID ";
  if (EscReason[8]) dbgs() << "CONTENTS ";
  dbgs() << "\n";
}

/// Print IPA Function Escape Information
[[maybe_unused]] static void
printIPAFuncEscInfo(const EscapeAnalysisInfo::IPABottomTopMap *IPAFuncEscInfo,
                    raw_ostream &OS) {
  OS << "IPA Function Escape Analysis Information:\n";
  if (IPAFuncEscInfo == nullptr)
    return;

  for (const auto &FuncInfo : *IPAFuncEscInfo) {
    const auto &Info = FuncInfo.second;
    const Function *F = FuncInfo.first;
    OS << "Function: " << F->getName() << "\n";

    if (!Info.ArgEscapes.empty()) {
      OS << "Argument Escape Reasons:\n";
      for (const auto &ArgInfo : Info.ArgEscapes) {
        OS << "  Arg Index: " << ArgInfo.first << " - Escape Reasons: ";
        EscapeAnalysisInfo::printEscReason(ArgInfo.second);
        OS << "\n";
      }
    }
    OS << "Return Value Escapes: " << (Info.IsRetEscape ? "Yes" : "No") << "\n";
  }
}

void EscapeAnalysisGlobalInfo::printSCC(
    const std::vector<CallGraphNode *> &SCC) {
  dbgs() << "SCC: " << SCC.size() << "\n";
  for (const CallGraphNode *CGN : SCC) {
    if (CGN->getFunction())
      dbgs() << "\t" << CGN->getFunction()->getName() << "\n";
  }
}

static std::string dbgPathToStr(const FieldPathTy &Path) {
  if (Path == EmptyFieldPath)
    return "";

  std::string Result;
  raw_string_ostream RSO(Result);
  RSO << " | Path: ";
  for (size_t i = 0; i < Path.size(); ++i) {
    if (i != 0)
      RSO << " ";
    RSO << Path[i];
  }
  RSO.flush();
  return Result;
}

static std::string dbgObjToStr(const Value *Obj) {
  std::string Output;
  raw_string_ostream OS(Output);
  if (const auto *F = dyn_cast<Function>(Obj))
    OS << F->getName() << "\t";
  else if (const auto *BB = dyn_cast<BasicBlock>(Obj))
    OS << BB->getName() << "\t";
  else
    OS << *Obj << "\t";
  OS.flush();
  return Output;
}

static void dbgPrintAliasCand(const SmallVectorImpl<UnderlObjTy> &UnderlObjs) {
  for (const auto &A : UnderlObjs)
    dbgs() << "\tAlias candidate: " << *A.Obj << "\n";
}

void EscapeAnalysisGlobalInfo::printArgEscStatus() const {
  dbgs() << "\nIsArgEscapedFromCalls:\n";
  for (const auto &Entry : *IPATopDownArgEscInfo) {
    const Function *F = Entry.first;
    const SmallVector<uint8_t> &EscapedArgs = Entry.second;
    dbgs() << "\tFunction: " << F->getName() << "\n";
    for (unsigned ArgIdx = 0; ArgIdx < EscapedArgs.size(); ++ArgIdx) {
      dbgs() << "\t\tArg " << ArgIdx << ": "
             << ((EscapedArgs[ArgIdx] & EscapeAnalysisInfo::ArgTDEscaped)    ? "YES"
                 : (EscapedArgs[ArgIdx] & EscapeAnalysisInfo::ArgTDContents) ? "CONTENTS"
                                                         : "NO")
             << "\n";
    }
  }
  dbgs() << "\n";
}

//===----------------------------------------------------------------------===//
// Utils
//===----------------------------------------------------------------------===//

static bool isLocalAndExactFunc(const Function *F) {
  return F && !F->isDeclaration() && F->isDefinitionExact();
}

/// For a library routine the analysis models as a copy, the argument that
/// receives the bytes read from argument \p Src. Only a declaration is the
/// routine its name says. The generic __atomic_* libcalls, which the
/// compiler emits for atomics too large for an instruction, copy the same
/// way: __atomic_load copied a slot a callee had filled into another local,
/// whose publication then published nothing (shape 62).
static std::optional<unsigned> getLibCopyDest(const CallBase &Call,
                                              unsigned Src,
                                              const TargetLibraryInfo &TLI) {
  const Function *F = Call.getCalledFunction();
  if (!F || !F->isDeclaration())
    return std::nullopt;
  std::optional<unsigned> Dst;
  LibFunc Func;
  if (TLI.getLibFunc(*F, Func) && TLI.has(Func)) {
    switch (Func) {
    case LibFunc_memcpy:
    case LibFunc_memmove:
    case LibFunc_mempcpy:
    case LibFunc_memccpy:
    case LibFunc_memcpy_chk:
    case LibFunc_memmove_chk:
    case LibFunc_mempcpy_chk:
    case LibFunc_memccpy_chk:
      if (Src == 1)
        Dst = 0;
      break;
    // The string copies put the source's bytes at the destination as well.
    case LibFunc_strcpy:
    case LibFunc_strncpy:
    case LibFunc_stpcpy:
    case LibFunc_stpncpy:
    case LibFunc_strcat:
    case LibFunc_strncat:
    case LibFunc_strlcpy:
    case LibFunc_strlcat:
    case LibFunc_strcpy_chk:
    case LibFunc_strncpy_chk:
    case LibFunc_stpcpy_chk:
    case LibFunc_stpncpy_chk:
    case LibFunc_strcat_chk:
    case LibFunc_strncat_chk:
    case LibFunc_strlcpy_chk:
    case LibFunc_strlcat_chk:
      if (Src == 1)
        Dst = 0;
      break;
    case LibFunc_bcopy:
      if (Src == 0)
        Dst = 1;
      break;
    // void __atomic_load(size_t, void *mptr, void *vptr, int): *mptr to *vptr.
    case LibFunc_atomic_load:
      if (Src == 1)
        Dst = 2;
      break;
    // void __atomic_store(size_t, void *mptr, void *vptr, int): *vptr to *mptr.
    case LibFunc_atomic_store:
      if (Src == 2)
        Dst = 1;
      break;
    default:
      break;
    }
  } else {
    // Not in the TLI table; the names are reserved to the implementation.
    // A prototype that does not match is not the libcall.
    const FunctionType *FT = F->getFunctionType();
    const auto PtrParams = [&](std::initializer_list<unsigned> Ps) {
      for (unsigned P : Ps)
        if (P >= FT->getNumParams() || !FT->getParamType(P)->isPointerTy())
          return false;
      return true;
    };
    // void __atomic_exchange(size_t, void *mptr, void *val, void *ret, int):
    // *mptr to *ret, then *val to *mptr.
    if (F->getName() == "__atomic_exchange" && !FT->isVarArg() &&
        FT->getNumParams() == 5 && PtrParams({1, 2, 3})) {
      if (Src == 1)
        Dst = 3;
      else if (Src == 2)
        Dst = 1;
    }
    // bool __atomic_compare_exchange(size_t, void *obj, void *expected,
    //                                void *desired, int, int): *desired to
    // *obj on success, *obj to *expected on failure.
    if (F->getName() == "__atomic_compare_exchange" && !FT->isVarArg() &&
        FT->getNumParams() == 6 && PtrParams({1, 2, 3})) {
      if (Src == 3)
        Dst = 1;
      else if (Src == 1)
        Dst = 2;
    }
  }
  if (Dst && *Dst >= Call.arg_size())
    return std::nullopt;
  return Dst;
}

/// Whether a library routine reads caller memory without sending any of its
/// bytes anywhere: a count, a comparison, a parsed number or a pointer into
/// the argument (returnsPointerIntoArg) is its only result.
static bool isPureReaderLibFunc(LibFunc Func) {
  switch (Func) {
  case LibFunc_strlen: case LibFunc_strnlen: case LibFunc_wcslen:
  case LibFunc_strlen_chk:
  case LibFunc_strcmp: case LibFunc_strncmp: case LibFunc_strcasecmp:
  case LibFunc_strncasecmp: case LibFunc_strcoll:
  case LibFunc_memcmp: case LibFunc_bcmp:
  case LibFunc_memchr: case LibFunc_memrchr: case LibFunc_strchr:
  case LibFunc_strrchr: case LibFunc_strstr: case LibFunc_strpbrk:
  case LibFunc_strspn: case LibFunc_strcspn:
  case LibFunc_atoi: case LibFunc_atol: case LibFunc_atoll: case LibFunc_atof:
  case LibFunc_strtol: case LibFunc_strtoll: case LibFunc_strtoul:
  case LibFunc_strtoull: case LibFunc_strtod: case LibFunc_strtof:
  case LibFunc_strtold:
    return true;
  default:
    return false;
  }
}

/// Whether operand \p ArgNo of \p Call may be sent somewhere this function
/// does not see: the bytes the callee reads through it, or, for a variadic
/// operand, its value. write(fd, &p, 8) hands p's contents to whoever reads
/// the pipe, and a thread that reads &l there writes l (shape 60); a %p
/// operand is sent as text and parsed back by another thread (shape 61). The
/// library tables speak of retention only -- write's buffer "does not escape"
/// and is readonly, printf's operands "do not escape" -- so nothing escaped.
/// Sending an object's contents is publishing what a load from it yields,
/// which escapes the object (see the MAY_ESCAPE case of compBBEscapeState),
/// so such an operand escapes. Fail-closed: every call may send what it reads
/// except
///   - a body in the module, which answers through its summary;
///   - an intrinsic (the memory intrinsics are modelled as copies);
///   - a call that can neither write memory, nor return a value, nor unwind;
///   - a pure reader (isPureReaderLibFunc);
/// and every operand may be read except one the callee cannot read, the
/// source or destination of a routine modelled as a copy (getLibCopyDest:
/// the source's bytes reach the destination only, and the pair is recorded
/// as aliasing), the object a library call hands back as its result
/// (getLibCallArgReturnedInto), a block being freed, and a scanf-family
/// variadic operand, which is written. The caller (getEscInfoCall) also
/// defers to a whole-program summary that lists the operand as not escaping:
/// it was computed from the callee's body under this rule.
/// A freed block is exempt on the library's contract. operator delete may be
/// replaced by the program (its name is not reserved, so A4 does not cover
/// it); a replacement that reads the block and sends its contents elsewhere
/// is outside the model, as it was before this rule: a block is not read
/// after it is freed (the no-use-after-free premise), and a deallocator that
/// publishes a dying block's pointees is taken as not to occur.
static bool mayPublishOperand(const CallBase &Call, unsigned ArgNo,
                              const TargetLibraryInfo &TLI) {
  if (isa<IntrinsicInst>(Call))
    return false;
  const Function *F = Call.getCalledFunction();
  if (isLocalAndExactFunc(F))
    return false;
  if (Call.onlyReadsMemory() && Call.doesNotThrow() &&
      Call.getType()->isVoidTy())
    return false;
  LibFunc Func;
  const bool IsLib =
      F && F->isDeclaration() && TLI.getLibFunc(*F, Func) && TLI.has(Func);
  if (IsLib && isPureReaderLibFunc(Func))
    return false;
  // A name TLI does not know that the library-facts table calls a pure reader
  // (TsanLibFacts.def): it reads caller buffers and sends none of their bytes.
  if (LibFunc Unknown; F && F->isDeclaration() &&
                      !TLI.getLibFunc(*F, Unknown) &&
                      tsanlib::has(*F, tsanlib::PureReader))
    return false;
  const Value *Arg = Call.getArgOperand(ArgNo);
  if (F && F->isVarArg() && ArgNo >= F->getFunctionType()->getNumParams()) {
    if (IsLib && (Func == LibFunc_scanf || Func == LibFunc_fscanf ||
                  Func == LibFunc_sscanf || Func == LibFunc_dunder_isoc99_scanf ||
                  Func == LibFunc_dunder_isoc99_sscanf))
      return false;
    return true;
  }
  if (Call.doesNotAccessMemory(ArgNo) || Call.onlyWritesMemory(ArgNo))
    return false;
  for (unsigned Src = 0, E = Call.arg_size(); Src != E; ++Src)
    if (const auto Dst = getLibCopyDest(Call, Src, TLI);
        Dst && (Src == ArgNo || *Dst == ArgNo))
      return false;
  if (EscapeAnalysisInfo::getLibCallArgReturnedInto(&Call, TLI) == Arg)
    return false;
  // getFreedOperand knows plain free only by its allockind attribute, which a
  // declaration need not carry.
  if (getFreedOperand(&Call, &TLI) == Arg ||
      (IsLib && ArgNo == 0 &&
       (Func == LibFunc_free || Func == LibFunc_vec_free)))
    return false;
  return true;
}

static bool isPointerArgument(const Value *V) {
  return isa<Argument>(V) && V->getType()->isPointerTy();
}

/// The loads whose bytes \p V carries, for a value that is not a pointer but
/// can hold a pointer's representation. By default: an integer or vector of
/// at least 64 bits, or an aggregate, loaded from memory directly or through
/// phi, select, freeze or bitcast -- an 8-byte memcpy lowered to
/// `store i64 (load i64 %src)` copies a pointer this way. With
/// -tsan-ea-integer-copies-escape (\p All): any value, of any width, computed
/// from loaded bytes by any instructions. Constants hold no local's address;
/// arguments and call results are the caller's and the callee's to answer for
/// (they see the value passed or returned). \p Complete turns false when the
/// slice is too large to follow; the caller must then assume anything.
static SmallVector<const LoadInst *, 2> carriedLoads(const Value *V, bool All,
                                                     bool &Complete) {
  SmallVector<const LoadInst *, 2> Loads;
  Complete = true;
  const Type *T = V->getType();
  if (T->isPointerTy())
    return Loads;
  if (!All && (T->isFPOrFPVectorTy() ||
               (!T->isAggregateType() &&
                T->getPrimitiveSizeInBits().getKnownMinValue() < 64)))
    return Loads;
  SmallPtrSet<const Value *, 8> Visited;
  SmallVector<const Value *, 8> Work{V};
  while (!Work.empty()) {
    const Value *W = Work.pop_back_val();
    if (!Visited.insert(W).second)
      continue;
    if (All && Visited.size() > 512) {
      Complete = false;
      return Loads;
    }
    if (const auto *LI = dyn_cast<LoadInst>(W)) {
      Loads.push_back(LI);
    } else if (const auto *PN = dyn_cast<PHINode>(W)) {
      for (const Value *In : PN->incoming_values())
        Work.push_back(In);
    } else if (const auto *SI = dyn_cast<SelectInst>(W)) {
      Work.push_back(SI->getTrueValue());
      Work.push_back(SI->getFalseValue());
    } else if (isa<FreezeInst>(W) || isa<BitCastInst>(W)) {
      Work.push_back(cast<Instruction>(W)->getOperand(0));
    } else if (All) {
      // Any other instruction but a call (an intrinsic computing a value --
      // bswap, a funnel shift -- is followed like arithmetic): follow its
      // non-pointer operands (a pointer operand's own bits are the pointer
      // rules' business -- a ptrtoint escapes its pointer).
      if (const auto *Inst = dyn_cast<Instruction>(W);
          Inst && (!isa<CallBase>(Inst) || isa<IntrinsicInst>(Inst)))
        for (const Value *Op : Inst->operands())
          if (!Op->getType()->isPointerTy() && isa<Instruction>(Op))
            Work.push_back(Op);
    }
  }
  return Loads;
}

//===----------------------------------------------------------------------===//
// Alias relation
//===----------------------------------------------------------------------===//

// The transfer's composite mutators -- checkAndUpdEscStatus, addPointsTo and
// addEscObj -- are written once, over the state type, and instantiated for
// EscapeState (a materialised state) and for StateView (a shared base plus
// the journal of one evaluation's effect on it; see below). They bottom out
// in getEscReason, forEachPointee, containsPointsToPair, getVersion,
// walkCache, addEscObjOrReason and addPointsToPair; only the last two mutate
// the state, and nothing else does.

/// If instruction creates an alias to the object which has escaped before
/// or escapes "by definition" (e.g. pointer function argument,
/// global pointer), then that's not just aliasing, but escaping as well
template <class StateT>
void EscapeAnalysisInfo::checkAndUpdEscStatusImpl(
    StateT &S, const ObjAndPath &Pointer, const ObjAndPath &Pointee,
    const EscapeAnalysisInfo *EAI, const Instruction *I) {
  LLVM_DEBUG(dbgs() << "\tcheckAndUpdEscStatus: " << *Pointer.Obj << " --> "
                    << *Pointee.Obj << "\n");
  // The pointer's memory may be shared for two reasons: it is external -- a
  // global, an argument, a call result -- or the analysis has already found
  // it escaped (published earlier in this function). Only the first was
  // consulted, so `store ptr %s, @sink; store ptr %x, ptr %s` left x local.
  // Either way the pointee escapes, and so does everything it points to.
  EscReasonTy PointerReason = EAI->getExtObjStatusIPA(Pointer.Obj);
  PointerReason |= S.getEscReason(Pointer);
  if (PointerReason.any()) {
    // A pointer that is external only because it is (or reaches) a pointer
    // argument carries the seed bit PTR_ARG_ALIASING and nothing else. A
    // pointee stored through it has escaped for real -- the caller's memory
    // now holds it -- but that seed bit alone is what the callers' summary
    // masks out (getArgEscBottomTopIPA), so a callee `*out = p` reported p
    // as not escaping, the caller never learned that its slot held the
    // local, and the local's accesses after the call were elided while a
    // thread wrote it through the published slot. Stored through external
    // memory is GPTR_ALIASING, which survives the mask.
    if (PointerReason.test(1)) // PTR_ARG_ALIASING
      PointerReason |= EscReasonTy(EscReasonBits::GPTR_ALIASING);
    S.addEscObj(Pointee, PointerReason, I);
  }

  // Assigning to structures
  if (const auto *Alloca = dyn_cast<AllocaInst>(Pointer.Obj);
      Alloca && Alloca->getAllocatedType()->isStructTy()) {
    if (const auto Reason = S.getEscReason(Pointee); Reason.any())
      S.addEscObjOrReason(Pointer, fullReason(Reason), I);

    if (const auto EscReason = EAI->getExtObjStatusIPA(Pointee.Obj);
        EscReason.any())
      S.addEscObjOrReason(Pointer, EscReason, I);
  }
}

void EscapeAnalysisInfo::EscapeState::checkAndUpdEscStatus(
    const ObjAndPath &Pointer, const ObjAndPath &Pointee,
    const EscapeAnalysisInfo *EAI, const Instruction *I) {
  checkAndUpdEscStatusImpl(*this, Pointer, Pointee, EAI, I);
}

void EscapeAnalysisInfo::EscapeState::forEachPointeeDo(
    const ObjAndPath &OAP,
    const std::function<void(const ObjAndPath &)> &Action) const {
  LLVM_DEBUG(dbgs() << "\t\t\tforEachPointeeDo: " << *OAP.Obj
                    << dbgPathToStr(OAP.Path) << "\n";);
  PointsTo.forEachPointee(OAP,
                          [&](const ObjAndPath &Pointee) { Action(Pointee); });
}

/// -tsan-ea-contents-escape: what \p Slot holds has escaped for \p Reason.
/// Everything recorded as held there escapes, with all it reaches, as a full
/// escape of the slot would have it; the slot itself is only marked
/// CONTENTS, which every propagation rule reads as escaped (a pointer stored
/// into it later escapes too) and the object-reach questions do not. A slot
/// that holds its own address has the pair recorded (addPointsToImpl), so it
/// is among what it holds and escapes in full.
template <class StateT>
static void contentsEscape(StateT &S, const ObjAndPath &Slot,
                           EscapeAnalysisInfo::EscReasonTy Reason,
                           const Instruction *I) {
  // An operand the walk could not resolve stands for anything, so what it
  // holds is anything too: a full escape, never CONTENTS (A33 H1).
  if (isa<UndefValue>(Slot.Obj)) {
    S.addEscObj(Slot, fullReason(Reason | EscapeAnalysisInfo::EscReasonTy(
                                              EscapeAnalysisInfo::OTHER)),
                I);
    return;
  }
  ++NumEAContentsMarks;
  S.addEscObjOrReason(
      Slot,
      EscapeAnalysisInfo::EscReasonTy(EscapeAnalysisInfo::EscReasonBits::CONTENTS),
      I);
  SmallVector<ObjAndPath, 4> Held;
  S.forEachPointee(Slot, [&](const ObjAndPath &P) { Held.push_back(P); });
  for (const ObjAndPath &P : Held)
    if (P.Obj)
      S.addEscObj(P, Reason, I);
}

/// Add the alias: Alias --> PointeeValue
template <class StateT>
void EscapeAnalysisInfo::addPointsToImpl(StateT &S, const UnderlObjTy &Pointer,
                                         const UnderlObjTy &Pointee,
                                         const EscapeAnalysisInfo *EAI,
                                         const Instruction *I) {
  assert(Pointer.Obj->getType()->isPointerTy() && "Alias must be a pointer\n");

  if (ClEAContentsEscape && Pointee.Obj) {
    // An object holding its own address (`n->self = n`, or an interior
    // pointer into itself): record the pair, so that publishing what it holds
    // publishes the object (contentsEscape).
    if (Pointer.Obj == Pointee.Obj && !Pointee.Loaded)
      S.addPointsToPair(Pointer, Pointee);
    // A loaded value stored through a pointer to shared memory -- external,
    // already escaped, or itself loaded (a store through a loaded pointer
    // writes wherever it points) -- publishes what its slot holds, not the
    // slot. Into memory not (yet) shared, the pair is recorded as before: the
    // slot escapes in full if that memory is published later.
    if (Pointee.Loaded) {
      EscReasonTy PointerReason = EAI->getExtObjStatusIPA(Pointer.Obj);
      PointerReason |= S.getEscReason(Pointer);
      if (Pointer.Loaded)
        PointerReason |= EscReasonTy(EscReasonBits::GPTR_ALIASING);
      if (PointerReason.any()) {
        if (PointerReason.test(1)) // PTR_ARG_ALIASING, as checkAndUpdEscStatus
          PointerReason |= EscReasonTy(EscReasonBits::GPTR_ALIASING);
        contentsEscape(S, Pointee, PointerReason, I);
        return;
      }
    }
  }

  if ((Pointer.Obj == Pointee.Obj) || (Pointee.Obj == nullptr) ||
      S.containsPointsToPair(Pointer, Pointee)) {
    // Nothing new to record, but the rules for loaded operands do not depend
    // on the pair being new (see addPointsToClosureImpl): `*a->p = a->q` has
    // both sides loaded out of one object, and a store through a loaded
    // pointer publishes what it stores, a stored loaded value its slot.
    if (Pointee.Obj && (Pointer.Loaded || Pointee.Loaded)) {
      S.checkAndUpdEscStatus(Pointer, Pointee, EAI, I);
      if (Pointer.Loaded)
        S.addEscObj(Pointee, EscReasonTy(EscReasonBits::GPTR_ALIASING), I);
    } else if (Pointer.Obj == Pointee.Obj) {
      // An object's own address stored into it (`n->self = n`) records no
      // pair. Through memory other code sees -- a callee's argument, a global,
      // an escaped object -- it still publishes the object: the caller may
      // load the field and hand the address on after a later access of its
      // own, which then races unreported (EA-P2).
      S.checkAndUpdEscStatus(Pointer, Pointee, EAI, I);
    }
    return;
  }

  // The objects Pointer is known to point to at Pointee's path, as the
  // closure goes: Pointer itself (the step to it would return at the first
  // test above), every object it adds, and every object it finds already
  // there. The closure is a depth-first walk from Pointee whose "visited"
  // mark is membership in Pointer's list, so every edge into a visited object
  // is a lookup that returns; over a clique of n objects that is n^2 lookups
  // per fresh pointer, of a three-level map. The set answers them instead.
  SmallPtrSet<const Value *, 16> Reached;
  Reached.insert(Pointer.Obj);
  addPointsToClosureImpl(S, Pointer, Pointee, EAI, I, Reached);
}

/// One step of the closure, for a pair that is not yet recorded: record it,
/// then Pointer -> every object Pointee reaches (each at Pointee's path), then
/// the escape checks for the pair -- in exactly this order, since the checks
/// read the escaped set the earlier steps wrote.
template <class StateT>
void EscapeAnalysisInfo::addPointsToClosureImpl(
    StateT &S, const UnderlObjTy &Pointer, const UnderlObjTy &Pointee,
    const EscapeAnalysisInfo *EAI, const Instruction *I,
    SmallPtrSetImpl<const Value *> &Reached) {
  assert(Pointer.Obj != Pointee.Obj && Pointee.Obj && "not a closure step");
  LLVM_DEBUG(dbgs() << "\taddPointsTo: " << *Pointer.Obj
                    << dbgPathToStr(Pointer.Path) << " --> " << *Pointee.Obj
                    << dbgPathToStr(Pointee.Path) << "\n");

  S.addPointsToPair(Pointer, Pointee);
  Reached.insert(Pointee.Obj);
  ++NumEAClosureSteps;

  // Considering transitivity: recursively add new alias to all existing aliases
  // of Pointee. Pointee's list is walked in place while the steps below add
  // to Pointer's list -- a different object's, by the assertion above -- so
  // nothing the walk holds moves under it (on a StateView the list walked is
  // the base's, never written, or the journal's, and the additions go to the
  // journal under Pointer's object).
  LLVM_DEBUG(dbgs() << "\t\t\tforEachPointeeDo: " << *Pointee.Obj
                    << dbgPathToStr(Pointee.Path) << "\n";);
  S.forEachPointee(Pointee, [&](const ObjAndPath &Ptee) {
    // Ptee inherits path of Pointee
    const UnderlObjTy Next{{Ptee.Obj, Pointee.Path}, false};
    if (!ClEAClosureCuts) {
      S.addPointsTo(Pointer, Next, EAI, I);
      return;
    }
    if (Next.Obj == nullptr)
      return;
    if (!Reached.insert(Next.Obj).second) {
      ++NumEAClosureSkipped;
      return;
    }
    if (S.containsPointsToPair(Pointer, Next))
      return; // recorded before this closure began; Reached remembers it
    addPointsToClosureImpl(S, Pointer, Next, EAI, I, Reached);
  });

  // A stored value that was itself loaded (Pointee.Loaded) is whatever its
  // slot held. What the slot is known to hold was linked above; what it may
  // hold unseen -- the caller's contents behind an argument, a callee's --
  // is published only by publishing the slot's object itself, which is what
  // this does when the destination is shared: `gp = *in` in a callee
  // escapes in, the callers' summary then says so, and the caller's local
  // whose address `*in` held escapes with it. Returning early here left it
  // local while a thread wrote it through gp.
  S.checkAndUpdEscStatus(Pointer, Pointee, EAI, I);

  // A store through a loaded pointer writes wherever that pointer points,
  // which this function does not know: the slot's recorded pointees are
  // only what it saw stored, and at -O1 and above one recorded pointee in
  // any field stands for every field (paths collapse to byte offsets), so
  // counting them could not tell a seen slot from an unseen one. The stored
  // object escapes (shape 35 made unconditional).
  if (Pointer.Loaded) {
    LLVM_DEBUG(dbgs() << "\t\t\tPointer loaded\n";);
    S.forEachPointeeDo(Pointer, [&](const ObjAndPath &Ptee) {
      S.checkAndUpdEscStatus(Ptee, Pointee, EAI, I);
    });
    S.addEscObj(Pointee, EscReasonTy(EscReasonBits::GPTR_ALIASING), I);
  }
}

void EscapeAnalysisInfo::EscapeState::addPointsTo(const UnderlObjTy &Pointer,
                                                  const UnderlObjTy &Pointee,
                                                  const EscapeAnalysisInfo *EAI,
                                                  const Instruction *I) {
  addPointsToImpl(*this, Pointer, Pointee, EAI, I);
}

//===----------------------------------------------------------------------===//
// PointsToRelTy
//===----------------------------------------------------------------------===//

/// Merge with other PointsToRel object (needed in basic data flow analysis)
void EscapeAnalysisInfo::PointsToRelTy::merge(const PointsToRelTy &Other) {
  for (const auto &[Pointer, PathToPointeeMap] : Other.PointsToMap)
    for (const auto &[Path, PointeeSet] : PathToPointeeMap)
      for (const ObjAndPath &Pointee : PointeeSet)
        addPointsToPair({Pointer, Path}, Pointee);
}

/// Add an points-to relation between two objects
bool EscapeAnalysisInfo::PointsToRelTy::addPointsToPair(
    const ObjAndPath &Pointer, const ObjAndPath &Pointee) {
  assert(!is_contained(IteratingObjs, Pointer.Obj) &&
         "adding to a pointee list that is being walked in place");
  if (!PointsToMap[Pointer.Obj][Pointer.Path].insert(Pointee).second)
    return false;
  ++NumPairs;
  return true;
}

/// Check whether points-to relation contains Pointer-Pointee pair
bool EscapeAnalysisInfo::PointsToRelTy::containsPointsToPair(
    const ObjAndPath &Pointer, const ObjAndPath &Pointee) const {
  const auto It = PointsToMap.find(Pointer.Obj);
  if (It == PointsToMap.end())
    return false;

  const auto It2 = It->second.find(Pointer.Path);
  if (It2 == It->second.end())
    return false;

  return It2->second.contains(Pointee);
}

/// Whether one field path covers the other: A is a prefix of B or B of A. The
/// empty path is the whole object and covers every field; an escaped field
/// covers the whole object, since an access to the whole touches that field.
/// Only incomparable paths -- two different fields -- are independent, and that
/// is the field-sensitivity the analysis claims.
static bool pathsOverlap(const FieldPathTy &A,
                         const FieldPathTy &B) {
  const size_t N = std::min(A.size(), B.size());
  return std::equal(A.begin(), A.begin() + N, B.begin());
}

void EscapeAnalysisInfo::PointsToRelTy::collectPointees(
    const ObjAndPath &Pointer, PointeeListTy &Out) const {
  const auto It = PointsToMap.find(Pointer.Obj);
  if (It == PointsToMap.end())
    return;

  // Pointees recorded under every path that overlaps the query's: the whole
  // object's pointees cover every field, a field's cover the whole object,
  // and two different fields are independent -- the same lattice the escaped
  // set uses.
  for (const auto &[Path, Pointees] : It->second)
    if (pathsOverlap(Path, Pointer.Path))
      Out.insert(Pointees.begin(), Pointees.end());
}

/// The stored lists of \p PathToPointee (a PointsToRelTy::PathToPointeeMap)
/// whose path overlaps \p Path: how many, and the last of them.
template <class PathToPointeeMapT, class PointeeListT>
static unsigned countOverlappingLists(const PathToPointeeMapT &PathToPointee,
                                      const FieldPathTy &Path,
                                      const PointeeListT *&Only) {
  unsigned NumMatching = 0;
  for (const auto &[StoredPath, Pointees] : PathToPointee)
    if (pathsOverlap(StoredPath, Path)) {
      ++NumMatching;
      Only = &Pointees;
    }
  return NumMatching;
}

void EscapeAnalysisInfo::PointsToRelTy::walkList(
    const Value *Obj, const PointeeListTy &List,
    function_ref<void(const ObjAndPath &)> Action) const {
  if (List.empty())
    return;
  IteratingObjs.push_back(Obj);
  for (const ObjAndPath &Pointee : List)
    Action(Pointee);
  IteratingObjs.pop_back();
}

void EscapeAnalysisInfo::PointsToRelTy::forEachPointee(
    const ObjAndPath &Pointer,
    function_ref<void(const ObjAndPath &)> Action) const {
  const auto It = PointsToMap.find(Pointer.Obj);
  if (It == PointsToMap.end())
    return;

  // Pointees recorded under every path that overlaps the query's (see
  // collectPointees).
  const auto &PathToPointee = It->second;
  const PointeeListTy *Only = nullptr;
  const unsigned NumMatching =
      countOverlappingLists(PathToPointee, Pointer.Path, Only);
  if (NumMatching == 0)
    return;

  // One list matches (an object with a single stored path -- almost every
  // one): walk it where it is. This used to copy it into a fresh set, an
  // allocation per element, on every query; the copy of a list with one
  // source has the source's order (a SmallSet keeps insertion order up to
  // four elements and is sorted beyond, and a copy passes through the same
  // states), so the walk sees what it always saw.
  if (NumMatching == 1 && ClEAPointeeViews) {
    ++NumEAPointeeViews;
    walkList(Pointer.Obj, *Only, Action);
    return;
  }

  // Several lists overlap the query (a whole-object query on an object with
  // field entries, or a field query with a whole-object entry beside it):
  // their union, built exactly as before, so the walk's order is the old one.
  ++NumEAPointeeSnapshots;
  PointeeListTy Union;
  collectPointees(Pointer, Union);
  for (const ObjAndPath &Pointee : Union)
    Action(Pointee);
}

/// We need it to check if something changed in the data-flow analysis
bool EscapeAnalysisInfo::PointsToRelTy::operator==(
    const PointsToRelTy &Other) const {
  if (this == &Other)
    return true;
  return PointsToMap == Other.PointsToMap;
}

/// Print alias relation
void EscapeAnalysisInfo::PointsToRelTy::print(raw_ostream &OS) const {
  OS << "Alias relations:\n";
  for (const auto &[PointerObj, PathToPointee] : PointsToMap) {
    for (const auto &[Path, Pointees] : PathToPointee) {
      OS << "\tAlias: " << *PointerObj << dbgPathToStr(Path) << "\n";
      for (const auto &[PointeeObj, Path] : Pointees)
        OS << "\t\t\t --> " << *PointeeObj << dbgPathToStr(Path) << "\n";
    }
  }
  OS << "\n";
}

//===----------------------------------------------------------------------===//
// EscapeState
//===----------------------------------------------------------------------===//

EscapeAnalysisInfo::EscReasonTy
EscapeAnalysisInfo::EscapeState::getEscReason(const ObjAndPath &OAP) const {
  // Every recorded escape of this object whose path overlaps the query. The
  // lookup used to be an exact match on (object, path): an object escaped as
  // a whole -- {s,[]}, e.g. passed to a call -- did not cover a later access
  // to one of its fields, {s,[1]}, and the field write was elided.
  EscReasonTy Reason;
  for (auto It = EscapedObjs.lower_bound({OAP.Obj, EmptyFieldPath});
       It != EscapedObjs.end() && It->first.Obj == OAP.Obj; ++It)
    if (pathsOverlap(It->first.Path, OAP.Path))
      Reason |= It->second;
  return Reason;
}

bool EscapeAnalysisInfo::EscapeState::operator==(const EscapeState &ES) const {
  if (this == &ES)
    return true;
  return ((PointsTo == ES.PointsTo) && (EscapedObjs == ES.EscapedObjs));
}

/// -debug-only=ea-escaping-callees: the callee an object was passed to.
static void debugPrintEscapingCallee(const Instruction *I,
                                     EscapeAnalysisInfo::EscReasonTy EscReason) {
  DEBUG_WITH_TYPE(PRINT_ESCAPING_CALLEES,
    if (I && (EscReason == EscapeAnalysisInfo::PASSING_TO_CALL)) {
      // Print callee function, possible leads to escaping passed arguments
      if (const auto *CB = dyn_cast<CallBase>(I)) {
        if (CB->hasName(); const auto *Callee = CB->getCalledFunction()) {
          EscapeAnalysisGlobalInfo::EscFuncsFile
              << "Callee Function: " << Callee->getName().str() << "\n";

          if (const auto &DebugLoc = I->getDebugLoc())
            EscapeAnalysisGlobalInfo::EscFuncsFile
                << "Source Line: " << DebugLoc.getLine() << "\n";
        }
      }
    });
  (void)I;
  (void)EscReason;
}

void EscapeAnalysisInfo::EscapeState::addEscObjOrReason(const ObjAndPath &OAP,
                                                        EscReasonTy EscReason,
                                                        const Instruction *I) {
  LLVM_DEBUG(dbgs() << "\t\t\t\taddEscapeObjOrReason: " << dbgObjToStr(OAP.Obj)
                    << dbgPathToStr(OAP.Path) << "\n\t\t\t\tNew EscReason: ";
             printEscReason(EscReason););

  assert(!isContentsOnTop(OAP, EscReason) && "CONTENTS recorded on Top");
  if (const auto EscObjIt = EscapedObjs.find(OAP);
      EscObjIt != EscapedObjs.end()) {
    // Object is already escaped - add the escape reason
    EscObjIt->second |= EscReason;
  } else {
    // If object escapes by empty path, then it escapes by all paths
    // 1. If the object has already escaped by EmptyFieldPath, do nothing --
    // unless that entry is CONTENTS alone, which reaches no field, and this
    // one does (A33 H2).
    if (const auto W = EscapedObjs.find({OAP.Obj, EmptyFieldPath});
        W != EscapedObjs.end() &&
        (reachesObject(W->second) || !reachesObject(EscReason)))
      return;

    // 2. If EmptyFieldPath is the new (current) path, then leave only it.
    // The map is ordered by (object, path) and the empty path is the least
    // path, so an object's entries are contiguous from lower_bound of its
    // empty path; the whole-map scan this used to be was quadratic on a
    // function with thousands of objects. A CONTENTS-only whole entry erases
    // nothing: it goes beside the field entries, which getEscReason ORs.
    if (OAP.Path == EmptyFieldPath && !reachesObject(EscReason) &&
        EscapedObjs.lower_bound({OAP.Obj, EmptyFieldPath}) != EscapedObjs.end() &&
        EscapedObjs.lower_bound({OAP.Obj, EmptyFieldPath})->first.Obj == OAP.Obj)
      ++NumEAContentsBesideFields;
    if (OAP.Path == EmptyFieldPath && reachesObject(EscReason)) {
      auto It = EscapedObjs.lower_bound({OAP.Obj, EmptyFieldPath});
      while (It != EscapedObjs.end() && It->first.Obj == OAP.Obj)
        It = EscapedObjs.erase(It);
    }
    // Object has not escaped before - add it
    EscapedObjs.insert({OAP, EscReason});
    debugPrintEscapingCallee(I, EscReason);
  }
}

template <class StateT>
void EscapeAnalysisInfo::addEscObjImpl(StateT &S, const ObjAndPath &EscObj,
                                       const EscReasonTy EscReasonIn,
                                       const Instruction *I) {
  LLVM_DEBUG(dbgs() << "\t\taddEscObj: " << dbgObjToStr(EscObj.Obj) << "\n");
  // A full escape: everything it marks escapes itself (see fullReason).
  const EscReasonTy EscReason = fullReason(EscReasonIn);
  SmallVector<ObjAndPath> WorkList;

  // The walk marks everything reachable from EscObj with EscReason. Once a
  // node has been marked with a set of bits, marking it with a subset again
  // is a no-op for good: addEscObjOrReason only ever adds bits to an entry
  // (a field entry it erases is one a whole-object entry then answers for,
  // and that is never erased), and merges -- which do insert beside a
  // whole-object entry -- drop the cache. Pairs are only ever added, so at
  // an unchanged version a node's reach is what it was. Hence: a node that a
  // walk at this version already marked with these bits, together with all
  // it reaches, can be left with everything below it. Without this, the
  // closure of a pointer that is itself escaped ran one full walk per object
  // it reached, each over the same clique: cubic per pointer. On a StateView
  // the version counts the base's pairs and the journal's together, and the
  // cache lives in the view, so it spans exactly one transfer.
  const unsigned Version = S.getVersion();

  if (!ClEAClosureCuts) {
    // The old walk: a node is marked when popped, so it is pushed once per
    // node that points to it -- over a clique, as many times as there are
    // nodes -- and processed at its last push.
    SmallSet<ObjAndPath, 4> Visited;
    WorkList.push_back(EscObj);
    while (!WorkList.empty()) {
      const ObjAndPath Curr = WorkList.pop_back_val();
      if (!Visited.insert(Curr).second)
        continue;
      ++NumEAEscWalkNodes;
      S.addEscObjOrReason(Curr, EscReason, I);
      S.forEachPointee(Curr, [&](const ObjAndPath &OAP) {
        if (!Visited.contains(OAP))
          WorkList.push_back(OAP);
      });
    }
    return;
  }

  // A node is marked when pushed, so it is pushed once and the walk is
  // linear in the edges it examines. The nodes are then processed in a
  // different order than the old walk's, which is not observable: the calls
  // of one walk all carry the same bits, and two such calls commute --
  // addEscObjOrReason's outcome for an object is "the whole-object entry
  // with the union of the bits given to it, if there was one, else the
  // field entries with theirs" whichever comes first -- and nothing reads
  // the escaped set between them.
  WalkCacheTy &WalkedClosure = S.walkCache();
  DenseSet<ObjAndPath> Pushed;
  WorkList.push_back(EscObj);
  Pushed.insert(EscObj);

  while (!WorkList.empty()) {
    const ObjAndPath Curr = WorkList.pop_back_val();

    if (const auto WIt = WalkedClosure.find(Curr);
        WIt != WalkedClosure.end() && WIt->second.first == Version &&
        (WIt->second.second & EscReason) == EscReason) {
      ++NumEAEscWalkPruned;
      continue;
    }
    ++NumEAEscWalkNodes;

    S.addEscObjOrReason(Curr, EscReason, I);

    S.forEachPointee(Curr, [&](const ObjAndPath &OAP) {
      if (Pushed.insert(OAP).second)
        WorkList.push_back(OAP);
    });
  }

  // Every node the walk reached leads only to nodes it reached, each of
  // them processed or pruned, and all of those now carry EscReason.
  for (const ObjAndPath &Node : Pushed) {
    auto &Entry = WalkedClosure[Node];
    if (Entry.first != Version)
      Entry = {Version, EscReason};
    else
      Entry.second |= EscReason;
  }
}

void EscapeAnalysisInfo::EscapeState::addEscObj(const ObjAndPath &EscObj,
                                                const EscReasonTy EscReason,
                                                const Instruction *I) {
  addEscObjImpl(*this, EscObj, EscReason, I);
}

void EscapeAnalysisInfo::EscapeState::mergeEscapedObjects(
    const EscapedObjectsTy &Other) {
  // Here we don't need to look through aliases, because if some object
  // has been added to EscapedObjects, then all it's aliases
  // have been added too
  // Both maps are ordered the same way: walk them together, inserting with
  // a hint, so a merge is linear in the two sizes rather than n log n.
  auto Hint = EscapedObjs.begin();
  for (const auto &[Obj, EscReason] : Other) {
    Hint = EscapedObjs.lower_bound(Obj);
    if (Hint != EscapedObjs.end() && !(Obj < Hint->first))
      // Object exists, merge EscReason masks
      Hint->second |= EscReason;
    else
      // Object not exists, add it to the list with a reason
      Hint = EscapedObjs.emplace_hint(Hint, Obj, EscReason);
  }
}

void EscapeAnalysisInfo::EscapeState::applyJournal(const StateJournal &J) {
  for (const ObjAndPath &OAP : J.Erased)
    EscapedObjs.erase(OAP);
  for (const auto &[OAP, Reason] : J.Set)
    EscapedObjs.insert_or_assign(OAP, Reason);
  PointsTo.merge(J.AddedPT);
  // Entries came and went without the walks' rule: what they recorded no
  // longer holds (the cache is empty here in practice -- a state is replayed
  // on outside a transfer).
  WalkedClosure.clear();
}

void EscapeAnalysisInfo::StateJournal::fold(const EscapeState &Base,
                                            const ObjAndPath &OAP,
                                            EscReasonTy Reason) {
  const auto &BaseObjs = Base.getEscObjs();
  if (const auto It = Set.find(OAP); It != Set.end()) {
    It->second |= Reason;
    // Back to the base's own value: not an entry of the journal.
    if (const auto BIt = BaseObjs.find(OAP);
        BIt != BaseObjs.end() && BIt->second == It->second)
      Set.erase(It);
    return;
  }
  if (!Erased.empty() && Erased.erase(OAP)) {
    // A base entry every predecessor on the base excluded: this value
    // replaces the base's.
    if (BaseObjs.find(OAP)->second != Reason)
      Set.emplace(OAP, Reason);
    return;
  }
  if (const auto BIt = BaseObjs.find(OAP); BIt != BaseObjs.end()) {
    if (const auto Grown = BIt->second | Reason; Grown != BIt->second)
      Set.emplace(OAP, Grown);
    return;
  }
  Set.emplace(OAP, Reason);
  ++NumNewKeys;
}

//===----------------------------------------------------------------------===//
// StateJournal, BlockState, StateView
//===----------------------------------------------------------------------===//

std::optional<EscapeAnalysisInfo::EscReasonTy>
EscapeAnalysisInfo::StateJournal::find(const EscapeState &Base,
                                       const ObjAndPath &OAP) const {
  if (const auto It = Set.find(OAP); It != Set.end())
    return It->second;
  if (!Erased.empty() && Erased.count(OAP))
    return std::nullopt;
  const auto &BaseObjs = Base.getEscObjs();
  if (const auto It = BaseObjs.find(OAP); It != BaseObjs.end())
    return It->second;
  return std::nullopt;
}

EscapeAnalysisInfo::EscReasonTy
EscapeAnalysisInfo::StateJournal::getEscReason(const EscapeState &Base,
                                               const ObjAndPath &OAP) const {
  // EscapeState::getEscReason over the materialised state: every entry of
  // the object whose path overlaps the query, OR'd; a base entry the journal
  // erased or replaced is left out.
  EscReasonTy Reason;
  const auto &BaseObjs = Base.getEscObjs();
  for (auto It = BaseObjs.lower_bound({OAP.Obj, EmptyFieldPath});
       It != BaseObjs.end() && It->first.Obj == OAP.Obj; ++It)
    if (pathsOverlap(It->first.Path, OAP.Path) &&
        (Erased.empty() || !Erased.count(It->first)) &&
        (Set.empty() || !Set.count(It->first)))
      Reason |= It->second;
  for (auto It = Set.lower_bound({OAP.Obj, EmptyFieldPath});
       It != Set.end() && It->first.Obj == OAP.Obj; ++It)
    if (pathsOverlap(It->first.Path, OAP.Path))
      Reason |= It->second;
  return Reason;
}

void EscapeAnalysisInfo::StateJournal::collectPointees(
    const EscapeState &Base, const ObjAndPath &Pointer,
    PointsToRelTy::PointeeListTy &Out) const {
  // Path by path in path order, the base's pointees before the journal's
  // under each: the order the materialised state lists them in (a small
  // SmallSet iterates in insertion order, and the transfer visits pointees
  // in the order it is given them).
  const auto *BM = Base.getPointsTo().pathMap(Pointer.Obj);
  const auto *JM = AddedPT.pathMap(Pointer.Obj);
  if (!JM) {
    if (BM)
      Base.getPointsTo().collectPointees(Pointer, Out);
    return;
  }
  if (!BM) {
    AddedPT.collectPointees(Pointer, Out);
    return;
  }
  auto BI = BM->begin(), BE = BM->end(), JI = JM->begin(), JE = JM->end();
  while (BI != BE || JI != JE) {
    if (JI == JE || (BI != BE && BI->first < JI->first)) {
      if (pathsOverlap(BI->first, Pointer.Path))
        Out.insert(BI->second.begin(), BI->second.end());
      ++BI;
    } else if (BI == BE || JI->first < BI->first) {
      if (pathsOverlap(JI->first, Pointer.Path))
        Out.insert(JI->second.begin(), JI->second.end());
      ++JI;
    } else {
      if (pathsOverlap(BI->first, Pointer.Path)) {
        Out.insert(BI->second.begin(), BI->second.end());
        Out.insert(JI->second.begin(), JI->second.end());
      }
      ++BI;
      ++JI;
    }
  }
}

EscapeAnalysisInfo::StateJournal::Cursor::Cursor(const EscapeState &Base,
                                                 const StateJournal &J)
    : BI(Base.getEscObjs().begin()), BE(Base.getEscObjs().end()),
      SI(J.Set.begin()), SE(J.Set.end()),
      Erased(J.Erased.empty() ? nullptr : &J.Erased) {}

const EscapeAnalysisInfo::EscapedObjectsTy::value_type *
EscapeAnalysisInfo::StateJournal::Cursor::next() {
  while (BI != BE || SI != SE) {
    if (SI == SE || (BI != BE && BI->first < SI->first)) {
      const auto *E = &*BI++;
      if (Erased && Erased->count(E->first))
        continue;
      return E;
    }
    if (BI == BE || SI->first < BI->first)
      return &*SI++;
    // The same key in both: the journal's value.
    ++BI;
    return &*SI++;
  }
  return nullptr;
}

void EscapeAnalysisInfo::forEachPointeeOver(
    const EscapeState &Base, const StateJournal &J, const ObjAndPath &Pointer,
    function_ref<void(const ObjAndPath &)> Action) {
  const PointsToRelTy &BasePT = Base.getPointsTo();
  const auto *BM = BasePT.pathMap(Pointer.Obj);
  const auto *JM = J.AddedPT.pathMap(Pointer.Obj);
  // Only one of the two relations knows the object: its own rule applies
  // (one overlapping list in place, several as their union), and its order
  // is the materialised state's -- StateJournal::collectPointees inserts
  // exactly that relation's overlapping lists, in path order.
  if (!JM) {
    if (BM)
      BasePT.forEachPointee(Pointer, Action);
    return;
  }
  if (!BM) {
    J.AddedPT.forEachPointee(Pointer, Action);
    return;
  }
  // Both know the object. Exactly one stored list, of either, overlapping
  // the query is walked in place: the materialised list would be a copy of
  // it (the journal's pairs are not in the base, so under one path the
  // materialised list is the base's list with the journal's appended --
  // here one of the two is empty). Two or more lists -- the same path in
  // both, or a whole-object list beside a field list -- are the union in
  // the materialised state's order, built as collectPointees builds it.
  if (ClEAPointeeViews) {
    const PointsToRelTy *Owner = nullptr;
    const PointsToRelTy::PointeeListTy *Only = nullptr;
    unsigned NumMatching = countOverlappingLists(*BM, Pointer.Path, Only);
    if (NumMatching)
      Owner = &BasePT;
    if (const unsigned InJournal =
            countOverlappingLists(*JM, Pointer.Path, Only)) {
      NumMatching += InJournal;
      Owner = &J.AddedPT;
    }
    if (NumMatching == 0)
      return;
    if (NumMatching == 1) {
      ++NumEAPointeeViews;
      Owner->walkList(Pointer.Obj, *Only, Action);
      return;
    }
  }
  ++NumEAPointeeSnapshots;
  PointsToRelTy::PointeeListTy Union;
  J.collectPointees(Base, Pointer, Union);
  for (const ObjAndPath &Pointee : Union)
    Action(Pointee);
}

void EscapeAnalysisInfo::BlockState::forEachPointeeDo(
    const ObjAndPath &OAP,
    const std::function<void(const ObjAndPath &)> &Action) const {
  LLVM_DEBUG(dbgs() << "\t\t\tforEachPointeeDo: " << *OAP.Obj
                    << dbgPathToStr(OAP.Path) << "\n";);
  forEachPointeeOver(*Base, Journal, OAP,
                     [&](const ObjAndPath &Pointee) { Action(Pointee); });
}

void EscapeAnalysisInfo::BlockState::forEachEscObj(
    function_ref<void(const ObjAndPath &, EscReasonTy)> F) const {
  StateJournal::Cursor C(*Base, Journal);
  while (const auto *E = C.next())
    F(E->first, E->second);
}

bool EscapeAnalysisInfo::BlockState::sameStateAs(const BlockState &O) const {
  // On one base the journals are canonical: equal iff the states are.
  if (Base == O.Base)
    return Journal == O.Journal;
  if (numEscObjs() != O.numEscObjs())
    return false;
  StateJournal::Cursor A(*Base, Journal), B(*O.Base, O.Journal);
  for (;;) {
    const auto *EA = A.next();
    const auto *EB = B.next();
    if (!EA || !EB) {
      if (EA || EB)
        return false;
      break;
    }
    if (!(EA->first == EB->first) || EA->second != EB->second)
      return false;
  }
  // Points-to: a journal's pairs are not in its base, so the sizes add, and
  // equal sizes with one-way containment is equality.
  const PointsToRelTy &PA = Base->getPointsTo(), &PB = O.Base->getPointsTo();
  if (PA.size() + Journal.AddedPT.size() != PB.size() + O.Journal.AddedPT.size())
    return false;
  bool AllIn = true;
  auto InO = [&](const ObjAndPath &Pointer, const ObjAndPath &Pointee) {
    if (AllIn && !PB.containsPointsToPair(Pointer, Pointee) &&
        !O.Journal.AddedPT.containsPointsToPair(Pointer, Pointee))
      AllIn = false;
  };
  PA.forEachPair(InO);
  if (AllIn)
    Journal.AddedPT.forEachPair(InO);
  return AllIn;
}

/// The state a block's transfer runs on inside the fixpoint: the block's
/// base, shared and never written, and the journal that records this
/// evaluation's effect on it. Reads answer what the materialised state would;
/// writes go to the journal and keep it canonical (StateJournal).
class EscapeAnalysisInfo::StateView {
  const EscapeState &Base;
  StateJournal &J;
  /// The walk cache of this transfer (WalkCacheTy): the view is made for
  /// one evaluation and goes with it.
  WalkCacheTy WalkedClosure;

public:
  StateView(const EscapeState &Base, StateJournal &J) : Base(Base), J(J) {}

  EscReasonTy getEscReason(const ObjAndPath &OAP) const {
    return J.getEscReason(Base, OAP);
  }
  void forEachPointee(const ObjAndPath &Pointer,
                      function_ref<void(const ObjAndPath &)> Action) const {
    forEachPointeeOver(Base, J, Pointer, Action);
  }
  bool containsPointsToPair(const ObjAndPath &Pointer,
                            const ObjAndPath &Pointee) const {
    return Base.containsPointsToPair(Pointer, Pointee) ||
           J.AddedPT.containsPointsToPair(Pointer, Pointee);
  }
  void addPointsToPair(const ObjAndPath &Pointer, const ObjAndPath &Pointee) {
    if (!Base.containsPointsToPair(Pointer, Pointee))
      J.AddedPT.addPointsToPair(Pointer, Pointee);
  }
  /// The pairs the view sees: the base's and the journal's (the journal
  /// holds only pairs the base lacks, so the count is their sum). The base
  /// never changes under a view and the journal only gains pairs, so the
  /// version grows with the relation exactly as EscapeState's does.
  unsigned getVersion() const {
    return Base.getPointsTo().getVersion() + J.AddedPT.getVersion();
  }
  WalkCacheTy &walkCache() { return WalkedClosure; }
  void forgetWalks() { WalkCacheTy().swap(WalkedClosure); }
  void addEscObjOrReason(const ObjAndPath &OAP, EscReasonTy EscReason,
                         const Instruction *I);

  void addEscObj(const ObjAndPath &EscObj, EscReasonTy EscReason,
                 const Instruction *I) {
    addEscObjImpl(*this, EscObj, EscReason, I);
  }
  void addPointsTo(const UnderlObjTy &Pointer, const UnderlObjTy &Pointee,
                   const EscapeAnalysisInfo *EAI, const Instruction *I) {
    addPointsToImpl(*this, Pointer, Pointee, EAI, I);
  }
  void checkAndUpdEscStatus(const ObjAndPath &Pointer,
                            const ObjAndPath &Pointee,
                            const EscapeAnalysisInfo *EAI,
                            const Instruction *I) {
    checkAndUpdEscStatusImpl(*this, Pointer, Pointee, EAI, I);
  }
  void forEachPointeeDo(
      const ObjAndPath &OAP,
      const std::function<void(const ObjAndPath &)> &Action) const {
    LLVM_DEBUG(dbgs() << "\t\t\tforEachPointeeDo: " << *OAP.Obj
                      << dbgPathToStr(OAP.Path) << "\n";);
    forEachPointeeOver(Base, J, OAP,
                       [&](const ObjAndPath &Pointee) { Action(Pointee); });
  }
};

/// EscapeState::addEscObjOrReason, step for step, over the view.
void EscapeAnalysisInfo::StateView::addEscObjOrReason(const ObjAndPath &OAP,
                                                      EscReasonTy EscReason,
                                                      const Instruction *I) {
  assert(!isContentsOnTop(OAP, EscReason) && "CONTENTS recorded on Top");
  LLVM_DEBUG(dbgs() << "\t\t\t\taddEscapeObjOrReason: " << dbgObjToStr(OAP.Obj)
                    << dbgPathToStr(OAP.Path) << "\n\t\t\t\tNew EscReason: ";
             printEscReason(EscReason););

  const auto &BaseObjs = Base.getEscObjs();
  if (const auto It = J.Set.find(OAP); It != J.Set.end()) {
    // Object is already escaped - add the escape reason. A base entry a
    // join had set below the base's value may grow back to it: then it is
    // the base's entry again, and the journal stays canonical.
    It->second |= EscReason;
    if (const auto BIt = BaseObjs.find(OAP);
        BIt != BaseObjs.end() && BIt->second == It->second)
      J.Set.erase(It);
    return;
  }
  const bool WasErased = !J.Erased.empty() && J.Erased.count(OAP);
  if (!WasErased)
    if (const auto BIt = BaseObjs.find(OAP); BIt != BaseObjs.end()) {
      // Already escaped in the base: recorded only if the reason grows, so
      // that the journal stays canonical.
      if (const auto Grown = BIt->second | EscReason; Grown != BIt->second)
        J.Set.emplace(OAP, Grown);
      return;
    }

  // If object escapes by empty path, then it escapes by all paths
  // 1. If the object has already escaped by EmptyFieldPath, do nothing --
  // unless that entry is CONTENTS alone and this one reaches (A33 H2).
  if (const auto W = J.find(Base, {OAP.Obj, EmptyFieldPath});
      W && (reachesObject(*W) || !reachesObject(EscReason)))
    return;

  // 2. If EmptyFieldPath is the new (current) path, then leave only it: the
  // base's entries of the object are recorded erased, the journal's own are
  // dropped. A CONTENTS-only whole entry erases nothing (see EscapeState).
  if (OAP.Path == EmptyFieldPath && reachesObject(EscReason)) {
    for (auto It = BaseObjs.lower_bound({OAP.Obj, EmptyFieldPath});
         It != BaseObjs.end() && It->first.Obj == OAP.Obj; ++It)
      J.Erased.insert(It->first);
    for (auto It = J.Set.lower_bound({OAP.Obj, EmptyFieldPath});
         It != J.Set.end() && It->first.Obj == OAP.Obj;) {
      if (!BaseObjs.count(It->first))
        --J.NumNewKeys;
      It = J.Set.erase(It);
    }
  }
  // Object has not escaped before - add it (a base entry can only be absent
  // because it was erased: it comes back with this reason alone)
  if (const auto BIt = BaseObjs.find(OAP); BIt != BaseObjs.end()) {
    J.Erased.erase(OAP);
    if (BIt->second != EscReason)
      J.Set.emplace(OAP, EscReason);
  } else {
    ++J.NumNewKeys;
    J.Set.emplace(OAP, EscReason);
  }
  debugPrintEscapingCallee(I, EscReason);
}

EscapeAnalysisInfo::EscReasonTy
EscapeAnalysisInfo::getArgEscBottomTopIPA(const unsigned ArgNo,
                                          const Function *Func) const {
  if (const auto It = IPABottomTopInfo->find(Func);
      It != IPABottomTopInfo->end()) {
    return It->second.ArgEscapes[ArgNo] &
           EscReasonTy(~EscReasonBits::PTR_ARG_ALIASING);
  }
  return EscReasonBits::PTR_ARG_ALIASING;
}

EscapeAnalysisInfo::EscReasonTy
EscapeAnalysisInfo::getArgEscTopDownIPA(unsigned ArgNo,
                                        const Function *Func) const {
  if (const auto It = IPATopDownInfo->find(Func); It != IPATopDownInfo->end()) {
    if (It->second[ArgNo] & ArgTDEscaped)
      return EscReasonBits::PTR_ARG_ALIASING;
    // A caller publishes what its object holds: the argument is CONTENTS
    // here too, so a pointer stored through it escapes (EA-P1 under
    // -tsan-ea-contents-escape: make(&slot); g = slot).
    //
    // Premise (audit A33c M-c1): the queries short-circuit on this external
    // status (isEscapedForBBImpl, isEscapedInFuncIPA) and never look at the
    // state, so a full escape of the parameter inside this function would be
    // hidden. That is sound because the bottom-up summary, which treats the
    // parameter as external, reports every such escape with a reaching bit,
    // and a caller that sees one gets ArgTDEscaped, not ArgTDContents. Checked
    // here rather than assumed: a summary that reaches makes the parameter
    // escaped (and counts it), so a future top-down-only rule fails closed.
    if (It->second[ArgNo] & ArgTDContents) {
      if (!IPABottomTopInfo || !IPABottomTopInfo->count(Func) ||
          reachesObject(getArgEscBottomTopIPA(ArgNo, Func))) {
        NumEATopDownContentsFallback++;
        return EscReasonBits::PTR_ARG_ALIASING;
      }
      return EscReasonBits::CONTENTS;
    }
    return 0;
  }
  return EscReasonBits::PTR_ARG_ALIASING;
}

bool EscapeAnalysisInfo::isNonConstGV(const Value *V) {
  if (const auto *GV = dyn_cast<GlobalVariable>(V))
    return !GV->isConstant();
  return false;
}

EscapeAnalysisInfo::EscReasonTy
EscapeAnalysisInfo::getExtObjStatus(const Value *V) {
  if (const auto *CI = dyn_cast<CallBase>(V);
      CI && CI->getFunctionType()->getReturnType()->isPointerTy()) {
    return EscReasonBits::ESCAPED_CALL;
  }

  if (isNonConstGV(V))
    return EscReasonBits::GPTR_ALIASING;

  if (isPointerArgument(V))
    return EscReasonBits::PTR_ARG_ALIASING;

  return 0;
}

static bool getIPAFuncRetEscStatus(
    std::shared_ptr<EscapeAnalysisInfo::IPABottomTopMap> IPABottomTopEscInfo,
    const Function *F) {
  if (const auto IPAEscInfoIt = IPABottomTopEscInfo->find(F);
      IPAEscInfoIt != IPABottomTopEscInfo->end()) {
    LLVM_DEBUG(dbgs() << "\tCall " << F->getName() << " returns escaped "
                      << IPAEscInfoIt->second.IsRetEscape << "\n";);
    return IPAEscInfoIt->second.IsRetEscape;
  }
  return false;
}

/// True when \p F is a library function TargetLibraryInfo knows, by
/// prototype and as available on the target, whose return value is fresh
/// memory. A name alone proves nothing: a program's own "malloc" with a
/// different signature is not the allocator.
static bool isCallNotReturnEscaped(const Function &F,
                                   const TargetLibraryInfo &TLI) {
  LibFunc Func;
  return TLI.getLibFunc(F, Func) && TLI.has(Func) &&
         !TLI.isReturnValueEscaping(Func);
}

const Value *
EscapeAnalysisInfo::getLibCallArgReturnedInto(const CallBase *Call,
                                              const TargetLibraryInfo &TLI) {
  const Function *Callee = Call->getCalledFunction();
  // A name vouches only for a declaration: a program's own definition under a
  // library name -- a static strchr returning a global buffer, legal without
  // <string.h> -- is judged by its body (EA's twin of shape 40).
  if (!Callee || !Callee->isDeclaration())
    return nullptr;
  std::optional<unsigned> ArgNo;
  LibFunc Func;
  if (TLI.getLibFunc(*Callee, Func)) {
    if (unsigned A; TLI.has(Func) &&
                    TargetLibraryInfo::returnsPointerIntoArg(Func, A))
      ArgNo = A;
  } else {
    // A name TLI does not know: the library-facts table's RetInto, for a
    // declaration whose prototype matches its row (TsanLibFacts.def).
    for (const tsanlib::Entry *E : tsanlib::lookup(*Callee))
      if (E->RetInto >= 0)
        ArgNo = unsigned(E->RetInto);
  }
  if (!ArgNo || *ArgNo >= Call->arg_size())
    return nullptr;
  const Value *Arg = Call->getArgOperand(*ArgNo);
  // realloc(NULL, n) is an allocation: there is no object to continue from,
  // and null is not one (the walk drops it, and an access whose address
  // reaches no object is judged local). The call stays an object of its own.
  if (isa<ConstantPointerNull>(Arg->stripPointerCasts()))
    return nullptr;
  return Arg;
}

static bool isSafeExternalCall(
    StringRef FuncName, const TargetLibraryInfo &TLI, unsigned ArgIndex,
    std::shared_ptr<EscapeAnalysisInfo::NonEscapingFuncsMap> NonEscapingFuncs =
        nullptr) {
  // Without a summary nothing external is known to be safe; the question
  // is about an argument, and a return-value predicate is no answer to it.
  if (!NonEscapingFuncs)
    return false;

  const auto FuncIt = NonEscapingFuncs->find(std::string(FuncName));
  if (FuncIt == NonEscapingFuncs->end())
    return false;

  const auto &ArgEscStatus = FuncIt->second;
  // A summary line with no argument list says nothing about any argument.
  if (ArgEscStatus.empty())
    return false;

  return ArgEscStatus.contains(ArgIndex); // listed = known not to escape
}

/// Check if it's a function call which can escape
static bool isCallMayEscape(
    const Value *V, const TargetLibraryInfo &TLI,
    std::shared_ptr<EscapeAnalysisInfo::IPABottomTopMap> IPABottomTopInfo =
        nullptr,
    std::shared_ptr<EscapeAnalysisInfo::NonEscapingFuncsMap> NonEscapingFuncs =
        nullptr) {
  const auto *CB = dyn_cast<CallBase>(V);
  if (!CB)
    return false;
  LLVM_DEBUG(dbgs() << "\t\tisCallMayEscape: " << *V << "\n";);
  if (isa<MemIntrinsic>(V))
    return false; // Intrinsics do not escape.

  // Check if the call is to a known memory allocation function.
  if (const Function *F = CB->getCalledFunction()) {
    if (F->isDeclaration()) {
      if (isCallNotReturnEscaped(*F, TLI))
        return false; // Memory allocation functions do not escape.
      return true;    // Unknown external function.
    }

    // A body the linker may replace -- a weak definition overridden by a
    // strong one elsewhere -- says nothing about what the call returns: the
    // weak pool_get returning fresh memory made its result local, while the
    // strong one that runs returns a shared buffer (shape 47). The argument
    // side already asks isLocalAndExactFunc.
    if (!F->isDefinitionExact())
      return true;

    // Check if this function returns escaped value
    if (IPABottomTopInfo)
      return getIPAFuncRetEscStatus(IPABottomTopInfo, F);
  }

  return true;
}

EscapeAnalysisInfo::EscReasonTy
EscapeAnalysisInfo::getExtObjStatusIPA(const Value *V) const {
  const auto EscReason = getExtObjStatus(V);
  if (IPATopDownInfo && (EscReason == EscReasonBits::PTR_ARG_ALIASING)) {
    const auto *Arg = cast<Argument>(V);
    const auto EscReason =
        getArgEscTopDownIPA(Arg->getArgNo(), Arg->getParent());
    return EscReason;
  }

  if (IPABottomTopInfo && (EscReason == EscReasonBits::ESCAPED_CALL)) {
    if (isCallMayEscape(V, TLI, IPABottomTopInfo))
      return EscReasonBits::ESCAPED_CALL;
    return EscReasonBits::NO_ESCAPE;
  }

  return EscReason;
}

//===----------------------------------------------------------------------===//
// Main analysis
//===----------------------------------------------------------------------===//

EscapeAnalysisInfo::EscapeAnalysisInfo(
    const Function &Fn, const TargetLibraryInfo &TLI_,
    std::shared_ptr<NonEscapingFuncsMap> NonEscapingFuncs_,
    std::shared_ptr<IPABottomTopMap> IPABottomTopInfo_,
    std::shared_ptr<IPAArgEscFromCallsMap> IPAArgEscFromCallers_)
    : AnalyzedFunc(Fn), IPABottomTopInfo(IPABottomTopInfo_),
      IPATopDownInfo(IPAArgEscFromCallers_),
      NonEscapingFuncs(NonEscapingFuncs_), TLI(TLI_) {
  UnknownObj = UndefValue::get(PointerType::getUnqual(Fn.getContext()));
  LLVM_DEBUG(dbgs() << "\n|||||||||||||||||||||||||||||||||||||||||||||||||||||"
                       "|||||||||||||||||\n|||||||||||||||||||| Func "
                    << Fn.getName() << "\t||||||||||||||||||||||\n"
                       "|||||||||||||||||||||||||||||||||||||||||||||||||||||||"
                       "|||||||||||||||\n");
  std::deque<const BasicBlock *> WorkList;

  // Traverse CFG in reverse post-order
  ReversePostOrderTraversal<const Function *> RPOT(&AnalyzedFunc);
  FuncEscapeStates.clear(); // the union summarises these; rebuilt on demand
  // Blocks whose in-state may have changed since they were last evaluated:
  // every block at the start, then the successors of each block whose
  // out-state changes. A block popped while not dirty would see the same
  // in-state as at its last evaluation (no predecessor's out-state changed
  // since), and the transfer is a function of the in-state and of the
  // block's own previous out-state, so it would recompute the same out-state
  // and change nothing: it is skipped. The queue itself is left as it was --
  // successors are still pushed unconditionally, in the same order -- so the
  // sequence of evaluations that do happen is exactly the old one, minus the
  // no-ops. That matters: the transfer is not monotone on the map's keys (an
  // escape by the whole object erases the field entries), so a different
  // evaluation order could reach a different, equally valid fixpoint, and
  // the printed states are pinned by tests. Without this a block with two
  // thousand predecessors (a parser's switch join) was re-evaluated once per
  // predecessor that changed, each time re-merging all two thousand.
  SmallPtrSet<const BasicBlock *, 32> Dirty;
  unsigned NumBlocks = 0;
  EmptyState = std::make_shared<const EscapeState>();
  for (const BasicBlock *BB : RPOT) {
    WorkList.push_back(BB);
    BBEscapeStates[BB] = BlockState{EmptyState, StateJournal(), nullptr};
    Dirty.insert(BB);
    ++NumBlocks;
  }
  NumEAMaxBlocks.updateMax(NumBlocks);
  if (NumBlocks > ClEAMaxBlocks) {
    abandon("too many blocks", NumBlocks, 0);
    return;
  }
  // setjmp's second return has no edge in the CFG. What the states record on
  // the first return's path before a longjmp -- a points-to pair `box -> l`
  // -- is missing on the second's, so an object published there through the
  // container escapes in no block, in this function or through its summary,
  // and its accesses were elided while a thread wrote it (EA-P4, escape
  // analysis's twin of STC's shapes 30 and 43). A function that calls a
  // returns-twice function concludes nothing: every object and argument
  // escaped.
  if (AnalyzedFunc.callsFunctionThatReturnsTwice() ||
      llvm::any_of(instructions(AnalyzedFunc), [](const Instruction &I) {
        const auto *II = dyn_cast<IntrinsicInst>(&I);
        return II && II->getIntrinsicID() == Intrinsic::eh_sjlj_setjmp;
      })) {
    abandon("calls a returns-twice function", NumBlocks, 0);
    return;
  }
  // The evaluation budget also bounds a fixpoint that would not converge:
  // the transfer is not monotone on the map's keys (see above), so a bound
  // is the honest termination argument.
  const unsigned MaxEvals = ClEAMaxEvalsPerBlock * NumBlocks;
  unsigned Evals = 0;

  while (!WorkList.empty()) {
    const BasicBlock *BB = WorkList.front();
    WorkList.pop_front();
    ++NumEAPops;

    // A returning block is never skipped: its transfer (updRetEscStatus)
    // also reads the block's own previous out-state -- or, under
    // -tsan-ea-flow-insensitive, the union of every block's state -- so the
    // return-escape bit it computes lags one evaluation behind, and only a
    // re-evaluation with the same in-state brings it up to date. Every other
    // block's transfer reads nothing but its in-state and fixed facts.
    const bool CouldSkip =
        !Dirty.erase(BB) && !isa<ReturnInst>(BB->getTerminator());
    if (CouldSkip && !ClEAVerifySkips) {
      ++NumEASkippedPops;
      continue;
    }

    LLVM_DEBUG(dbgs() << "****************** BB " << BB->getName() << " (func "
                      << Fn.getName() << ") ******************\n");

    ++NumEAEvals;
    if (++Evals > MaxEvals) {
      abandon("too many evaluations", NumBlocks, Evals);
      return;
    }
    const bool RetEscapeBefore = IsRetEscape;
    // The in-state -- the only predecessor's out-state by pointer, or the
    // join -- and the transfer on a view of it that records its journal.
    // Nothing is copied for a block with one predecessor.
    BlockState NewBS = mergePredEscapeStates(BB);

    // -tsan-ea-verify-journal: the old computation alongside, compared
    // below. The reference transfer runs first, on a copy, and the
    // return-escape bit it computes is put back so that the real transfer
    // starts from the same bit.
    std::optional<EscapeState> RefES;
    bool RefRetEscape = false;
    if (ClEAVerifyJournal) {
      RefES.emplace(mergePredEscapeStatesFromScratch(BB));
      EscapeState InState(*NewBS.Base);
      InState.applyJournal(NewBS.Journal);
      if (*RefES != InState)
        report_fatal_error("escape analysis: the shared-base join differs "
                           "from the from-scratch join");
      if (InState.getEscObjs().size() != NewBS.numEscObjs())
        report_fatal_error("escape analysis: the in-state journal's entry "
                           "count is off");
      compBBEscapeState(BB, *RefES);
      RefRetEscape = IsRetEscape;
      IsRetEscape = RetEscapeBefore;
    }
    {
      StateView View(*NewBS.Base, NewBS.Journal);
      compBBEscapeState(BB, View);
    }
    const size_t NumEntries = NewBS.numEscObjs();
    NumEAMaxStateEntries.updateMax(NumEntries);
    NumEAMaxPointsToPairs.updateMax(NewBS.Base->getPointsTo().size() +
                                    NewBS.Journal.AddedPT.size());
    NumEAMaxJournalEntries.updateMax(NewBS.Journal.numEntries());
    if (NumEntries > ClEAMaxStateEntries) {
      abandon("state too large", NumBlocks, Evals);
      return;
    }

    // If something changed, proceed with this BB
    LLVM_DEBUG(dbgs() << "\n>> Check changes for " << BB->getName() << " -- ");
    BlockState &OldBS = BBEscapeStates.find(BB)->second;
    const bool Changed = !NewBS.sameStateAs(OldBS);
    if (ClEAVerifyJournal) {
      EscapeState Replayed(*NewBS.Base);
      Replayed.applyJournal(NewBS.Journal);
      if (Replayed != *RefES)
        report_fatal_error("escape analysis: the journal replayed on the "
                           "base differs from the transfer on a copy");
      if (IsRetEscape != RefRetEscape)
        report_fatal_error("escape analysis: the return-escape bit differs "
                           "between the journal and the reference transfer");
      if (Replayed.getEscObjs().size() != NumEntries)
        report_fatal_error("escape analysis: the journal's entry count is "
                           "off");
      if (Changed != (Replayed != *materialise(OldBS)))
        report_fatal_error("escape analysis: the change test on journals "
                           "differs from the materialised one");
    }
    if (CouldSkip) {
      // Verification mode: the evaluation we would have skipped must be a
      // no-op, and it must leave the queue as a skip would have.
      assert(!Changed && "skipped block evaluation changed its state");
      assert(IsRetEscape == RetEscapeBefore &&
             "skipped block evaluation changed the return-escape bit");
      (void)RetEscapeBefore;
      ++NumEASkippedPops;
      continue;
    }
    if (Changed) {
      LLVM_DEBUG(dbgs() << "Changed!\n\n");
      ++NumEAStateChanges;
      // Add BB's successors to WorkList and update BB state
      for (const auto *SuccBB : successors(BB)) {
        // LLVM_DEBUG(dbgs() << "Add succ BB " << SuccBB->getName() << "\n");
        WorkList.push_back(SuccBB);
        Dirty.insert(SuccBB);
      }
      NewBS.Version = OldBS.Version + 1;
      OldBS = std::move(NewBS);
      // The per-function union is stale the moment a block state changes;
      // the analysis itself asks isEscapedForBBIPA mid-fixpoint, and under
      // -tsan-ea-flow-insensitive that answer comes from the union.
      FuncEscapeStates.clear();
    } else {
      LLVM_DEBUG(dbgs() << "Not Changed!\n\n");
    }

    LLVM_DEBUG(printEscapingForBB(BB, dbgs());
               materialise(BBEscapeStates.find(BB)->second)
                   ->getPointsTo()
                   .print(dbgs());
               dbgs() << "******** END of BB " << BB->getName()
                      << " ******** \n\n";);
  }
  JoinCaches.clear();
}

template <class StateT>
void EscapeAnalysisInfo::updRetEscStatus(
    const StateT &ES, const BasicBlock *BB,
    const SmallVectorImpl<UnderlObjTy> &UnderlObjs) {
  for (const auto &EO : UnderlObjs) {
    LLVM_DEBUG(dbgs() << "\t\treturn: check: " << *EO.Obj << "\n";);
    if (isEscapedForBBIPA(BB, EO) || ES.getEscReason(EO).any()) {
      LLVM_DEBUG(dbgs() << "\t\t\t\treturn is escaped\n");
      IsRetEscape = true;
      return;
    }
    LLVM_DEBUG(dbgs() << "\t\t\t\treturn is not escaped\n");
  }

  // A returned pointer loaded from memory is whatever that memory held; the
  // recorded pointees do not bound it (see isEscapedForBBTSan).
  for (const auto &UO : UnderlObjs)
    if (UO.Loaded) {
      LLVM_DEBUG(dbgs() << "\t\tupdRetEscStatus " << *UO.Obj << " Loaded\n");
      IsRetEscape = true;
      return;
    }
}

template <class StateT>
void EscapeAnalysisInfo::addEscapedPtrArgs(StateT &ES) const {
  // Iterate over the arguments of the function
  for (const Argument &Arg : AnalyzedFunc.args()) {
    if (!Arg.getType()->isPointerTy())
      continue;

    // Check if the argument is escaped using getExtObjStatusWithIPA
    const auto ArgEscReason = getExtObjStatusIPA(&Arg);
    if (ArgEscReason.any()) {
      LLVM_DEBUG(dbgs() << "Argument " << Arg.getName() << " is escaped: ";
                 printEscReason(ArgEscReason););
      // FIXME double check
      ES.addEscObj({&Arg, EmptyFieldPath}, ArgEscReason, nullptr);
    }
  }
}

/// Compute the resulting escape state for BB
template <class StateT>
void EscapeAnalysisInfo::compBBEscapeState(const BasicBlock *BB, StateT &ES) {
  if (BB->isEntryBlock() && IPABottomTopInfo)
    addEscapedPtrArgs(ES);

  for (const Instruction &I : *BB) {
    LLVM_DEBUG(dbgs() << "\n\nINSTR " << I << "\n");
    // A call may store any pointer through a pointer argument it can write
    // through: set(&p) repoints p from a local to a global. What the written
    // object held before -- its recorded pointees -- is then stale, and an
    // access through a pointer loaded from it was judged by the old pointee
    // and elided although it may reach anything (shape 39). So the stale
    // pointees escape, which makes every such access checked; an object with
    // no recorded pointee already counts as escaped when loaded from. An
    // argument the walk cannot name may be any object: everything escapes.
    // A memcpy, memmove or memset writes its destination (argument 0) the
    // same way: what the destination held before is stale, and what a copy
    // puts there is the source's contents, which this function may never
    // have seen (shape 46; the source's side is in getEscInfoCall).
    if (const auto *CB = dyn_cast<CallBase>(&I);
        CB && !isa<DbgInfoIntrinsic>(CB) &&
        !CB->isLifetimeStartOrEnd() && !CB->onlyReadsMemory())
      for (unsigned A = 0, E = isa<AnyMemIntrinsic>(CB) ? 1 : CB->arg_size();
           A < E; ++A) {
        const Value *Arg = CB->getArgOperand(A);
        if (!Arg->getType()->isPointerTy() || CB->onlyReadsMemory(A))
          continue;
        bool ArgComplete = true;
        const auto ArgObjs = getUnderlyingMayEscObjs(
            Arg, TLI, MaxUnderlObjLookup, IPABottomTopInfo, &ArgComplete);
        if (!ArgComplete) {
          ES.addEscObj({UnknownObj, EmptyFieldPath},
                       EscReasonTy(EscReasonBits::OTHER), &I);
          continue;
        }
        for (UnderlObjTy UO : ArgObjs) {
          // The whole object: the callee writes past the operand's field too
          // (see the operand loop below).
          UO.Path = EmptyFieldPath;
          // The objects the callee can write through the argument.
          SmallVector<ObjAndPath, 4> Written;
          if (UO.Loaded)
            ES.forEachPointeeDo(UO, [&](const ObjAndPath &P) {
              Written.push_back(P);
            });
          else
            Written.push_back(UO);
          SmallVector<ObjAndPath, 4> Stale;
          for (const ObjAndPath &W : Written)
            ES.forEachPointeeDo(W, [&](const ObjAndPath &P) {
              Stale.push_back(P);
            });
          for (const ObjAndPath &P : Stale)
            ES.addEscObj(P, EscReasonTy(EscReasonBits::OTHER), &I);
        }
      }
    for (const Use &Opnd : I.operands()) {
      // A value that carries no pointer names no object. Every operand used
      // to be classified and walked -- doubles, integers, the value of a
      // volatile store or an atomic RMW -- and a walk that could not resolve
      // one was silently dropped; once such an operand meant "anything",
      // 26,000 of them per sqlite3.c meant everything. Integer laundering of
      // a pointer is handled where the pointer becomes an integer.
      //
      // Except a value that carries bytes loaded from memory into a store (or
      // an atomic's stored value): it may be a pointer's representation. An
      // 8-byte memcpy becomes `store i64 (load i64 %src)`, which produced no
      // pointer-typed operand, so `memcpy(&gslot, &p, 8)` published nothing.
      // Such a store is the store of a pointer loaded from the same place
      // (carriedLoads says which values count).
      // With -tsan-ea-integer-copies-escape, such a value passed to a call or
      // returned publishes the memory it was loaded from as well: the callee
      // or the caller may store it anywhere, and summaries follow only
      // pointers.
      SmallVector<const LoadInst *, 2> Carried;
      bool CarriedComplete = true, CarriedEscapes = false;
      if (!typeContainsPointerType(Opnd->getType())) {
        const unsigned OpNo = Opnd.getOperandNo();
        const auto *CB = dyn_cast<CallBase>(&I);
        if ((isa<StoreInst>(I) && OpNo == 0) ||
            (isa<AtomicRMWInst>(I) && OpNo == 1) ||
            (isa<AtomicCmpXchgInst>(I) && OpNo == 2)) {
          Carried = carriedLoads(Opnd.get(), ClEAIntegerCopiesEscape,
                                 CarriedComplete);
        } else if (ClEAIntegerCopiesEscape &&
                   ((CB && CB->isDataOperand(&Opnd) &&
                     (!isa<IntrinsicInst>(CB) || CB->mayWriteToMemory())) ||
                    isa<ReturnInst>(I))) {
          Carried = carriedLoads(Opnd.get(), true, CarriedComplete);
          CarriedEscapes = true;
        }
        if (Carried.empty() && CarriedComplete)
          continue;
      }
      const EscInfoTy Info =
          CarriedEscapes
              ? EscInfoTy{EscKindTy::MAY_ESCAPE, EscReasonTy(EscReasonBits::OTHER)}
              : getEscInfoForOpnd(Opnd);
      const auto [EscKind, EscDetails] = Info;

      if (EscKind == EscKindTy::NO_ESCAPE)
        continue;

      LLVM_DEBUG(dbgs() << "\nOPND: " << dbgObjToStr(Opnd););
      assert(EscDetails.has_value() && "EscDetails must be set");

      bool IsComplete = CarriedComplete;
      SmallVector<UnderlObjTy> UnderlObjs;
      if (Carried.empty() && CarriedComplete) {
        UnderlObjs = getUnderlyingMayEscObjs(
            Opnd.get(), TLI, MaxUnderlObjLookup, IPABottomTopInfo, &IsComplete);
      } else {
        for (const LoadInst *LI : Carried) {
          bool LoadComplete = true;
          for (UnderlObjTy UO : getUnderlyingMayEscObjs(
                   LI->getPointerOperand(), TLI, MaxUnderlObjLookup,
                   IPABottomTopInfo, &LoadComplete)) {
            UO.Loaded = true;
            UnderlObjs.push_back(UO);
          }
          IsComplete &= LoadComplete;
        }
      }

      // A call reads or writes the whole object behind an operand, not the
      // field the operand's path names: write(fd, &s.q, sizeof s) sends s.p
      // as well. At -O0 a struct GEP keeps the path [0], and the escape of
      // {s,[0]} did not reach the pointee recorded under [1] (A29 finding 1;
      // the container_of residual of 24 Sep on the send path). A copy's source
      // and destination are whole objects for the same reason. At -O1 and
      // above paths are byte offsets folded away already, so this changes
      // nothing there.
      if (isa<CallBase>(I))
        for (UnderlObjTy &UO : UnderlObjs)
          UO.Path = EmptyFieldPath;

      if (!IsComplete)
        ++NumEAUnknownOperands;
      if (!IsComplete && ClEAUnknownTop) {
        // The operand may point to anything the walk could not name. Stored,
        // passed or returned, it may hand any local to another thread; as an
        // alias target, anything may be read through it. UnknownObj stands
        // for that; the queries treat a state holding it as "everything
        // escaped". (This used to `continue`, dropping the verdict.)
        UnderlObjs.clear();
        UnderlObjs.push_back({{UnknownObj, EmptyFieldPath}, false});
        if (I.getOpcode() == Instruction::Ret)
          IsRetEscape = true;
      } else if (UnderlObjs.empty()) {
        continue;
      }
      // Returning an aggregate that carries a pointer returns that pointer;
      // the insertvalue that built it already escaped the object, this sets
      // the summary bit the callers read.
      if (I.getOpcode() == Instruction::Ret && !I.getOperand(0)->getType()->isPointerTy() &&
          typeContainsPointerType(I.getOperand(0)->getType()))
        IsRetEscape = true;

      if (EscKind == EscKindTy::MAY_ESCAPE) {
        LLVM_DEBUG(dbgs() << "\t-- MAY_ESCAPE --\n");
        const auto EscReason = std::get<EscReasonTy>(EscDetails.value());

        // Yes, looks ugly, but calls returning pointer is the only case when
        // register escapes, not a memory
        if (EscReason == EscReasonBits::ESCAPED_CALL) {
          UnderlObjs.clear();
          UnderlObjs.push_back({{&I, EmptyFieldPath}, false}); // INFO: Path
        }

        // If that's return instruction, we should check if it can return
        // a pointer to some external object
        if ((I.getOpcode() == Instruction::Ret) && (!IsRetEscape))
          updRetEscStatus(ES, BB, UnderlObjs);

        // A callee's summary that marks the argument CONTENTS alone: the
        // callee published what the argument points to, not the argument.
        const bool ContentsOnly =
            ClEAContentsEscape &&
            EscReason == EscReasonTy(EscReasonBits::CONTENTS);
        for (const auto &UO : UnderlObjs) {
          if (ContentsOnly) {
            contentsEscape(ES, UO, EscReasonTy(EscReasonBits::PASSING_TO_CALL),
                           &I);
            continue;
          }
          // A published loaded value is what its slot held: the slot's
          // pointees escape below, the slot is marked CONTENTS.
          if (ClEAContentsEscape && UO.Loaded && !isa<UndefValue>(UO.Obj)) {
            ++NumEAContentsMarks;
            ES.addEscObjOrReason(UO, EscReasonTy(EscReasonBits::CONTENTS), &I);
          } else {
            ES.addEscObj(UO, EscReason, &I);
          }
          if (UO.Loaded) {
            LLVM_DEBUG(dbgs() << "\t\tLoaded\n");
            ES.forEachPointeeDo(UO, [&](const ObjAndPath &Pointee) {
              ES.addEscObj(Pointee, EscReason, &I);
            });
            continue;
          }

          const auto ExtEscReason = getExtObjStatus(UO.Obj);
          LLVM_DEBUG(dbgs() << "\t\tEscObj: " << dbgObjToStr(UO.Obj)
                            << "\n\t\tExtEscReason: ";
                     printEscReason(ExtEscReason););
          if (ExtEscReason != EscReasonBits::GPTR_ALIASING)
            ES.addEscObj(UO, EscReason, &I);
        }
      } else {
        assert(EscKind == EscKindTy::MAY_ALIASING);
        auto AliasList =
            std::get<SmallVector<UnderlObjTy>>(EscDetails.value());
        if (isa<CallBase>(I))
          for (UnderlObjTy &Alias : AliasList)
            Alias.Path = EmptyFieldPath; // see above: whole objects

        LLVM_DEBUG(dbgs() << "\t-- ALIASING --\n";
                   dbgPrintAliasCand(AliasList););

        for (const auto &Alias : AliasList)
          for (const auto &Pointee : UnderlObjs)
            ES.addPointsTo(Alias, Pointee, this, &I);
      }
    }
  }
  ES.forgetWalks();
}

std::shared_ptr<const EscapeAnalysisInfo::EscapeState>
EscapeAnalysisInfo::materialise(const BlockState &BS) {
  if (BS.Journal.empty())
    return BS.Base;
  if (!BS.Materialised) {
    auto M = std::make_shared<EscapeState>(*BS.Base);
    M->applyJournal(BS.Journal);
    BS.Materialised = std::move(M);
    ++NumEAMaterialised;
  }
  return BS.Materialised;
}

EscapeAnalysisInfo::BlockState
EscapeAnalysisInfo::mergePredEscapeStates(const BasicBlock *BB) {
  // A predecessor the traversal never reached has no state; it used to be
  // given the empty one on first use, and still is.
  for (const BasicBlock *PredBB : predecessors(BB))
    BBEscapeStates.try_emplace(PredBB,
                               BlockState{EmptyState, StateJournal(), nullptr});
  // Predecessor blocks, once each, in the order of their first edge: the
  // union is idempotent, so a block reached by two edges of one switch
  // contributes once.
  SmallVector<const BlockState *, 8> Preds;
  SmallPtrSet<const BasicBlock *, 8> SeenBlocks;
  for (const BasicBlock *PredBB : predecessors(BB)) {
    ++NumEAPredMerges;
    if (SeenBlocks.insert(PredBB).second)
      Preds.push_back(&BBEscapeStates.find(PredBB)->second);
  }
  if (Preds.empty())
    return BlockState{EmptyState, StateJournal(), nullptr};
  if (Preds.size() == 1) {
    // The predecessor's out-state as it stands now: the version the block
    // is evaluated against, which stays in the block's record until the
    // block is evaluated again -- exactly what the from-scratch join read
    // from a predecessor that had changed but not yet been re-evaluated.
    // Its base by pointer and its journal by copy while the journal is
    // small, so that a chain of blocks stays on the base it started from;
    // its materialised state once the journal has grown.
    const BlockState &P = *Preds.front();
    if (P.Journal.numEntries() <= ClEARebaseJournalEntries) {
      ++NumEASharedBases;
      return BlockState{P.Base, P.Journal, nullptr};
    }
    return BlockState{materialise(P), StateJournal(), nullptr};
  }

  // The join, expressed over the first predecessor's base B. Every
  // predecessor's out-state is Base_p with Journal_p replayed, and the join
  // is a plain union -- entries added, reasons OR'd, nothing erased -- so
  // for an entry k, over the distinct bases,
  //   U_p Out_p[k] = OR over bases B' with a predecessor on B' that
  //                  neither set nor erased k: B'[k]
  //                | OR over predecessors p with k in Set_p: Set_p[k]
  // and the points-to relation is the union of the bases' and the journals'
  // pairs. A base entry every predecessor on that base touched (Touched_B')
  // contributes nothing: for B itself it goes into the journal's Erased set
  // and comes back, if some other value arrives for it, as that value
  // alone (StateJournal::fold); for the other bases it is skipped. The
  // other bases are folded in as the difference from B, once each, in the
  // order of first use and every journal right after its base, so that
  // each pointee set is filled in the order the from-scratch merge fills it
  // (a SmallSet of at most four elements iterates in insertion order, and
  // the transfer visits pointees in the order it is given them).
  struct BaseGroup {
    const EscapeState *Base;
    std::set<ObjAndPath> Touched; // entries every predecessor on it touched
    bool Folded;
  };
  SmallVector<BaseGroup, 4> Groups;
  SmallDenseMap<const EscapeState *, unsigned, 4> GroupOf;
  auto Touched = [](const StateJournal &J, const ObjAndPath &OAP) {
    return J.Set.count(OAP) || J.Erased.count(OAP);
  };
  for (const BlockState *P : Preds) {
    const auto [It, IsNew] = GroupOf.try_emplace(P->Base.get(), Groups.size());
    if (IsNew) {
      BaseGroup G{P->Base.get(), {}, false};
      for (const auto &[OAP, Reason] : P->Journal.Set)
        G.Touched.insert(OAP);
      G.Touched.insert(P->Journal.Erased.begin(), P->Journal.Erased.end());
      Groups.push_back(std::move(G));
      continue;
    }
    ++NumEAJoinPredsDeduped;
    auto &T = Groups[It->second].Touched;
    if (T.empty())
      continue;
    for (auto TIt = T.begin(); TIt != T.end();)
      TIt = Touched(P->Journal, *TIt) ? std::next(TIt) : T.erase(TIt);
  }

  // The base is the first predecessor's -- unless that is the empty state:
  // then it is the first predecessor's that is not, provided every
  // predecessor before it is on the empty state and brings no points-to
  // pair, so that each pointee set is still filled in the from-scratch
  // order. A stale landing pad from the first round, or a block before the
  // loop, is often first among a cleanup block's hundreds of predecessors;
  // taking the empty state as the base there would make the join's journal
  // the whole loop-carried state, materialised anew at every evaluation.
  unsigned BaseIdx = 0;
  if (Preds.front()->Base == EmptyState) {
    bool NoPairs = true;
    unsigned K = 0;
    for (; K < Preds.size() && Preds[K]->Base == EmptyState; ++K)
      NoPairs &= Preds[K]->Journal.AddedPT.empty();
    if (K < Preds.size() && NoPairs)
      BaseIdx = K;
  }
  // Optionally, a join whose journal has grown large is materialised here,
  // once, so that neither its successors nor its own next evaluation carry
  // it around; see the flag.
  auto Finish = [&](BlockState In) {
    if (ClEARebaseJoinJournalEntries &&
        In.Journal.numEntries() > ClEARebaseJoinJournalEntries) {
      ++NumEAJoinsRebased;
      auto M = std::make_shared<EscapeState>(*In.Base);
      M->applyJournal(In.Journal);
      In.Base = std::move(M);
      In.Journal = StateJournal();
    }
    return In;
  };
  const bool Cached = Preds.size() >= ClEAJoinCacheMinPreds;
  if (Cached) {
    if (const auto It = JoinCaches.find(BB); It != JoinCaches.end()) {
      if (auto J = updateJoinCache(It->second, Preds, BaseIdx)) {
        ++NumEAJoinsIncremental;
        return Finish(BlockState{Preds[BaseIdx]->Base, std::move(*J), nullptr});
      }
      ++NumEAJoinCacheMisses;
    }
  }
  BlockState In{Preds[BaseIdx]->Base, StateJournal(), nullptr};
  const EscapeState &B = *In.Base;
  StateJournal &J = In.Journal;
  auto AddPair = [&](const ObjAndPath &Pointer, const ObjAndPath &Pointee) {
    J.AddedPT.addPointsToPair(Pointer, Pointee);
  };
  for (const BlockState *P : Preds) {
    BaseGroup &G = Groups[GroupOf.find(P->Base.get())->second];
    if (!G.Folded) {
      G.Folded = true;
      if (G.Base == &B) {
        // Only B's own entries can be erased; the rest of Touched are
        // entries the journals add, folded in below.
        for (const ObjAndPath &OAP : G.Touched)
          if (B.getEscObjs().count(OAP))
            J.Erased.insert(OAP);
      } else {
        ++NumEAJoinBasesFolded;
        foldStateInto(J, B, *G.Base, G.Touched, [](const ObjAndPath &) {});
      }
    }
    if (!P->Journal.empty()) {
      ++NumEAJournalReplays;
      NumEAJournalEntriesFolded += P->Journal.numEntries();
      for (const auto &[OAP, Reason] : P->Journal.Set)
        J.fold(B, OAP, Reason);
      P->Journal.AddedPT.forEachPairNotIn(B.getPointsTo(), AddPair);
    }
  }
  if (Cached) {
    JoinCache &C = JoinCaches[BB];
    C.Base = In.Base;
    C.InJournal = J;
    C.Preds.clear();
    for (const BlockState *P : Preds)
      C.Preds.push_back({P->Base, P->Version, P->Journal});
  }
  return Finish(std::move(In));
}

void EscapeAnalysisInfo::foldStateInto(
    StateJournal &J, const EscapeState &B, const EscapeState &X,
    const std::set<ObjAndPath> &Skip,
    function_ref<void(const ObjAndPath &)> OnNewPair) {
  const auto &XO = X.getEscObjs(), &BO = B.getEscObjs();
  auto BI = BO.begin();
  auto SI = J.Set.begin();
  auto EI = J.Erased.begin();
  for (const auto &[OAP, Reason] : XO) {
    if (!Skip.empty() && Skip.count(OAP))
      continue;
    while (BI != BO.end() && BI->first < OAP)
      ++BI;
    while (SI != J.Set.end() && SI->first < OAP)
      ++SI;
    while (EI != J.Erased.end() && *EI < OAP)
      ++EI;
    const bool InSet = SI != J.Set.end() && SI->first == OAP;
    const bool InErased = EI != J.Erased.end() && *EI == OAP;
    if (!InSet && !InErased && BI != BO.end() && BI->first == OAP &&
        (Reason & ~BI->second).none())
      continue;
    // fold may erase the journal entry the iterators are on.
    if (InSet)
      ++SI;
    if (InErased)
      ++EI;
    J.fold(B, OAP, Reason);
  }
  X.getPointsTo().forEachPairNotIn(
      B.getPointsTo(), [&](const ObjAndPath &Pointer, const ObjAndPath &Pointee) {
        if (J.AddedPT.addPointsToPair(Pointer, Pointee))
          OnNewPair(Pointer);
      });
}

bool EscapeAnalysisInfo::subsumes(const EscapeState &New,
                                  const EscapeState &Old) {
  const auto &NO = New.getEscObjs();
  auto NI = NO.begin();
  for (const auto &[OAP, Reason] : Old.getEscObjs()) {
    while (NI != NO.end() && NI->first < OAP)
      ++NI;
    if (NI == NO.end() || !(NI->first == OAP) || (Reason & ~NI->second).any())
      return false;
  }
  if (New.getPointsTo().size() < Old.getPointsTo().size())
    return false;
  bool AllIn = true;
  Old.getPointsTo().forEachPairNotIn(
      New.getPointsTo(),
      [&](const ObjAndPath &, const ObjAndPath &) { AllIn = false; });
  return AllIn;
}

std::optional<EscapeAnalysisInfo::StateJournal>
EscapeAnalysisInfo::updateJoinCache(JoinCache &C,
                                    ArrayRef<const BlockState *> Preds,
                                    unsigned BaseIdx) {
  // The union of the predecessors' out-states is the union of the last
  // evaluation's and the out-states that changed since, provided each of
  // those grew: everything it contributed before, it still contributes, so
  // nothing has to be taken out. On the same base, growth is read off the
  // two journals (fewer erasures, more entries and bits, more pairs); on a
  // new base it is checked on the two materialised states. Anything else
  // -- an entry or a pair gone, a bit gone, the join's own base changed --
  // recomputes from scratch.
  if (C.Preds.size() != Preds.size() || C.Base != Preds[BaseIdx]->Base)
    return std::nullopt;
  const EscapeState &B = *C.Base;
  StateJournal J = C.InJournal;
  SmallVector<unsigned, 8> Changed;
  // (pointer, path) sets that received a new element: their order is
  // rebuilt below from every predecessor's, in predecessor order, as the
  // from-scratch fold fills them.
  std::set<std::pair<const Value *, FieldPathTy>> Affected;
  auto NewPair = [&](const ObjAndPath &Pointer) {
    Affected.emplace(Pointer.Obj, Pointer.Path);
  };
  for (unsigned I = 0; I < Preds.size(); ++I) {
    const BlockState &P = *Preds[I];
    const JoinCache::PredEntry &E = C.Preds[I];
    if (P.Version == E.Version)
      continue;
    Changed.push_back(I);
    const auto &OldBase = E.Base;
    if (P.Base != OldBase) {
      EscapeState OldState(*OldBase);
      OldState.applyJournal(E.Journal);
      const auto NewState = materialise(P);
      if (!subsumes(*NewState, OldState))
        return std::nullopt;
      foldStateInto(J, B, *NewState, {}, NewPair);
      continue;
    }
    const StateJournal &N = P.Journal, &O = E.Journal;
    const auto &PBase = P.Base->getEscObjs();
    // Erasures that went away: those entries are back, with the value the
    // journal gives them or the base's.
    for (const ObjAndPath &OAP : O.Erased) {
      if (N.Erased.count(OAP))
        continue;
      const auto NIt = N.Set.find(OAP);
      J.fold(B, OAP, NIt != N.Set.end() ? NIt->second : PBase.find(OAP)->second);
    }
    if (N.Erased.size() > O.Erased.size())
      return std::nullopt; // a new erasure
    for (const ObjAndPath &OAP : N.Erased)
      if (!O.Erased.count(OAP))
        return std::nullopt;
    unsigned NewKeys = 0;
    for (const auto &[OAP, Reason] : N.Set) {
      if (const auto OIt = O.Set.find(OAP); OIt != O.Set.end()) {
        if ((OIt->second & ~Reason).any())
          return std::nullopt; // a reason bit went away
        if (Reason != OIt->second)
          J.fold(B, OAP, Reason);
        continue;
      }
      ++NewKeys;
      // A base entry now in the journal must have grown, not been replaced.
      if (const auto BIt = PBase.find(OAP);
          BIt != PBase.end() && (BIt->second & ~Reason).any())
        return std::nullopt;
      J.fold(B, OAP, Reason);
    }
    if (N.Set.size() - NewKeys != O.Set.size())
      return std::nullopt; // an entry went away
    unsigned NewPairs = 0;
    N.AddedPT.forEachPairNotIn(O.AddedPT, [&](const ObjAndPath &Pointer,
                                              const ObjAndPath &Pointee) {
      ++NewPairs;
      if (!B.containsPointsToPair(Pointer, Pointee) &&
          J.AddedPT.addPointsToPair(Pointer, Pointee))
        NewPair(Pointer);
    });
    if (N.AddedPT.size() - NewPairs != O.AddedPT.size())
      return std::nullopt; // a pair went away
  }
  for (const auto &[Obj, Path] : Affected) {
    const PointsToRelTy::PointeeListTy *BSet = nullptr;
    if (const auto *BM = B.getPointsTo().pathMap(Obj))
      if (const auto It = BM->find(Path); It != BM->end())
        BSet = &It->second;
    SmallVector<ObjAndPath, 8> Ordered;
    auto Take = [&](const PointsToRelTy &PT) {
      const auto *PM = PT.pathMap(Obj);
      if (!PM)
        return;
      const auto It = PM->find(Path);
      if (It == PM->end())
        return;
      for (const ObjAndPath &Pointee : It->second)
        if ((!BSet || !BSet->contains(Pointee)) &&
            !llvm::is_contained(Ordered, Pointee))
          Ordered.push_back(Pointee);
    };
    // A predecessor's materialised set is its base's followed by its
    // journal's.
    for (const BlockState *P : Preds) {
      if (P->Base.get() != &B)
        Take(P->Base->getPointsTo());
      Take(P->Journal.AddedPT);
    }
    J.AddedPT.reorderPointees(Obj, Path, Ordered);
  }
  for (unsigned I : Changed)
    C.Preds[I] = {Preds[I]->Base, Preds[I]->Version, Preds[I]->Journal};
  C.InJournal = J;
  return J;
}

EscapeAnalysisInfo::EscapeState
EscapeAnalysisInfo::mergePredEscapeStatesFromScratch(const BasicBlock *BB) {
  EscapeState MergedES;
  for (const BasicBlock *PredBB : predecessors(BB))
    MergedES.merge(*materialise(BBEscapeStates.find(PredBB)->second), this);
  return MergedES;
}

void EscapeAnalysisInfo::abandon(StringRef Reason, unsigned Blocks,
                                 unsigned Evals) {
  ++NumEAAbandoned;
  Abandoned = true;
  AbandonReason = Reason.str();
  if (ClEAReportAbandoned)
    errs() << "warning: escape analysis gave up on " << AnalyzedFunc.getName()
           << " (" << Reason << "; " << Blocks << " blocks, " << Evals
           << " evaluations); its accesses stay instrumented\n";
  // Everything escaped, everywhere: Top in every block's state -- the query
  // paths test it first -- plus every pointer argument, so isEscapedForFunc
  // reports the arguments escaped to callers, and the return value. One
  // object, shared by every block.
  auto Top = std::make_shared<EscapeState>();
  Top->addEscObjOrReason({UnknownObj, EmptyFieldPath},
                         EscReasonTy(EscReasonBits::OTHER), nullptr);
  for (const Argument &Arg : AnalyzedFunc.args())
    if (Arg.getType()->isPointerTy())
      Top->addEscObjOrReason({&Arg, EmptyFieldPath},
                             EscReasonTy(EscReasonBits::OTHER), nullptr);
  BBEscapeStates.clear();
  JoinCaches.clear();
  for (const BasicBlock &BB : AnalyzedFunc)
    BBEscapeStates[&BB] = BlockState{Top, StateJournal(), nullptr};
  IsRetEscape = true;
  FuncEscapeStates.clear();
}

//===----------------------------------------------------------------------===//
// Get escape info functions
//===----------------------------------------------------------------------===//

/// Check whether type contains pointers
bool EscapeAnalysisInfo::typeContainsPointerType(const Type *Ty) {
  if (Ty->isPointerTy())
    return true;
  // Recurse into every aggregate, not only structs: an array or vector of
  // pointers carries them just as a struct field does.
  if (!Ty->isStructTy() && !Ty->isArrayTy() && !Ty->isVectorTy())
    return false;

  for (const Type *EltTy : Ty->subtypes())
    if (typeContainsPointerType(EltTy))
      return true;
  return false;
}

EscapeAnalysisInfo::EscInfoTy
EscapeAnalysisInfo::getEscInfoCall(const Use &U, const Instruction *I) const {
  // LLVM_DEBUG(dbgs() << " -- Call/Invoke\n");
  const auto *Call = cast<CallBase>(I);

  // Not captured if the callee is readonly, doesn't return a copy through
  // its return value and doesn't unwind (a readonly function can leak bits
  // by throwing an exception or not depending on the input value).
  if (Call->onlyReadsMemory() && Call->doesNotThrow() &&
      Call->getType()->isVoidTy())
    return {EscKindTy::NO_ESCAPE, std::nullopt};

  if (isCallMayEscape(Call, TLI, IPABottomTopInfo)) {
    const auto *F = dyn_cast<Function>(U.get());
    if (F && (F != Call->getCalledFunction())) {
      if (IPABottomTopInfo)
        (*IPABottomTopInfo)[F].IsPassedAsPtr = true;
    }

    // The call's returned pointer escapes: the result register is an escaped
    // object, recorded once per call, on its callee operand (every call has
    // one, and the caller rewrites ESCAPED_CALL's object to the call itself).
    // This used to be returned for every pointer operand of such a call, so
    // the arguments were never looked at: a callee that stored its argument
    // to a global and returned a global pointer reported nothing about the
    // argument, and the caller's later store to that local was elided while
    // a thread wrote it through the global (shape 19).
    // A library call that returns a pointer into its argument has no
    // result object: the object walk continues from that argument
    // (getUnderlyingObjectWithPath), so the register is never looked up and
    // recording it as an escaped object would only grow the state.
    if (Call->getType()->isPointerTy() && Call->isCallee(&U) &&
        !getLibCallArgReturnedInto(Call, TLI))
      return {EscKindTy::MAY_ESCAPE, EscReasonBits::ESCAPED_CALL};
  }

  // The pointer is not captured if returned pointer is not captured.
  // NOTE: CaptureTracking users should not assume that only functions
  // marked with nocapture do not capture. This means that places like
  // getUnderlyingObject in ValueTracking or DecomposeGEPExpression
  // in BasicAA also need to know about this property.
  if (isIntrinsicReturningPointerAliasingArgumentWithoutCapturing(Call, true))
    return {EscKindTy::MAY_ALIASING, getUnderlyingMayEscObjs(I, TLI)};

  // The element-wise unordered-atomic memcpy and memmove copy like memcpy:
  // they are no MemIntrinsic, and as intrinsics they were exempt from the
  // publication rule, so their nocapture source was not escaping at all
  // (A29 finding 6).
  if (const auto *AMT = dyn_cast<AnyMemTransferInst>(Call);
      AMT && !isa<MemIntrinsic>(Call) && AMT->getRawSource() == U.get()) {
    bool DstComplete = true;
    const auto DstObjs =
        getUnderlyingMayEscObjs(AMT->getRawDest(), TLI, MaxUnderlObjLookup,
                                nullptr, &DstComplete);
    if (!DstComplete || DstObjs.empty())
      return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};
    return {EscKindTy::MAY_ALIASING, DstObjs};
  }

  if (const auto *MI = dyn_cast<MemIntrinsic>(Call)) {
    // Volatile operations effectively capture the memory location that they
    // load and store to.
    if (MI->isVolatile())
      return {EscKindTy::MAY_ESCAPE, EscReasonTy(EscReasonBits::VOLATILE)};

    const auto *Src = MI->getArgOperand(1);

    // A copy (memcpy or memmove) puts the source's bytes, pointers included, at the destination:
    // the destination points to what the source points to. That is recorded
    // as the destination pointing to the source itself, whose closure brings
    // along the source's recorded pointees, and the source (with that
    // closure) escapes as soon as the destination is shared.
    // - Any source counts: an argument, a heap block or a loaded pointer
    //   (whose bytes were once not followed at all: `memcpy(&g, c, n)` in a
    //   callee published what c pointed to, shape 24), and an alloca of any
    //   type -- a char array can hold a pointer stored through a cast.
    // - The pair is not a bound on what the destination holds: the source's
    //   contents may be anything the function did not see (shape 46). A
    //   pointer later loaded from the destination counts as escaped for that
    //   reason (isEscapedForBBTSan), and the destination's old contents are
    //   stale (compBBEscapeState).
    if (isa<MemTransferInst>(MI) && (Src == U.get())) {
      bool DstComplete = true;
      const auto DstObjs =
          getUnderlyingMayEscObjs(MI->getArgOperand(0), TLI,
                                  MaxUnderlObjLookup, nullptr, &DstComplete);
      if (!DstComplete || DstObjs.empty())
        return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};
      return {EscKindTy::MAY_ALIASING, DstObjs};
    }
  }

  // Calling a function pointer does not in itself cause the pointer to
  // be captured.  This is a subtle point considering that (for example)
  // the callee might return its own address.  It is analogous to saying
  // that loading a value from a pointer does not cause the pointer to be
  // captured, even though the loaded value might be the pointer itself
  // (think of self-referential objects).
  if (Call->isCallee(&U) || (!Call->isDataOperand(&U)))
    return {EscKindTy::NO_ESCAPE, std::nullopt};

  if (Call->isArgOperand(&U)) {
    const unsigned ArgIndex = Call->getArgOperandNo(&U);
    // A copy routine puts its source's bytes at its destination: the memcpy
    // intrinsic's rule for its library forms, which the table otherwise
    // answers "does not escape" -- the fortified __memcpy_chk that
    // _FORTIFY_SOURCE leaves when the size is not known, mempcpy, memccpy,
    // bcopy (source first), the string copies and the generic __atomic_*
    // libcalls (getLibCopyDest).
    if (const auto CopyDst = getLibCopyDest(*Call, ArgIndex, TLI)) {
      bool DstComplete = true;
      const auto DstObjs =
          getUnderlyingMayEscObjs(Call->getArgOperand(*CopyDst), TLI,
                                  MaxUnderlObjLookup, nullptr, &DstComplete);
      if (!DstComplete || DstObjs.empty())
        return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};
      return {EscKindTy::MAY_ALIASING, DstObjs};
    }
    // A callee that may send what it reads through the operand, or the
    // operand's value, publishes the object (mayPublishOperand; shapes 60
    // and 61), whatever the tables below say about retention.
    // A whole-program summary of the callee's body answers for what the body
    // does with the argument's contents too, as a body in the module does.
    // It speaks for fixed parameters only: a variadic operand is judged by
    // the rule whatever a (hand-written, say) summary lists for its index.
    const Function *Callee = Call->getCalledFunction();
    const bool SummaryVouches =
        Callee && ArgIndex < Callee->getFunctionType()->getNumParams() &&
        isSafeExternalCall(Callee->getName(), TLI, ArgIndex, NonEscapingFuncs);
    if (U->getType()->isPointerTy() && !SummaryVouches &&
        mayPublishOperand(*Call, ArgIndex, TLI))
      return {EscKindTy::MAY_ESCAPE, EscReasonBits::PASSING_TO_CALL};
  }

  if (const Function *CalledFunc = Call->getCalledFunction();
      CalledFunc && Call->isArgOperand(&U)) {
    const unsigned ArgIndex = Call->getArgOperandNo(&U);
    // Some functions can be taken as safe external calls. Only a declaration
    // is the library function its name says (see getLibCallArgReturnedInto).
    LibFunc Func;
    if (CalledFunc->isDeclaration() && TLI.getLibFunc(*CalledFunc, Func) &&
        TLI.has(Func)) {
      // strtol(s, &end, base) stores a pointer into s through end. That is
      // the store `*end = s` as far as escaping goes: the slot now points
      // into s's object, and publishing what the slot holds publishes the
      // object. The table said only that s is not retained, so
      // `strtol(buf, &end, 10); g = end;` left buf local and its later
      // accesses unprotected while a thread wrote it through g (shape 22).
      // A null end pointer stores nothing.
      if (unsigned Src, Dst; TargetLibraryInfo::storesArgThroughArg(Func, Src, Dst) &&
          ArgIndex == Src && Dst < Call->arg_size() &&
          !isa<ConstantPointerNull>(
              Call->getArgOperand(Dst)->stripPointerCasts())) {
        bool DstComplete = true;
        const auto DstObjs =
            getUnderlyingMayEscObjs(Call->getArgOperand(Dst), TLI,
                                    MaxUnderlObjLookup, nullptr, &DstComplete);
        if (!DstComplete || DstObjs.empty())
          return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};
        return {EscKindTy::MAY_ALIASING, DstObjs};
      }
      if (!TLI.doesArgEscape(Func, ArgIndex))
        return {EscKindTy::NO_ESCAPE, std::nullopt};
    } else if (CalledFunc->isDeclaration() &&
               !TLI.getLibFunc(*CalledFunc, Func)) {
      // A name TLI does not know: the library-facts table (TsanLibFacts.def),
      // for a declaration whose prototype matches its row. A store of this
      // argument's pointer through another is the store it is, as for strtol
      // above; the table's NoEscArgs answers retention, for fixed parameters
      // only, after the publication rule above has found nothing sent.
      const auto Rows = tsanlib::lookup(*CalledFunc);
      for (const tsanlib::Entry *E : Rows) {
        if (E->StoresSrc < 0 || unsigned(E->StoresSrc) != ArgIndex ||
            E->StoresDst < 0 || unsigned(E->StoresDst) >= Call->arg_size() ||
            isa<ConstantPointerNull>(
                Call->getArgOperand(E->StoresDst)->stripPointerCasts()))
          continue;
        bool DstComplete = true;
        const auto DstObjs = getUnderlyingMayEscObjs(
            Call->getArgOperand(E->StoresDst), TLI, MaxUnderlObjLookup,
            nullptr, &DstComplete);
        if (!DstComplete || DstObjs.empty())
          return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};
        return {EscKindTy::MAY_ALIASING, DstObjs};
      }
      if (ArgIndex < CalledFunc->getFunctionType()->getNumParams() &&
          ArgIndex < 31 &&
          llvm::any_of(Rows, [&](const tsanlib::Entry *E) {
            return E->NoEscArgs >= 0 && ((E->NoEscArgs >> ArgIndex) & 1);
          }))
        return {EscKindTy::NO_ESCAPE, std::nullopt};
    }

    if (isSafeExternalCall(CalledFunc->getName(), TLI, ArgIndex,
                           NonEscapingFuncs))
      return {EscKindTy::NO_ESCAPE, std::nullopt};
  }

  // Check if that's the argument which can escape through this call. Not
  // only a pointer: a vector or aggregate of pointers passed to a call hands
  // on every pointer in it. llvm.masked.store and llvm.masked.scatter of
  // pointers loaded as a vector from a local array published nothing
  // (EA-P3); vectors built lane by lane already escaped where they were
  // built.
  if (U->getType()->isPointerTy() || typeContainsPointerType(U->getType())) {
    // A callee's summary and attributes speak for pointer parameters only
    // (a vector or aggregate parameter's summary entry is always empty), so
    // such an operand escapes whatever the callee.
    if (!U->getType()->isPointerTy())
      return {EscKindTy::MAY_ESCAPE, EscReasonBits::PASSING_TO_CALL};
    const Function *Callee = Call->getCalledFunction();
    const auto ArgNo = Call->getDataOperandNo(&U);
    // 'nocapture' says the callee keeps no copy of the pointer. It says
    // nothing about what the pointer points to: publish(c) { memcpy(&g, c,
    // 8); } is nocapture readonly and copies the caller's pointer out of *c
    // into a global, and the caller's local whose address *c held stayed
    // local (shape 48). For a callee whose body the analysis has, its summary
    // answers for both -- the argument escapes when what the callee loads
    // from it reaches shared memory -- so nocapture is no shortcut there. A
    // declaration's nocapture comes from the library tables, which cover the
    // contents too; and a callee that cannot read the argument's memory
    // carries nothing out of it.
    const bool HasBody = Callee && !Callee->isDeclaration();
    if (Call->doesNotCapture(ArgNo) &&
        (!HasBody || Call->doesNotAccessMemory(ArgNo) ||
         Call->onlyWritesMemory(ArgNo)))
      return {EscKindTy::NO_ESCAPE, std::nullopt};

    // If that's IPA, need to check whether passing to calls is escape or not
    if (!IPABottomTopInfo)
      // If not IPA, each call is the escape for each pointer-typed argument
      return {EscKindTy::MAY_ESCAPE, EscReasonBits::PASSING_TO_CALL};

    if (!isLocalAndExactFunc(Callee) ||
        // If it's variadic function, arguments after fixed ones are escaped
        (Callee->isVarArg() &&
         (ArgNo >= Callee->getFunctionType()->getNumParams())))
      // If IPA, then argument escapes only in a Call of non-local function
      return {EscKindTy::MAY_ESCAPE, EscReasonBits::PASSING_TO_CALL};

    // If called function is local, find argument information in ArgsEscapes
    // provided by IPA callgraph traversal
    const auto ArgEscReason = getArgEscBottomTopIPA(ArgNo, Callee);
    if (ClEAContentsEscape &&
        ArgEscReason == EscReasonTy(EscReasonBits::CONTENTS))
      return {EscKindTy::MAY_ESCAPE, EscReasonBits::CONTENTS};
    if (ArgEscReason.any() && (ArgEscReason != EscReasonBits::PTR_ARG_ALIASING))
      return {EscKindTy::MAY_ESCAPE, EscReasonBits::PASSING_TO_CALL};
  }
  return {EscKindTy::NO_ESCAPE, std::nullopt};
}

EscapeAnalysisInfo::EscInfoTy
EscapeAnalysisInfo::getEscInfoLoad(const Instruction *I) const {
  // LLVM_DEBUG(dbgs() << " -- Load\n");
  // Volatile loads make the address observable.
  if (cast<LoadInst>(I)->isVolatile())
    return {EscKindTy::MAY_ESCAPE, EscReasonBits::VOLATILE};
  return {EscKindTy::NO_ESCAPE, std::nullopt};
}

EscapeAnalysisInfo::EscInfoTy
EscapeAnalysisInfo::getEscInfoStore(const Use &U, const Instruction *I) const {
  // LLVM_DEBUG(dbgs() << " -- Store\n");
  // Volatile stores make the address observable.
  if (cast<StoreInst>(I)->isVolatile())
    return {EscKindTy::MAY_ESCAPE, EscReasonBits::VOLATILE};

  if (U.getOperandNo() != 0)
    return {EscKindTy::NO_ESCAPE, std::nullopt};

  // A stored value that carries no pointer is neither an escape nor an alias.
  // A vector or aggregate of pointers does carry them (it was treated as not,
  // so a store of <2 x ptr> or {ptr, ptr} published nothing), and so do bytes
  // loaded from memory (carriedLoads).
  if (const Value *V = cast<StoreInst>(I)->getValueOperand();
      !typeContainsPointerType(V->getType())) {
    bool Complete = true;
    if (carriedLoads(V, ClEAIntegerCopiesEscape, Complete).empty() && Complete)
      return {EscKindTy::NO_ESCAPE, std::nullopt};
  }

  // dbgs() << *cast<StoreInst>(I)->getPointerOperandType() << "\n";

  bool DstComplete = true;
  const auto DstObjs = getUnderlyingMayEscObjs(
      I->getOperand(1), TLI, MaxUnderlObjLookup, nullptr, &DstComplete);
  // A destination the walk cannot name may be shared memory: the stored
  // pointer escapes. (An empty list used to mean "no escape".)
  if (!DstComplete || DstObjs.empty())
    return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};

  return {EscKindTy::MAY_ALIASING, DstObjs};
}

EscapeAnalysisInfo::EscInfoTy
EscapeAnalysisInfo::getEscInfoAtomicRMW(const Use &U,
                                        const Instruction *I) const {
  LLVM_DEBUG(dbgs() << " -- AtomicRMW\n");
  // atomicrmw conceptually includes both a load and store from
  // the same location.
  // As with a store, the location being accessed is not captured,
  // but the value being stored is.
  // Volatile stores make the address observable.
  const auto *ARMWI = cast<AtomicRMWInst>(I);
  if (U.getOperandNo() == 1 || ARMWI->isVolatile())
    return {EscKindTy::MAY_ESCAPE, EscReasonBits::VOLATILE};
  return {EscKindTy::NO_ESCAPE, std::nullopt};
}

EscapeAnalysisInfo::EscInfoTy
EscapeAnalysisInfo::getEscInfoAtomicCmpXchg(const Use &U,
                                            const Instruction *I) const {
  LLVM_DEBUG(dbgs() << " -- AtomicCmpXchg\n");
  // cmpxchg conceptually includes both a load and store from
  // the same location.
  // As with a store, the location being accessed is not captured,
  // but the value being stored is.
  // Volatile stores make the address observable.
  if (const auto *ACXI = cast<AtomicCmpXchgInst>(I);
      U.getOperandNo() == 1 || U.getOperandNo() == 2 || ACXI->isVolatile())
    return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};
  return {EscKindTy::NO_ESCAPE, std::nullopt};
}

EscapeAnalysisInfo::EscInfoTy
EscapeAnalysisInfo::getEscInfoGetElementPtr(const Instruction *I) const {
  // LLVM_DEBUG(dbgs() << " -- GetElementPtr\n");
  // AA does not support pointers of vectors, so GEP vector splats need to
  // be considered as captures.
  if (I->getType()->isVectorTy())
    return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};

  // GEP itself is not escape or alias
  return {EscKindTy::NO_ESCAPE, std::nullopt};
}

EscapeAnalysisInfo::EscInfoTy
EscapeAnalysisInfo::getEscInfoICmp(const Use &U, const Instruction *I) const {
  // LLVM_DEBUG(dbgs() << " -- ICmp\n");
  const unsigned Idx = U.getOperandNo();
  const unsigned OtherIdx = 1 - Idx;
  if (const auto *CPN =
          dyn_cast<ConstantPointerNull>(I->getOperand(OtherIdx))) {
    // Don't count comparisons of a no-alias return value against null as
    // captures. This allows us to ignore comparisons of malloc results
    // with null, for example.
    if (CPN->getType()->getAddressSpace() == 0)
      if (isNoAliasCall(U.get()->stripPointerCasts()))
        return {EscKindTy::NO_ESCAPE, std::nullopt};

    if (!I->getFunction()->nullPointerIsDefined()) {
      const auto *O = I->getOperand(Idx)->stripPointerCastsSameRepresentation();
      // Comparing a dereferenceable_or_null pointer against null cannot
      // lead to pointer escapes, because if it is not null it must be a
      // valid (in-bounds) pointer.
      if (isDereferenceableOrNull(O, I->getModule()->getDataLayout()))
        return {EscKindTy::NO_ESCAPE, std::nullopt};
    }
  }

  // Otherwise, be conservative. There are crazy ways to capture pointers
  // using comparisons.
  // return {CaptureKind::MAY_CAPTURE, std::nullopt};
  return {EscKindTy::NO_ESCAPE, std::nullopt};
}

EscapeAnalysisInfo::EscInfoTy
EscapeAnalysisInfo::getEscInfoRet(const Use &U) const {
  // LLVM_DEBUG(dbgs() << " -- Ret\n");
  // If not return pointer, means that's not escape
  // Returning null pointer is not escape
  if (!U->getType()->isPointerTy() || (isa<ConstantPointerNull>(U.get())))
    return {EscKindTy::NO_ESCAPE, std::nullopt};

  return {EscKindTy::MAY_ESCAPE, EscReasonBits::RET_PTR};
}

/// Where does the integer made from a pointer go? Arithmetic, comparisons
/// and a conversion back to a pointer keep it in sight: the pointer the
/// inttoptr yields is followed by the object walk from wherever it is used,
/// or fails closed if the arithmetic is beyond the walk. Anything else -- a
/// store of the integer, a call, a return, a truncation -- takes the address
/// out of sight and is an escape. Bounded, so a long chain is an escape too.
static bool ptrIntEscapes(const Value *Int, unsigned Depth = 0) {
  if (Depth > 8)
    return true;
  for (const User *U : Int->users()) {
    const auto *UI = dyn_cast<Instruction>(U);
    if (!UI)
      return true;
    switch (UI->getOpcode()) {
    case Instruction::IntToPtr:
    case Instruction::ICmp:
      continue;
    case Instruction::Add:
    case Instruction::Sub:
    case Instruction::Mul:
    case Instruction::And:
    case Instruction::Or:
    case Instruction::Xor:
    case Instruction::Shl:
    case Instruction::LShr:
    case Instruction::AShr:
    case Instruction::ZExt:
    case Instruction::SExt:
    case Instruction::PHI:
    case Instruction::Select:
      if (ptrIntEscapes(UI, Depth + 1))
        return true;
      continue;
    default:
      return true;
    }
  }
  return false;
}

/// Determine what kind of escape behaviour V may exhibit, return
/// escape reason and list of aliases if applicable.
EscapeAnalysisInfo::EscInfoTy
EscapeAnalysisInfo::getEscInfoForOpnd(const Use &U) const {
  const auto *I = dyn_cast<Instruction>(U.getUser());
  if (!I)
    return {EscKindTy::NO_ESCAPE, std::nullopt};

  switch (I->getOpcode()) {
  case Instruction::Call:
  case Instruction::Invoke:
    return getEscInfoCall(U, I);
  case Instruction::Load:
    return getEscInfoLoad(I);
  case Instruction::Store:
    return getEscInfoStore(U, I);
  case Instruction::AtomicRMW:
    return getEscInfoAtomicRMW(U, I);
  case Instruction::AtomicCmpXchg:
    return getEscInfoAtomicCmpXchg(U, I);
  case Instruction::GetElementPtr:
    return getEscInfoGetElementPtr(I);
  case Instruction::ICmp:
    return getEscInfoICmp(U, I);
  case Instruction::Ret:
    return getEscInfoRet(U);
  case Instruction::CallBr:
    return getEscInfoCall(U, I);
  // Transparent: the pointer flows on as a value the object walk follows
  // from the access side; the use itself hands it to nobody.
  case Instruction::BitCast:
  case Instruction::AddrSpaceCast:
  case Instruction::PHI:
  case Instruction::Select:
  case Instruction::Freeze:
  case Instruction::Br:
  case Instruction::Switch:
    return {EscKindTy::NO_ESCAPE, std::nullopt};
  // The pointer leaves the walk's sight: as an integer, inside an aggregate
  // or vector, in an exception object, through varargs or an indirect branch.
  case Instruction::PtrToInt:
    if (ptrIntEscapes(I))
      return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};
    return {EscKindTy::NO_ESCAPE, std::nullopt};
  case Instruction::InsertValue:
  case Instruction::InsertElement:
  case Instruction::ShuffleVector:
  case Instruction::Resume:
  case Instruction::VAArg:
  case Instruction::IndirectBr:
    return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};
  default:
    // Anything not listed that carries a pointer is an escape. The old
    // default was "no escape", with a comment wondering whether that was
    // too aggressive; it was.
    if (typeContainsPointerType(U->getType()))
      return {EscKindTy::MAY_ESCAPE, EscReasonBits::OTHER};
    return {EscKindTy::NO_ESCAPE, std::nullopt};
  }
}

bool EscapeAnalysisInfo::isDereferenceableOrNull(const Value *O,
                                                 const DataLayout &DL) {
  // We want comparisons to null pointers to not be considered capturing,
  // but need to guard against cases like gep(p, -ptrtoint(p2)) == null,
  // which are equivalent to p == p2 and would capture the pointer.
  //
  // A dereferenceable pointer is a case where this is known to be safe,
  // because the pointer resulting from such a construction would not be
  // dereferenceable.
  //
  // It is not sufficient to check for inbounds GEP here, because GEP with
  // zero offset is always inbounds.
  bool CanBeNull, CanBeFreed;
  return O->getPointerDereferenceableBytes(DL, CanBeNull, CanBeFreed);
}

EscapeAnalysisInfo::EscReasonTy
EscapeAnalysisInfo::findObjInBBEscState(const BasicBlock *BB,
                                        const ObjAndPath &OAP) const {
  const auto It = BBEscapeStates.find(BB);
  assert((It != BBEscapeStates.end()) && "Cannot find BBEscapeState for BB\n");
  return It->second.getEscReason(OAP);
}

EscapeAnalysisInfo::EscReasonTy
EscapeAnalysisInfo::findObjInFuncEscState(const Function *F,
                                          const ObjAndPath &OAP) const {
  auto It = FuncEscapeStates.find(F);
  if (It == FuncEscapeStates.end()) {
    EscapeState Union;
    for (const BasicBlock &BB : *F) {
      const auto BIt = BBEscapeStates.find(&BB);
      if (BIt == BBEscapeStates.end())
        continue;
      BIt->second.forEachEscObj([&](const ObjAndPath &Obj, EscReasonTy Reason) {
        Union.addEscObjOrReason(Obj, Reason, nullptr);
      });
    }
    It = FuncEscapeStates.try_emplace(F, std::move(Union)).first;
  }
  return It->second.getEscReason(OAP);
}

bool EscapeAnalysisInfo::isEscapedForBBImpl(const BasicBlock *BB,
                                            const ObjAndPath &OAP,
                                            EscReasonTy *EscReason,
                                            bool UseIPA) const {
  const auto ExtStatus =
      UseIPA ? getExtObjStatusIPA(OAP.Obj) : getExtObjStatus(OAP.Obj);

  if (ExtStatus.any()) {
    if (EscReason)
      *EscReason = ExtStatus;
    return true;
  }

  // A state holding UnknownObj escaped is "everything escaped", whatever
  // reason it holds (never CONTENTS: see contentsEscape).
  const ObjAndPath Top{UnknownObj, EmptyFieldPath};
  auto FoundStatus = fullReason(ClEAFlowInsensitive
                                    ? findObjInFuncEscState(BB->getParent(), Top)
                                    : findObjInBBEscState(BB, Top));
  if (!FoundStatus.any())
    FoundStatus = ClEAFlowInsensitive
                      ? findObjInFuncEscState(BB->getParent(), OAP)
                      : findObjInBBEscState(BB, OAP);
  if (FoundStatus.any()) {
    if (EscReason)
      *EscReason = FoundStatus;
    return true;
  }

  if (EscReason)
    *EscReason = 0;
  return false;
}

/// Is Value V is escaping in some path from Entry to BB?
bool EscapeAnalysisInfo::isEscapedForBB(const BasicBlock *BB,
                                        const ObjAndPath &OAP,
                                        EscReasonTy *EscReason) const {
  return isEscapedForBBImpl(BB, OAP, EscReason, false);
}

/// Is Value V is escaping in some path from Entry to BB?
bool EscapeAnalysisInfo::isEscapedForBBIPA(const BasicBlock *BB,
                                           const ObjAndPath &OAP,
                                           EscReasonTy *EscReason) const {
  return isEscapedForBBImpl(BB, OAP, EscReason, true);
}

bool EscapeAnalysisInfo::isEscapedInFuncIPA(const Function *F,
                                            const ObjAndPath &OAP,
                                            EscReasonTy *EscReason) const {
  const auto ExtStatus = getExtObjStatusIPA(OAP.Obj);
  if (ExtStatus.any()) {
    if (EscReason)
      *EscReason = ExtStatus;
    return true;
  }
  auto FoundStatus =
      fullReason(findObjInFuncEscState(F, {UnknownObj, EmptyFieldPath}));
  if (!FoundStatus.any())
    FoundStatus = findObjInFuncEscState(F, OAP);
  if (FoundStatus.any()) {
    if (EscReason)
      *EscReason = FoundStatus;
    return true;
  }
  if (EscReason)
    *EscReason = 0;
  return false;
}

/// Make action for each pointee, if given object points to something
void EscapeAnalysisInfo::forEachPointeeDo(
    const ObjAndPath &OAP, const BasicBlock *BB,
    const std::function<void(const ObjAndPath &)> &Action) const {
  const auto It = BBEscapeStates.find(BB);
  assert(It != BBEscapeStates.end());
  It->second.forEachPointeeDo(OAP, Action);
}

/// Return escape reason for V in BB
EscapeAnalysisInfo::EscReasonTy
EscapeAnalysisInfo::getFullEscReasonForBB(const BasicBlock *BB,
                                          const ObjAndPath &OAP) const {
  return getExtObjStatusIPA(OAP.Obj) | findObjInBBEscState(BB, OAP);
}

/// Is Value V is escaping somewhere in the function
bool EscapeAnalysisInfo::isEscapedForFunc(const ObjAndPath &OAP,
                                          EscReasonTy *EscReason) const {
  EscReasonTy CombinedEscReason;
  for (const auto &BB : AnalyzedFunc) {
    if (pred_empty(&BB) && !BB.isEntryBlock())
      continue;
    CombinedEscReason |= getFullEscReasonForBB(&BB, OAP);
  }

  if (EscReason)
    *EscReason = CombinedEscReason;

  return CombinedEscReason.any();
}

void EscapeAnalysisInfo::printEscapingForBB(const BasicBlock *BB,
                                            raw_ostream &OS,
                                            ModuleSlotTracker *MST) const {
  const auto It = BBEscapeStates.find(BB);
  if ((It == BBEscapeStates.end()) || (It->second.numEscObjs() == 0))
    return;

  bool PrintedEscapeHeader = false;
  It->second.forEachEscObj([&](const ObjAndPath &OAP, EscReasonTy) {
    if (!PrintedEscapeHeader) {
      OS << "Escaping objects for BB " << BB->getName() << ":\n";
      PrintedEscapeHeader = true;
    }

    if (!isa<GlobalValue>(OAP.Obj)) {
      if (MST)
        OAP.Obj->print(OS, *MST);
      else
        OS << *OAP.Obj;
      OS << dbgPathToStr(OAP.Path) << "\n";
    }
  });
  if (PrintedEscapeHeader)
    OS << "\n";
}

void EscapeAnalysisInfo::print(raw_ostream &OS, ModuleSlotTracker *MST) const {
  if (Abandoned)
    OS << "(escape analysis abandoned: " << AbandonReason
       << "; every object treated as escaped)\n";
  for (const auto &BB : AnalyzedFunc)
    printEscapingForBB(&BB, OS, MST);
  // LLVM_DEBUG(if (IPAFuncEscInfo)
  // OS << "IsRetEscape: " << IsRetEscape << "\n\n");
}

AnalysisKey EscapeAnalysis::Key;

EscapeAnalysis::Result EscapeAnalysis::run(Function &F,
                                           FunctionAnalysisManager &AM) {
  EscapeAnalysisInfo EAI(F, AM.getResult<TargetLibraryAnalysis>(F));
  return EAI;
}

PreservedAnalyses
EscapeAnalysisPrinterPass::run(Function &F, FunctionAnalysisManager &AM) const {
  OS << "Printing analysis 'Escape Analysis' for function '" << F.getName()
     << "':\n";
  AM.getResult<EscapeAnalysis>(F).print(OS);
  return PreservedAnalyses::all();
}

//===----------------------------------------------------------------------===//
// Escape analysis global (IPA)
//===----------------------------------------------------------------------===//

void EscapeAnalysisGlobalInfo::setAllPtrArgsNotEscaped(
    EscapeAnalysisInfo::IPABottomTopMap &IPAFuncEscInfo, const Function *F) {
  for (const auto &Arg : F->args())
    if (Arg.getType()->isPointerTy())
      IPAFuncEscInfo[F].ArgEscapes[Arg.getArgNo()] = false;
}

bool EscapeAnalysisGlobalInfo::isRecursiveCallGraphNode(
    const CallGraphNode *CGN) {
  const Function *F = CGN->getFunction();
  for (auto CI = CGN->begin(), CE = CGN->end(); CI != CE; ++CI) {
    CallGraphNode *Callee = CI->second;
    if (Callee && Callee->getFunction() == F)
      return true;
  }
  return false;
}

static cl::opt<bool> ClEATopEscapesArgs(
    "tsan-ea-top-escapes-args", cl::init(true), cl::Hidden,
    cl::desc("A function in which some operand could not be resolved to its "
             "objects lets every argument and its return value escape in its "
             "summary, as when the analysis gives up on it. Off only to "
             "measure what this costs: off, a caller may elide accesses a "
             "callee publishes through such an operand"));

void EscapeAnalysisGlobalInfo::updIPAFuncEscInfo(
    const Function *F, const EscapeAnalysisInfo &EAI) const {
  LLVM_DEBUG(dbgs() << "Upd IPAFuncEscInfo for F '" << F->getName() << "'\n");
  // An operand the object walk cannot resolve (a vector from a masked load,
  // a pointer rebuilt from integer arithmetic) is Top in its block. The
  // function's own queries answer "escaped" for everything there, but the
  // summary asks about each argument by name and never saw Top, so a caller
  // took an argument that reaches a publication only through such an operand
  // for unescaped: a callee masked-loading a vector of pointers from its
  // argument and masked-storing it to a global left the caller's access to
  // what the vector held elided (audit A11's M1). With Top anywhere in the
  // function, every argument escapes, and the return value, as abandon()
  // has it.
  const bool HasTop =
      ClEATopEscapesArgs &&
      EAI.findObjInFuncEscState(F, {EAI.UnknownObj, EmptyFieldPath}).any();
  for (const auto &Arg : F->args()) {
    EscapeAnalysisInfo::EscReasonTy ArgEscReason;
    LLVM_DEBUG(dbgs() << "@@@@@@@@@ ArgEsc: " << Arg << " -- Escape status: "
                      << EAI.isEscapedForFunc({&Arg, EmptyFieldPath}) << "\n";);

    // FIXME: double check if std::nullopt is correct here
    EAI.isEscapedForFunc({&Arg, EmptyFieldPath}, &ArgEscReason);

    if (IPABottomTopEscInfo->find(F) != IPABottomTopEscInfo->end()) {
      if ((*IPABottomTopEscInfo)[F].ArgEscapes.find(Arg.getArgNo()) !=
          (*IPABottomTopEscInfo)[F].ArgEscapes.end()) {
        LLVM_DEBUG(dbgs() << "Existing ArgEscape: ";
                   EscapeAnalysisInfo::printEscReason(
                       (*IPABottomTopEscInfo)[F].ArgEscapes[Arg.getArgNo()]);
                   dbgs() << "\n";);
      }
    }

    if (HasTop)
      ArgEscReason |=
          EscapeAnalysisInfo::EscReasonTy(EscapeAnalysisInfo::OTHER);
    (*IPABottomTopEscInfo)[F].ArgEscapes[Arg.getArgNo()] = ArgEscReason;
  }
  LLVM_DEBUG(dbgs() << "@@@@@@@@@ RetEsc: " << EAI.getIsRetEscape() << "\n");
  (*IPABottomTopEscInfo)[F].IsRetEscape = EAI.getIsRetEscape() || HasTop;
}

bool EscapeAnalysisGlobalInfo::traverseSCCsAndInitIPAEscInfo(
    CallGraph &CG, SmallPtrSet<const Function *, 8> &RecursiveFuncs) {
  for (auto It = scc_begin(&CG); !It.isAtEnd(); ++It) {
    const std::vector<CallGraphNode *> &SCC = *It;
    assert(!SCC.empty() && "SCC with no functions?");
    LLVM_DEBUG(printSCC(SCC));

    if (SCC.size() == 1) {
      // Check if it's recursive call or not
      const auto *F = SCC[0]->getFunction();
      if (!isLocalAndExactFunc(F))
        continue;

      if (isRecursiveCallGraphNode(SCC[0])) {
        setAllPtrArgsNotEscaped(*IPABottomTopEscInfo, F);
        (*IPABottomTopEscInfo)[F].IsRecursive = true;
        RecursiveFuncs.insert(F);
      }
    } else { // SCC.size() > 1
      for (const CallGraphNode *CGN : SCC) {
        const auto F = CGN->getFunction();
        assert(F && !F->isDeclaration());
        setAllPtrArgsNotEscaped(*IPABottomTopEscInfo, F);
      }
    }
  }
  return false;
}

DenseMap<const Function *, SmallVector<const CallBase *>>
EscapeAnalysisGlobalInfo::getFuncToCallSitesMap() {
  // Map: Function -> list of call instructions
  decltype(getFuncToCallSitesMap()) FuncToCallSitesMap;

  for (const Function &F : M) {
    if (F.isDeclaration())
      continue;

    FuncToCallSitesMap[&F] = {};
    for (const Use &U : F.uses())
      if (const CallBase *CB = dyn_cast<CallBase>(U.getUser())) {
        const Function *CalledFunc = CB->getCalledFunction();
        if (CalledFunc && !CalledFunc->isDeclaration())
          FuncToCallSitesMap[CalledFunc].push_back(CB);
      }
  }

  return FuncToCallSitesMap;
}

void EscapeAnalysisGlobalInfo::evalTopDownArgEscStatus(
    const DenseMap<const Function *, SmallVector<const CallBase *>>
        &FuncCallSites,
    const Function *F) const {

  // If function has been passed as a pointer (e.g. to pthread_create)
  // then we treat all arguments as escaped
  assert(IPABottomTopEscInfo->count(F) &&
         "Entry for function F not found in IPABottomTopEscInfo");
  if ((*IPABottomTopEscInfo)[F].IsPassedAsPtr) {
    LLVM_DEBUG(dbgs() << "Function " << F->getName()
                      << " is passed as a pointer.\n");
    IPATopDownArgEscInfo->try_emplace(F, F->arg_size(), EscapeAnalysisInfo::ArgTDEscaped);
    return;
  }
  // The direct call sites are the whole story only for a function nobody
  // else can reach: local linkage, and no use of its address at all -- a
  // pointer in a dispatch table's initializer, a store into a slot, or a
  // pass to a defined registrar that merely keeps it were not calls, and
  // the callers behind them pass whatever they please.
  // Reachable outside the IR (a section, an alias another unit may name, the
  // module's assembler text) is the same as named outside, as for STC, SWMR
  // and Lock Ownership.
  if (F->hasAddressTaken() || isNamedOutsideProgram(*F) ||
      isReachableOutsideIR(*F, ModuleAsm)) {
    LLVM_DEBUG(dbgs() << "Function " << F->getName()
                      << " is reachable through its address.\n");
    IPATopDownArgEscInfo->try_emplace(F, F->arg_size(), EscapeAnalysisInfo::ArgTDEscaped);
    return;
  }

  const auto It = IPATopDownArgEscInfo->try_emplace(F, F->arg_size(), 0);
  auto &IsArgEscaped = It.first->second;

  LLVM_DEBUG({
    dbgs() << "\nIsArgEscaped for function " << F->getName() << ": [";
    for (size_t i = 0; i < IsArgEscaped.size(); ++i) {
      dbgs() << int(IsArgEscaped[i]);
      if (i != IsArgEscaped.size() - 1)
        dbgs() << ", ";
    }
    dbgs() << "]\n";
  });

  const auto CallSitesIter = FuncCallSites.find(F);
  if (CallSitesIter == FuncCallSites.end())
    return;

  // Iterate through all instructions calling the function F
  for (const CallBase *CB : CallSitesIter->second) {
    // Check if arguments escape in this specific call
    LLVM_DEBUG(dbgs() << "\n\tCall: " << *CB << "\n");

    // Iterate over the parameters pass to this call instruction
    for (unsigned ArgIdx = 0; ArgIdx < CB->arg_size(); ++ArgIdx) {
      // Consider variable argument functions
      if (F->isVarArg() && (ArgIdx >= F->getFunctionType()->getNumParams()))
        break;

      const Value *Arg = CB->getArgOperand(ArgIdx);
      LLVM_DEBUG(dbgs() << "\n\tArg " << ArgIdx << ": " << *Arg << "\n");
      if (!isPointerArgument(F->getArg(ArgIdx)))
        continue;

      if (IsArgEscaped[ArgIdx] & EscapeAnalysisInfo::ArgTDEscaped)
        // Go to the next argument: this one is escaped in at least one
        // call, that's enough
        continue;

      // Ask about the object, not about the argument's value. helper(&s.b)
      // after g = &s passes a pointer that is itself never captured into an
      // object that is, and the callee's accesses through it were elided
      // while a thread wrote s.b through g (shape 34; the same mistake as
      // upstream bf6986f9f09f, which the pass's own first step already
      // avoids).
      // Capture tracking answers only for an argument the callee cannot write
      // through. It says the caller keeps the address to itself, nothing about
      // what the callee stores there. The caller may load that and publish
      // it: `make(&t); g = t;`, where make stores a fresh object into *out and
      // writes it first, left the object local in make, whose write was
      // elided (EA-P1, shape 48's lesson on the top-down side). The caller's
      // own escape analysis, below, escapes such a slot.
      // A function that ThreadSanitizer's LO-OBJ-G gave a plain copy has each
      // alloca's uses once per copy, and the use limit scales with them.
      if (const auto *AI = dyn_cast<AllocaInst>(getUnderlyingObject(Arg)))
        if (CB->onlyReadsMemory(ArgIdx) &&
            !PointerMayBeCaptured(
                AI, true, true,
                AI->getFunction()->getFnAttributeAsParsedInteger(
                    "tsan-lo-obj-copies", 1) *
                    getDefaultMaxUsesToExploreForCaptureTracking())) {
          LLVM_DEBUG(dbgs() << "\t\tArg " << ArgIdx << " is NOT captured\n");
          continue;
        }

      auto *Func = const_cast<Function *>(CB->getFunction());
      const auto &TLI =
          MAM.getResult<FunctionAnalysisManagerModuleProxy>(M)
              .getManager()
              .getResult<TargetLibraryAnalysis>(*Func);
      bool Complete = true;
      const auto UnderlObjs = EscapeAnalysisInfo::getUnderlyingMayEscObjs(
          Arg, TLI, EscapeAnalysisInfo::MaxUnderlObjLookup, nullptr, &Complete);
      // An argument whose objects the walk cannot name may point anywhere.
      // (An empty but complete list is a null or undef argument, which names
      // nothing.)
      if (!Complete) {
        IsArgEscaped[ArgIdx] |= EscapeAnalysisInfo::ArgTDEscaped;
        continue;
      }
      // The bottom-up pass builds escape info only for the functions the call
      // graph reaches from its external node. A caller it never reached -- an
      // internal function nothing calls, which GlobalDCE deletes only after
      // this pass -- has none, and its call sites are still among F's. With
      // no evidence, the argument escapes.
      const auto EAIIt = FuncEscapeInfo.find(CB->getFunction());
      if (EAIIt == FuncEscapeInfo.end()) {
        IsArgEscaped[ArgIdx] |= EscapeAnalysisInfo::ArgTDEscaped;
        continue;
      }
      const EscapeAnalysisInfo &CallEAI = EAIIt->second;
      const Function *Caller = CB->getFunction();

      for (const auto &UnderlObj : UnderlObjs) {
        // The caller's answer for the object anywhere in the caller, not at
        // the call's block. A publication after the call -- a plain store in
        // a later block -- reaches the callee's accesses as well: another
        // thread can reach the object from then on, and nothing orders the
        // callee's accesses before its own. Asking at the call's block, as
        // this used to, missed it, and no later-escape rule covers accesses
        // made in another function (shape 33).
        auto checkEscapeStatus = [&](const ObjAndPath &OAP) {
          // The object itself: CONTENTS alone says only that what it held was
          // published, and a pointer the callee loads out of it counts as
          // escaped in the callee's own queries (isEscapedForBBTSan). But
          // what the callee stores there is published too: the argument
          // carries CONTENTS into the callee (getArgEscTopDownIPA), where a
          // pointer stored through it escapes.
          EscapeAnalysisInfo::EscReasonTy R;
          CallEAI.isEscapedInFuncIPA(Caller, OAP, &R);
          if (EscapeAnalysisInfo::reachesObject(R))
            IsArgEscaped[ArgIdx] |= EscapeAnalysisInfo::ArgTDEscaped;
          else if (R.any())
            IsArgEscaped[ArgIdx] |= EscapeAnalysisInfo::ArgTDContents;
          LLVM_DEBUG(dbgs() << "\t\tArg " << ArgIdx
                            << " (underl obj: " << *OAP.Obj << ") is escaped: "
                            << int(IsArgEscaped[ArgIdx]) << "\n");
          return bool(IsArgEscaped[ArgIdx] & EscapeAnalysisInfo::ArgTDEscaped);
        };

        if (UnderlObj.Loaded) {
          // A pointer the caller loaded from memory reaches what that memory
          // held, which the caller's recorded pointees do not bound (see
          // isEscapedForBBTSan): the argument escapes.
          IsArgEscaped[ArgIdx] |= EscapeAnalysisInfo::ArgTDEscaped;
        } else {
          checkEscapeStatus(UnderlObj);
        }

        if (IsArgEscaped[ArgIdx] & EscapeAnalysisInfo::ArgTDEscaped)
          break;
      }
    }
  }
}

bool EscapeAnalysisGlobalInfo::traverseCGBottomTop(
    CallGraph &CG, const SmallPtrSetImpl<const Function *> &RecursiveFuncs,
    SmallVector<std::vector<CallGraphNode *>> &SCCList) {
  // Main callgraph traversal
  for (auto It = scc_begin(&CG); !It.isAtEnd(); ++It) {
    const std::vector<CallGraphNode *> &SCC = *It;
    assert(!SCC.empty() && "SCC with no functions?");
    SCCList.push_back(SCC);

    bool Converged = false;
    while (!Converged) {
      Converged = true;
      for (const CallGraphNode *CGN : SCC) {
        Function *F = CGN->getFunction();
        if (!F || F->isDeclaration())
          continue;

        // Build escape summary for a function
        FuncEscapeInfo.erase(F);

        const auto &TLI = MAM.getResult<FunctionAnalysisManagerModuleProxy>(M)
                              .getManager()
                              .getResult<TargetLibraryAnalysis>(*F);

        const auto [It, Inserted] = FuncEscapeInfo.try_emplace(
            F,
            EscapeAnalysisInfo(*F, TLI, NonEscapingFuncs, IPABottomTopEscInfo));

        const auto &EAI = It->second;
        // For non-recursive functions, no need to iterate until convergence
        if ((SCC.size() == 1) && !RecursiveFuncs.contains(F)) {
          updIPAFuncEscInfo(F, EAI);
          break;
        }

        const auto PrevIPAFuncInfo = (*IPABottomTopEscInfo)[F];
        updIPAFuncEscInfo(F, EAI);

        if (PrevIPAFuncInfo != (*IPABottomTopEscInfo)[F]) {
          Converged = false;
          LLVM_DEBUG(dbgs() << "++++++ Func " << F->getName()
                            << " -- NOT Converging ++++++\n\n";
                     It->second.print(dbgs()););
        } else {
          LLVM_DEBUG(dbgs() << "++++++ Func " << F->getName()
                            << " -- Converging ++++++\n\n";);
        }
      }
    }
  }
  return false;
}

bool EscapeAnalysisGlobalInfo::isFuncPassedToObjCSelector(
    const Function *F) const {
  for (const GlobalVariable &GV : M.globals()) {
    if (GV.getName().starts_with("OBJC_SELECTOR_REFERENCES_") &&
        GV.hasInitializer()) {
      const auto *Initializer = GV.getInitializer();

      if (Initializer->getName() == "OBJC_METH_VAR_NAME_") {
        if (const auto *InitStr =
                dyn_cast<ConstantDataArray>(Initializer->getOperand(0))) {
          if (InitStr->isString() &&
              // Drop last \00 symbol in the func name in selector
              F->getName().contains(InitStr->getAsString().drop_back(1))) {
            return true;
          }
        }
      }
    }
  }
  return false;
}

void EscapeAnalysisGlobalInfo::traverseCGTopDown(
    const SmallVectorImpl<std::vector<CallGraphNode *>> &SCCList,
    const DenseMap<const Function *, SmallVector<const CallBase *>>
        &FuncCallSites,
    const SmallPtrSetImpl<const Function *> &RecursiveFuncs) {
  // Perform a top-down traversal of the call graph (from callers to callees)
  // and update argument escape status for each called function based on the
  // calling context of the caller functions.
  for (auto It = SCCList.rbegin(); It != SCCList.rend(); ++It) {
    const std::vector<CallGraphNode *> &SCC = *It;

    bool Converged = false;
    while (!Converged) {
      Converged = true;
      for (const CallGraphNode *CGN : SCC) {
        Function *F = CGN->getFunction();

        // We consider only localy defined, static functions
        if (!isLocalAndExactFunc(F) ||
            isNamedOutsideProgram(*F) ||
            isReachableOutsideIR(*F, ModuleAsm) ||
            // For now, conservatively skip all ObjC methods
            isFuncPassedToObjCSelector(F))
          continue;

        const auto &TLI = MAM.getResult<FunctionAnalysisManagerModuleProxy>(M)
                              .getManager()
                              .getResult<TargetLibraryAnalysis>(*F);

        LLVM_DEBUG(dbgs() << "\nIPATopDown Func: " << F->getName() << "\n");

        // For non-recursive functions, no need to iterate until convergence
        if ((SCC.size() == 1) && !RecursiveFuncs.contains(F)) {
          evalTopDownArgEscStatus(FuncCallSites, F);
          FuncEscapeInfo.erase(F);
          FuncEscapeInfo.try_emplace(
              F, EscapeAnalysisInfo(*F, TLI, NonEscapingFuncs, IPABottomTopEscInfo,
                                    IPATopDownArgEscInfo));
          break;
        }

        // Unless, check convergence
        const auto PrevIPAFuncInfoIt = IPATopDownArgEscInfo->find(F);
        SmallVector<uint8_t> PrevIPAFuncInfo;
        if (PrevIPAFuncInfoIt != IPATopDownArgEscInfo->end())
          PrevIPAFuncInfo = PrevIPAFuncInfoIt->second;
        else
          Converged = false;

        // Build escape summary for a function
        evalTopDownArgEscStatus(FuncCallSites, F);
        FuncEscapeInfo.erase(F);
        FuncEscapeInfo.try_emplace(
            F, EscapeAnalysisInfo(*F, TLI, NonEscapingFuncs,
                                  IPABottomTopEscInfo, IPATopDownArgEscInfo));

        if (Converged && (PrevIPAFuncInfo != (*IPATopDownArgEscInfo)[F]))
          Converged = false;
      }
    }
  }
}

void EscapeAnalysisGlobalInfo::readNonEscapingFuncs() {
  // See TsanUseAnalysisSummaries: reuse across modules is opt-in, and the file
  // is read from the same directory it is written to. Previously the write
  // went to tsan-logs/ and the read looked in the working directory, so this
  // path only ever fired on a file someone had put there by hand.
  if (!TsanUseAnalysisSummaries || TsanWholeProgram)
    return;

  std::ifstream WhiteListFile;
  if (!openSummary(WhiteListFile, FuncWhiteListFileName)) {
    LLVM_DEBUG(dbgs() << "No usable non-escaping-argument summary\n");
    return;
  }
  SummaryLoaded = true;

  std::string FuncLine;
  while (std::getline(WhiteListFile, FuncLine)) {
    if (FuncLine.empty())
      continue;

    // Check if the function definition contains arguments that don't escape
    const auto ColonPos = FuncLine.find(':');
    if (ColonPos == std::string::npos) {
      // No argument list. All arguments are not escpaping
      if (NonEscapingFuncs->find(FuncLine) == NonEscapingFuncs->end())
        (*NonEscapingFuncs)[FuncLine] = SmallSet<unsigned, 4>();
      continue;
    }

    // Parse argument
    std::string FuncName = FuncLine.substr(0, ColonPos);
    // A summary speaks only for externally visible functions.
    if (const Function *F = M.getFunction(FuncName); F && F->hasLocalLinkage())
      continue;
    std::istringstream ArgStream(FuncLine.substr(ColonPos + 1));
    unsigned ArgInd;
    SmallSet<unsigned, 4> NonEscapingArgs;

    while (ArgStream >> ArgInd)
      NonEscapingArgs.insert(ArgInd);

    // Store the function name along with its non-escaping arguments
    (*NonEscapingFuncs)[FuncName] = std::move(NonEscapingArgs);

    // If the function already exists in NonEscapingFuncs, update its arguments
    auto ExistingArgsIt = NonEscapingFuncs->find(FuncName);
    ExistingArgsIt->second.insert(NonEscapingArgs.begin(),
                                  NonEscapingArgs.end());
  }
  WhiteListFile.close();
}

std::ofstream EscapeAnalysisGlobalInfo::EscFuncsFile;

static std::string getFileNameFromPath(std::string Path) {
  std::replace(Path.begin(), Path.end(), '/', '_');
  return Path;
}

// At call time, not static-initialisation time: the directory is a
// command-line option.
static void createLogDir() {
  const std::string LogDir = tsanSummaryDir();
  std::error_code EC;
  if (!std::filesystem::exists(LogDir))
    if (!std::filesystem::create_directories(LogDir, EC) && EC)
      errs() << "Error creating directory " << LogDir << ": " << EC.message()
             << "\n";
}

EscapeAnalysisGlobalInfo::EscapeAnalysisGlobalInfo(CallGraph &CG, Module &M_,
                                                   ModuleAnalysisManager &MAM_)
    : M(M_), MAM(MAM_), ModuleAsm(collectModuleAsm(M_)) {
  DEBUG_WITH_TYPE(PRINT_ESCAPING_CALLEES,
    const auto FileName = tsanSummaryDir() + "/escaping_callees_" +
                          getFileNameFromPath(M.getName().str()) + ".txt";
    EscFuncsFile.open(FileName);
    if (!EscFuncsFile.is_open())
      dbgs() << "Warning: Could not open " << FileName << " for appending.\n"
  );

  readNonEscapingFuncs();

  // We do a bottom-up SCC traversal of the call graph.  In other words, we
  // visit all callees before callers (leaf-first).

  // This is needed to (conservatively) consider recursive calls and SCCs.
  // First, find all SCCs and set all pointer argument as escaped
  SmallPtrSet<const Function *, 8> RecursiveFuncs;
  traverseSCCsAndInitIPAEscInfo(CG, RecursiveFuncs);

  LLVM_DEBUG(printIPAFuncEscInfo(IPABottomTopEscInfo.get(), dbgs()));

  // We need it to traverse call graph in reverse (top-bottom) order later
  SmallVector<std::vector<CallGraphNode *>> SCCList;

  LLVM_DEBUG(dbgs() << "###################################################\n");
  LLVM_DEBUG(dbgs() << "####### IPA Bottom-Top Escape Analysis       ##### \n");
  LLVM_DEBUG(dbgs() << "###################################################\n");

  ////
  // First need to understand, how arguments can escape in calls. E.g.
  //   void foo(int *x) { bar(x); }
  //   void bar(int *y) { ... }
  // To understand, how x can escape in foo, we need to investigate
  // all calls with x as an argument. To this end, we traverse callgraph
  // from bar (callee) to foo (caller)
  traverseCGBottomTop(CG, RecursiveFuncs, SCCList);

  // For each function, get list of instruction calling it
  const auto FuncCallSites = getFuncToCallSitesMap();

  LLVM_DEBUG(dbgs() << "###################################################\n");
  LLVM_DEBUG(dbgs() << "######## IPA Top-Down Escape Analysis        ######\n");
  LLVM_DEBUG(dbgs() << "###################################################\n");

  ////
  // Then we try to understand how arguments can escape from functions
  // _being called_. E.g.
  // void foo(int *x) { ... }
  // void bar() { foo(y); }
  // To understand that, we traverse callgraph from top (callers, i.e. bar)
  // to bottom (calleee, i.e. foo)
  traverseCGTopDown(SCCList, FuncCallSites, RecursiveFuncs);

  LLVM_DEBUG(printArgEscStatus(););

  // As in SingleThreadedInfo: only the whole-program pass writes a summary.
  if (TsanUseAnalysisSummaries && TsanWholeProgram) {
    writeIPASummary();
    writeLibcallDefs();
  }

  DEBUG_WITH_TYPE(PRINT_ESCAPING_CALLEES,
      if (EscFuncsFile.is_open()) { EscFuncsFile.close(); });
}

/// For given pointer, get underlying objects, and get escape status for them
bool EscapeAnalysisGlobalInfo::isEscapedUndrlObjOrPointee(
    const Value *Addr, const TargetLibraryInfo &TLI, const BasicBlock *BB,
    EscapeAnalysisInfo::EscReasonTy &EscReason) {
  bool IsComplete = true;
  const SmallVector<UnderlObjTy> UnderlObjs =
      EscapeAnalysisInfo::getUnderlyingMayEscObjs(Addr, TLI,
                                                  EscapeAnalysisInfo::MaxUnderlObjLookup,
                                                  nullptr,
                                                  &IsComplete);
  // The object walk gave up: we do not know what this address refers to, so we
  // cannot claim it does not escape. Returning false here -- which an empty
  // list used to do silently -- dropped instrumentation for every access whose
  // base pointer the walk could not identify.
  if (!IsComplete) {
    LLVM_DEBUG(dbgs() << "isEscapedUndrlObjOrPointee: incomplete object list, "
                         "assuming escaped\n");
    EscReason = EscapeAnalysisInfo::OTHER;
    return true;
  }

  for (const UnderlObjTy &UnderlObj : UnderlObjs) {
    LLVM_DEBUG(dbgs() << "isEscapedUndrlObjOrPointee UnderlObj: "
                      << *UnderlObj.Obj << "\n");
    if (isEscapedForBBTSan(BB->getParent(), BB, UnderlObj, EscReason))
      return true;
  }
  return false;
}

bool EscapeAnalysisGlobalInfo::isEscapedForBBTSan(
    const Function *F, const BasicBlock *BB, const UnderlObjTy &UnderlObj,
    EscapeAnalysisInfo::EscReasonTy &EscReason) {
  const auto FEIIt = FuncEscapeInfo.find(F);
  // No summary for this function means no evidence that anything stays local,
  // which is the opposite of what returning false would say.
  if (FEIIt == FuncEscapeInfo.end())
    return true;
  if (EscapeAnalysisInfo::isNonConstGV(UnderlObj.Obj))
    return true;

  // Reasons accumulate over the object and each of its pointees. The
  // out-parameter used to be overwritten by every query, so an escaped slot
  // whose last visited pointee was local answered "not escaped".
  EscapeAnalysisInfo::EscReasonTy R;
  FEIIt->second.isEscapedForBBIPA(BB, UnderlObj, &R);
  EscReason |= R;

  // If object escapes by passing to a function, it doesn't matter whether
  // it's a pointer or not, because even pointer may escape through this
  // (but not only pointee object)
  if ((EscReason & EscapeAnalysisInfo::EscReasonTy(EscapeAnalysisInfo::PASSING_TO_CALL)).any())
    return true;

  // An access through a pointer loaded from memory reaches whatever that
  // memory held, and the recorded pointees say only what this function saw
  // stored there. That was trusted whenever it was not empty: one pointee
  // the function saw, in any field -- at -O1 and above every field, the
  // paths being byte offsets -- vouched for a pointer the caller or a callee
  // had put in another (`a->q = &l; *a->p = 1` wrote the caller's global,
  // judged by l). "Loaded" is also one bit however many loads the walk went
  // through, and a path is concatenated across them. So a loaded pointer
  // counts as escaped: what is not modelled is not trusted.
  if (UnderlObj.Loaded) {
    ++NumEAUnseenPointeeLoads;
    EscReason |= EscapeAnalysisInfo::EscReasonTy(EscapeAnalysisInfo::OTHER);
  }
  // CONTENTS alone: what the object holds escaped, the object did not.
  return EscapeAnalysisInfo::reachesObject(EscReason);
}

bool EscapeAnalysisGlobalInfo::isEscapedUndrlObjOrPointeeAnywhere(
    const Value *Addr, const TargetLibraryInfo &TLI, const Function *F,
    EscapeAnalysisInfo::EscReasonTy &EscReason) {
  bool IsComplete = true;
  const SmallVector<UnderlObjTy> UnderlObjs =
      EscapeAnalysisInfo::getUnderlyingMayEscObjs(
          Addr, TLI, EscapeAnalysisInfo::MaxUnderlObjLookup, nullptr,
          &IsComplete);
  if (!IsComplete) {
    EscReason = EscapeAnalysisInfo::OTHER;
    return true;
  }
  const auto FEIIt = FuncEscapeInfo.find(F);
  if (FEIIt == FuncEscapeInfo.end())
    return true;
  for (const UnderlObjTy &UnderlObj : UnderlObjs) {
    if (EscapeAnalysisInfo::isNonConstGV(UnderlObj.Obj))
      return true;
    EscapeAnalysisInfo::EscReasonTy R;
    FEIIt->second.isEscapedInFuncIPA(F, UnderlObj, &R);
    EscReason |= R;
    if ((EscReason & EscapeAnalysisInfo::EscReasonTy(EscapeAnalysisInfo::PASSING_TO_CALL)).any())
      return true;
    // As in isEscapedForBBTSan: a loaded pointer counts as escaped.
    if (UnderlObj.Loaded)
      EscReason |= EscapeAnalysisInfo::EscReasonTy(EscapeAnalysisInfo::OTHER);
    if (EscapeAnalysisInfo::reachesObject(EscReason))
      return true;
  }
  return false;
}

void EscapeAnalysisGlobalInfo::print(Module &M, raw_ostream &O) const {
  // One tracker for the whole printout. Printing a value on its own builds a
  // tracker that numbers the module's metadata first, which made this printer
  // take hours on a whole program built with -g (FFmpeg, 26 Sep: 97 % of the
  // time in SlotTracker).
  ModuleSlotTracker MST(&M);
  for (const Function &F : M) {
    if (!isLocalAndExactFunc(&F))
      continue;

    O << "Printing analysis 'Escape Analysis' for function '" << F.getName()
      << "':\n";
    // A function the call graph never reaches from its external node has no
    // escape info (see evalTopDownArgEscStatus); every query about it answers
    // "escaped".
    const auto It = FuncEscapeInfo.find(&F);
    if (It == FuncEscapeInfo.end()) {
      O << "  (not reached by the call graph: everything escapes)\n";
      continue;
    }
    It->second.print(O, &MST);
  }
}

ArrayRef<StringLiteral> llvm::eaToggleLibcalls() {
  static constexpr StringLiteral Names[] = {"memchr", "memcpy",  "memmove",
                                            "memset", "strcmp", "strlen"};
  return Names;
}

/// The toggled C-library names the program defines itself. Only a definition
/// in the linked IR is seen: one in assembly or in an object outside the IR
/// is not.
void EscapeAnalysisGlobalInfo::writeLibcallDefs() {
  createLogDir();
  const std::string FileName =
      tsanSummaryDir() + "/" + EALibcallDefsFileName;
  std::ofstream Out(FileName, std::ios::out);
  if (!Out.is_open()) {
    errs() << "Error opening summary file: " << FileName << "\n";
    return;
  }
  Out << summaryHeader();
  for (StringRef Name : eaToggleLibcalls()) {
    const Function *F = M.getFunction(Name);
    if (F && !F->isDeclaration())
      Out << Name.str() << "\n";
  }
}

void EscapeAnalysisGlobalInfo::writeIPASummary() {
  createLogDir();
  const auto SummaryFileName = tsanSummaryDir() + "/" + FuncWhiteListFileName;
  std::ofstream SummaryFile(SummaryFileName, std::ios::out);
  if (!SummaryFile.is_open()) {
    errs() << "Error opening summary file: " << SummaryFileName << "\n";
    return;
  }
  // Only externally visible functions, sorted: a local one is private to its
  // unit and llvm-link renames the clashing ones.
  SummaryFile << summaryHeader();
  std::vector<std::string> Lines;
  for (const auto &Entry : *IPABottomTopEscInfo) {
    if (!Entry.first->hasName() || Entry.first->hasLocalLinkage())
      continue;
    std::string Line;
    for (const auto &ArgEscapeEntry : Entry.second.ArgEscapes) {
      // The question is whether the callee lets the pointer escape; that an
      // argument aliases its caller's memory is what an argument is, not an
      // escape, and every pointer argument carries that bit.
      const auto Reason =
          ArgEscapeEntry.second &
          ~EscapeAnalysisInfo::EscReasonTy(
              EscapeAnalysisInfo::EscReasonBits::PTR_ARG_ALIASING);
      if (!Reason.none())
        continue;
      if (Line.empty())
        Line = Entry.first->getName().str() + ":";
      Line += " " + std::to_string(ArgEscapeEntry.first);
    }
    if (!Line.empty())
      Lines.push_back(Line);
  }
  llvm::sort(Lines);
  for (const auto &L : Lines)
    SummaryFile << L << "\n";
  SummaryFile.close();
}

AnalysisKey EscapeAnalysisGlobal::Key;

EscapeAnalysisGlobal::Result
EscapeAnalysisGlobal::run(Module &M, ModuleAnalysisManager &AM) {
  return EscapeAnalysisGlobalInfo(AM.getResult<CallGraphAnalysis>(M), M, AM);
}

PreservedAnalyses
EscapeAnalysisGlobalPrinterPass::run(Module &M,
                                     ModuleAnalysisManager &AM) const {
  OS << "Printing analysis 'Escape Analysis' for module '" << M.getName()
     << "':\n";
  AM.getResult<EscapeAnalysisGlobal>(M).print(M, OS);
  return PreservedAnalyses::all();
}

//===----------------------------------------------------------------------===//
// getUnderlyingObject infrastructure (taken and modified from ValueTracker.cpp)
//===----------------------------------------------------------------------===//

/// Check if it's GEP accessing the structure field
static bool isStructFieldGEP(const GEPOperator *GEP) {
  // First index is 0, the next ones corresponds the fields
  if ((GEP->getNumIndices() < 2) || !GEP->hasAllConstantIndices())
    return false;

  // Get the first index (after the pointer).
  // In the case of structure field access, the first index should usually be 0.
  Value *FirstIndex = GEP->getOperand(1);

  // Strip away potential type casts to get to the base value.
  FirstIndex = FirstIndex->stripPointerCasts();

  // Check if the first index is a constant 0.
  if (const auto *ConstIntFirstIndex = dyn_cast<ConstantInt>(FirstIndex)) {
    if (!ConstIntFirstIndex->isZero()) {
      return false; // First index is not 0, probably not a structure field
                    // access.
    }
  } else {
    return false; // First index is not a constant, not suitable for direct
                  // structure field access.
  }

  // Check the type of the pointer to which the GEP is applied.
  // It should be a pointer to a structure or a pointer to a pointer to a
  // structure, etc.
  Type *PtrType = GEP->getSourceElementType();

  // Check if the base type is a structure.
  if (isa<StructType>(PtrType))
    return true; // Looks like a structure field access.

  return false;
}

/// Get underlying object and record the path to the accessed field (if exists)
static const Value *getUnderlyingObjectWithPath(const Value *V,
                                                unsigned MaxLookup,
                                                SmallVector<unsigned> &Path,
                                                const TargetLibraryInfo &TLI) {
  if (!V->getType()->isPointerTy())
    return V;

  // Is all the indices are structure field accesses
  bool IsAllStructFieldIndices = true;
  for (unsigned Count = 0; MaxLookup == 0 || Count < MaxLookup; ++Count) {
    if (auto *GEP = dyn_cast<GEPOperator>(V)) {
      V = GEP->getPointerOperand();
      if (IsAllStructFieldIndices) {
        if (isStructFieldGEP(GEP)) {
          // if (Path == EmptyFieldPath)
          // Path = SmallVector<unsigned>();

          // Add indices from GEP to Path (except the very first index). The
          // walk goes from the outermost GEP inwards, so an inner GEP's
          // indices come first: appending them made `s.inner.f` through two
          // GEPs [f, inner], which does not overlap an escape recorded at
          // [inner], and did not match the same field through one GEP.
          SmallVector<unsigned> GEPIndices;
          for (unsigned i = 2; i < GEP->getNumOperands(); ++i) {
            const auto *ConstIntIndex = cast<ConstantInt>(GEP->getOperand(i));
            GEPIndices.push_back(ConstIntIndex->getZExtValue());
          }
          Path.insert(Path.begin(), GEPIndices.begin(), GEPIndices.end());
        } else {
          if (Path != EmptyFieldPath)
            Path = EmptyFieldPath;
          IsAllStructFieldIndices = false;
        }
      }
    } else if (Operator::getOpcode(V) == Instruction::BitCast ||
               Operator::getOpcode(V) == Instruction::AddrSpaceCast ||
               Operator::getOpcode(V) == Instruction::Freeze) {
      V = cast<Operator>(V)->getOperand(0);
      if (!V->getType()->isPointerTy())
        return V;
    } else if (auto *GA = dyn_cast<GlobalAlias>(V)) {
      if (GA->isInterposable())
        return V;
      V = GA->getAliasee();
    } else {
      if (auto *PHI = dyn_cast<PHINode>(V)) {
        // Look through single-arg phi nodes created by LCSSA.
        if (PHI->getNumIncomingValues() == 1) {
          V = PHI->getIncomingValue(0);
          continue;
        }
      } else if (auto *Call = dyn_cast<CallBase>(V)) {
        // CaptureTracking can know about special capturing properties of some
        // intrinsics like launder.invariant.group, that can't be expressed with
        // the attributes, but have properties like returning aliasing pointer.
        // Because some analysis may assume that nocaptured pointer is not
        // returned from some special intrinsic (because function would have to
        // be marked with returns attribute), it is crucial to use this function
        // because it should be in sync with CaptureTracking. Not using it may
        // cause weird miscompilations where 2 aliasing pointers are assumed to
        // noalias.
        if (auto *RP = getArgumentAliasingToReturnedPointer(Call, false)) {
          V = RP;
          continue;
        }
        // A library call that returns a pointer into one of its arguments
        // (strchr, strcpy, memcpy, fgets, realloc, ...) is not an object of
        // its own: the result is that argument's memory at an offset the
        // analysis does not know, so the walk continues from the argument
        // and the path is the whole object. Left as an object, the result
        // was an "escaped call" register: storing it to a global published
        // nothing, and the buffer's later accesses were elided while a
        // thread wrote it through the published pointer (shape 21).
        if (const Value *Arg =
                EscapeAnalysisInfo::getLibCallArgReturnedInto(Call, TLI)) {
          V = Arg;
          Path = EmptyFieldPath;
          IsAllStructFieldIndices = false;
          continue;
        }
      }

      return V;
    }
    assert(V->getType()->isPointerTy() && "Unexpected operand type!");
  }
  return V;
}

/// Wrapper around getUnderlyingObject to look through loads
static UnderlObjTy getUnderlObjThroughLoads(const Value *&P,
                                            const unsigned MaxLookup,
                                            const TargetLibraryInfo &TLI) {
  SmallVector<unsigned> Path;
  bool LoadInstFlag = false;
  while (true) {
    P = getUnderlyingObjectWithPath(P, MaxLookup, Path, TLI);
    if (const auto *Load = dyn_cast<LoadInst>(P)) {
      P = Load->getPointerOperand();
      LoadInstFlag = true;
      // The fields walked so far are fields of the object the loaded pointer
      // points to, not of the slot it was loaded from: the slot's path starts
      // afresh (it used to run on, so `s.b->z` read the pointees of s at the
      // concatenated path).
      Path.clear();
    } else {
      return {{P, Path}, LoadInstFlag}; // INFO: Path
    }
  }
}

/// This method is similar to getUnderlyingObject except that it can
/// look through phi and select instructions and return multiple objects.
///
/// This is slightly modified version from ValueTracking.cpp. The differences:
/// 1. Pass through LoadInst to get the original loaded object.
/// 2. Ignore phi invariant check.
static void
getUnderlObjsWithoutPHIInvCheck(const Value *V,
                                SmallVectorImpl<UnderlObjTy> &Objects,
                                const unsigned MaxLookup,
                                const TargetLibraryInfo &TLI,
                                bool Loaded = false) {
  std::set<std::pair<ObjAndPath, bool>> Visited;
  SmallVector<UnderlObjTy> Worklist;
  Worklist.push_back({{V, EmptyFieldPath}, Loaded}); // INFO: Path
  do {
    const UnderlObjTy Item = Worklist.pop_back_val();
    const Value *Obj = Item.Obj;
    UnderlObjTy UO = getUnderlObjThroughLoads(Obj, MaxLookup, TLI);
    // A pointer loaded through a select or phi of addresses is still a
    // loaded pointer once the walk reaches the objects those addresses point
    // into: `**(c ? &x->p : &y->p)` accesses what x->p or y->p holds, not x
    // or y. The flag was dropped here, so the access was judged as one to x
    // and y themselves -- fresh, unescaped blocks -- and elided although it
    // wrote whatever they held, a global another thread wrote (shape 45).
    UO.Loaded |= Item.Loaded;

    // One entry per object, field path and loadedness: the same object
    // reached again through another field, or loaded from where it was
    // accessed directly before, is another question about it.
    if (!Visited.insert({UO, UO.Loaded}).second)
      continue;

    // INFO use "&" operator for LoadFlag to combine loads
    if (auto *SI = dyn_cast<SelectInst>(UO.Obj)) {
      Worklist.push_back({{SI->getTrueValue(), EmptyFieldPath}, UO.Loaded}); // INFO: Path
      Worklist.push_back({{SI->getFalseValue(), EmptyFieldPath}, UO.Loaded}); // INFO: Path
      continue;
    }

    if (auto *PN = dyn_cast<PHINode>(UO.Obj)) {
      // In original function, we check here whether PHI is invariant during
      // the loop. In this version, we are conservative and ignore it.
      // append_range(Worklist, PN->incoming_values());
      for (const Value *Incoming : PN->incoming_values())
        Worklist.push_back({{Incoming, EmptyFieldPath}, UO.Loaded}); // INFO: Path;
      continue;
    }

    Objects.push_back(UO);
  } while (!Worklist.empty());
}

static cl::opt<bool> ClEAIntAddConstantOnly(
    "tsan-ea-int-add-constant-only", cl::init(true), cl::Hidden,
    cl::desc("The walk from an inttoptr back to its object follows an add "
             "only past a constant addend. Off only to measure what this "
             "costs: off, it also follows past a multiplied value or a phi, "
             "and can miss a pointer the addend carries"));

/// The escape analysis' part of a summary header (SummaryRulesPrefix): the
/// rule version, bumped whenever a verdict a summary records can change, and
/// the flags that change verdicts. ea=2: a call that may send what it reads
/// through an operand publishes it (EA-P5..P7).
std::string llvm::eaSummaryRules() {
  auto B = [](bool V) { return V ? "1" : "0"; };
  return std::string("ea=2") +
         " unknown-operand-is-top=" + B(ClEAUnknownTop) +
         " integer-copies-escape=" + B(ClEAIntegerCopiesEscape) +
         " flow-insensitive=" + B(ClEAFlowInsensitive) +
         " top-escapes-args=" + B(ClEATopEscapesArgs) +
         " int-add-constant-only=" + B(ClEAIntAddConstantOnly) +
         (ClEAContentsEscape ? " contents-escape=1" : "");
}

/// This is the function that does the work of looking through basic
/// ptrtoint+arithmetic+inttoptr sequences.
static const Value *getUnderlyingObjectFromInt(const Value *V) {
  do {
    if (const Operator *U = dyn_cast<Operator>(V)) {
      // If we find a ptrtoint, we can transfer control back to the
      // regular getUnderlyingObjectFromInt.
      if (U->getOpcode() == Instruction::PtrToInt)
        return U->getOperand(0);
      // Only an add of a constant keeps the base object in operand 0. The
      // heuristic this came from (BasicAA's) also followed operand 0 past a
      // multiplied value or a phi, "because callers only care when the result
      // is identifiable": right for alias analysis, wrong for escape. There
      // the addend may carry the pointer -- base + (uintptr_t)p through a phi
      // -- and following operand 0 alone named base's object as a complete
      // list, so p's publication was lost (audit A14's M1). Anything but a
      // constant addend stops here; the caller finds no pointer and treats the
      // value as unresolvable.
      if (U->getOpcode() != Instruction::Add ||
          (!isa<ConstantInt>(U->getOperand(1)) &&
           (ClEAIntAddConstantOnly ||
            (Operator::getOpcode(U->getOperand(1)) != Instruction::Mul &&
             !isa<PHINode>(U->getOperand(1))))))
        return V;
      V = U->getOperand(0);
    } else {
      return V;
    }
    assert(V->getType()->isIntegerTy() && "Unexpected operand type!");
  } while (true);
}

/// This is a wrapper around getUnderlyingObjects and adds support for basic
/// ptrtoint+arithmetic+inttoptr sequences.
/// It returns false if unidentified object is found in getUnderlyingObjects.
static bool getUnderlObjsForCodeGenWithoutPHIInvCheck(
    const Value *V, const TargetLibraryInfo &TLI,
    SmallVectorImpl<UnderlObjTy> &Objects, const unsigned MaxLookup,
    std::shared_ptr<EscapeAnalysisInfo::IPABottomTopMap> IPAFuncEscInfo) {
  std::set<std::pair<ObjAndPath, bool>> Visited;
  SmallVector<std::pair<const Value *, bool>, 4> Working(1, {V, false});
  do {
    const auto [WV, WLoaded] = Working.pop_back_val();

    SmallVector<UnderlObjTy> Objs;
    getUnderlObjsWithoutPHIInvCheck(WV, Objs, MaxLookup, TLI, WLoaded);

    for (const UnderlObjTy &UO : Objs) {
      if (!Visited.insert({UO, UO.Loaded}).second)
        continue;
      if (Operator::getOpcode(UO.Obj) == Instruction::IntToPtr) {
        const Value *OWithoutCast =
            getUnderlyingObjectFromInt(cast<User>(UO.Obj)->getOperand(0));

        // Pass through loads
        const auto UnderlObj =
            getUnderlObjThroughLoads(OWithoutCast, MaxLookup, TLI);

        // An integer loaded from memory and cast back to a pointer is a
        // loaded pointer: `*(int *)r->addr` accesses what r->addr holds, not
        // r. The flag used to be dropped here (shape 45).
        if (UnderlObj.Obj->getType()->isPointerTy() ||
            isa<PHINode>(UnderlObj.Obj)) {
          Working.push_back({UnderlObj.Obj, UO.Loaded || UnderlObj.Loaded});
          continue;
        }
      }

      // If getUnderlyingObjects fails to find an identifiable object,
      // getUnderlyingObjectsForCodeGen also fails for safety.
      // An object the walk cannot vouch for: not an identified object, not an
      // argument, not a call result. A pointer-returning call is always an
      // object -- fresh memory if its callee returns nothing escaped (then it
      // is tracked like an alloca), an escaped call otherwise (getExtObjStatus
      // says so). It used to count as unresolvable whenever the callee
      // returned fresh memory, which dropped the publication of such memory
      // in the transfer function and, once an unresolvable operand meant
      // "anything", poisoned whole functions.
      // Null and undef are not objects: nothing is reached through them, so
      // a store, call or return of one publishes nothing. They used to count
      // as unresolvable (34,030 of the 59,028 unresolved operands on
      // sqlite3.c were null), and an unresolvable operand means "anything".
      if (isa<ConstantPointerNull>(UO.Obj) || isa<UndefValue>(UO.Obj))
        continue;
      // Nor is constant data (a zeroinitializer <4 x ptr> that SLP stores,
      // a vector of globals' addresses): a constant can name only globals,
      // which are escaped already, never a local.
      if (isa<Constant>(UO.Obj) && !UO.Obj->getType()->isPointerTy())
        continue;
      // A walk that went through an integer -- an inttoptr of a phi of i64
      // values -- can end at an integer argument or an i64 call result. That
      // is not an object; accepted as one it counted as local (an integer is
      // not external to getExtObjStatus), and a write through the address it
      // held, to a global, was elided.
      if (!UO.Obj->getType()->isPointerTy() ||
          (!isIdentifiedObject(UO.Obj) && !isa<Argument>(UO.Obj) &&
           !isa<CallBase>(UO.Obj))) {
        LLVM_DEBUG(dbgs() << "UNRESOLVED-OBJ " << *UO.Obj << "\n");
        if (isa<IntToPtrInst>(UO.Obj)) ++NumEAUnresolvedIntToPtr;
        else if (isa<ConstantPointerNull>(UO.Obj)) ++NumEAUnresolvedNull;
        else if (isa<UndefValue>(UO.Obj)) ++NumEAUnresolvedUndef;
        else if (isa<ConstantExpr>(UO.Obj)) ++NumEAUnresolvedConstExpr;
        else if (isa<PHINode>(UO.Obj)) ++NumEAUnresolvedPHI;
        else if (isa<SelectInst>(UO.Obj)) ++NumEAUnresolvedSelect;
        else if (isa<LoadInst>(UO.Obj)) ++NumEAUnresolvedLoad;
        else if (isa<ExtractValueInst>(UO.Obj)) ++NumEAUnresolvedExtractValue;
        else if (isa<GetElementPtrInst>(UO.Obj)) ++NumEAUnresolvedGEP;
        else ++NumEAUnresolvedOther;
        Objects.clear();
        return false;
      }
      Objects.push_back(UO);
    }
  } while (!Working.empty());
  return true;
}

/// Recuresively search in the instruction for the underlying objects which
/// may escape
SmallVector<UnderlObjTy> EscapeAnalysisInfo::getUnderlyingMayEscObjs(
    const Value *V, const TargetLibraryInfo &TLI, const unsigned MaxLookup,
    std::shared_ptr<IPABottomTopMap> IPAFuncEscInfo, bool *IsComplete) {
  SmallVector<UnderlObjTy> UnderlObjs;
  const bool Complete = getUnderlObjsForCodeGenWithoutPHIInvCheck(
      V, TLI, UnderlObjs, MaxLookup, IPAFuncEscInfo);
  if (IsComplete)
    *IsComplete = Complete;
  LLVM_DEBUG(dbgs() << "\tgetUnderlyingMayEscObjects for " << *V << "\n");
  LLVM_DEBUG(if (!UnderlObjs.empty()) {
    dbgs() << "\tgetUnderlyingMayEscObjects:";
    for (const auto &Obj : UnderlObjs) {
      dbgs() << "\t\t" << *Obj.Obj << "\n\t\t\tPath: ";
      if (Obj.Path != EmptyFieldPath)
        for (unsigned Index : Obj.Path)
          dbgs() << Index << " ";
      else
        dbgs() << "None";
      dbgs() << "\n";
    }
  } else dbgs() << "\tgetUnderlyingMayEscObjects -- empty\n";);
  return UnderlObjs;
}
