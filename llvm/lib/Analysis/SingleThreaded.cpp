//==- SingleThreaded.cpp --==//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements single-threaded/multiple threaded analysis
//
//===----------------------------------------------------------------------===//

#include "llvm/Analysis/SingleThreaded.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Analysis/TsanLibFacts.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MD5.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/TargetParser/Triple.h"

#include <filesystem>
#include <fstream>
#include <optional>
#include <vector>

using namespace llvm;

#define DEBUG_TYPE "single-threaded"

cl::opt<bool> llvm::TsanUseAnalysisSummaries(
    "tsan-use-analysis-summaries", cl::init(true), cl::Hidden,
    cl::desc("Seed the TSan analyses from the summaries the whole-program "
             "pass (-tsan-whole-program) wrote for this program, read from "
             "-tsan-summary-dir under -tsan-summary-id. A compile that names "
             "no id reads nothing and gets the per-unit verdicts; only the "
             "whole-program pass writes a summary."));

cl::opt<bool> llvm::TsanWholeProgram(
    "tsan-whole-program", cl::init(false), cl::Hidden,
    cl::desc("The module is the whole program: external linkage does not by "
             "itself make a function multi-threaded, a variable writable "
             "elsewhere, or a mutex releasable elsewhere. For the linked IR "
             "the summaries are produced from; unsound for a per-unit "
             "compile."));

static cl::opt<bool> ClSummaryLocalGlobals(
    "tsan-summary-local-globals", cl::init(false), cl::Hidden,
    cl::desc("Carry read-only globals with local linkage (C statics) in the "
             "whole-program summary, keyed by their compile unit's file and "
             "source name from the debug info, and let a per-unit compile "
             "that also has this flag take them. Without it only externally "
             "visible globals are carried. A key two globals share is left "
             "out on both sides."));

static cl::opt<std::string> ClExternalSymbols(
    "tsan-external-symbols", cl::init(""), cl::Hidden,
    cl::desc("Required with -tsan-whole-program: a file of the symbol names "
             "code outside the program may name (plugins' imports from the "
             "executable, what hand-written assembly calls), one per line "
             "after the header line '# tsan-external-symbols v1'; `nm` output "
             "is accepted. A listed function keeps unknown callers and a "
             "listed variable unknown accesses, as without "
             "-tsan-whole-program. For a program nothing outside names, the "
             "header alone"));

/// The first line of every -tsan-external-symbols file. "Nothing outside the
/// program names anything" is this line alone, so that it is always said on
/// purpose.
static constexpr StringLiteral ExternalSymbolsHeader =
    "# tsan-external-symbols v1";

cl::opt<std::string> llvm::TsanSummaryId(
    "tsan-summary-id", cl::init(""), cl::Hidden,
    cl::desc("Provenance stamp written into summaries and required to match "
             "when reading them"));

static cl::opt<std::string> ClSummaryDir(
    "tsan-summary-dir", cl::init("tsan-logs"), cl::Hidden,
    cl::desc("Directory the analysis summaries are written to and read from"));

/// Names the user vouches for on top of the built-in thread-free list -- a
/// project's own library that is known never to start a thread (libevent's
/// event_* API, say). Exact names. The default list stays sound on its own;
/// a name here is the user's responsibility, and a known creator cannot be
/// overridden.
static cl::list<std::string> ClThreadFreeNames(
    "tsan-thread-free-names", cl::CommaSeparated, cl::Hidden,
    cl::desc("Additional exact names of functions known not to start a "
             "thread, for the single-threaded-context analysis"));

/// SWMR's thread-root rule: a global written while other threads already run
/// is still read-only for the threads that read it if every write happens
/// before each of them is created and no thread alive at a write can reach
/// the global. Indirect calls reach only the address-taken functions of their
/// own function type (A2).
static cl::opt<bool> ClSWMRThreadRoots(
    "tsan-swmr-thread-roots", cl::init(false), cl::Hidden,
    cl::desc("SWMR: also accept a global whose every write precedes the "
             "creation of each thread that can reach it (A2)"));

std::string llvm::tsanSummaryDir() { return ClSummaryDir; }

static const StringSet<> &externalSymbols();

/// The MD5 of -tsan-external-symbols' names, which a summary records, or
/// "none" without a list. The sorted set of names, not the file's bytes: the
/// same list in another order (sorted under another locale) is the same list.
static std::string externalSymbolsDigest() {
  if (ClExternalSymbols.empty())
    return "none";
  std::vector<std::string> Names;
  for (const auto &E : externalSymbols())
    Names.push_back(E.getKey().str());
  llvm::sort(Names);
  MD5 Hash;
  for (const std::string &N : Names) {
    Hash.update(N);
    Hash.update("\n");
  }
  MD5::MD5Result Result;
  Hash.final(Result);
  return std::string(Result.digest().str());
}

/// The rules line of every summary: EA's terms, and the thread-root rule when
/// it is on. Its verdicts reach st_summary.txt, so a compile without the rule
/// must not take a summary written with it (audit A37, L3).
/// The term's value is the rule's version: 2 since audit A37b's changes (N1,
/// N4), so a summary an earlier rule wrote is not taken.
static std::string summaryRules() {
  return eaSummaryRules() + (ClSWMRThreadRoots ? " swmr-thread-roots=2" : "");
}

/// A summary this compile cannot use is ignored with a warning; under this flag
/// the compile fails instead. A timed build passes it: an ignored summary drops
/// every verdict it carries (EA and LO as well), and with a warning only, an
/// arm would silently lose them (audit A37b).
static cl::opt<bool> ClSummaryMismatchFatal(
    "tsan-summary-mismatch-fatal", cl::init(false), cl::Hidden,
    cl::desc("Fail the compile when a summary cannot be used (another id, "
             "rules or external-symbols list) instead of ignoring it"));

static bool summaryMismatch(const Twine &Msg) {
  if (ClSummaryMismatchFatal)
    report_fatal_error("tsan summary: " + Msg, /*gen_crash_diag=*/false);
  errs() << "warning: ignoring " << Msg << "\n";
  return false;
}

std::string llvm::summaryHeader() {
  return SummaryIdPrefix + TsanSummaryId + "\n" + SummaryFlagsPrefix +
         "whole-program=" + (TsanWholeProgram ? "1" : "0") +
         " external-symbols=" + ClExternalSymbols.getValue() +
         " external-symbols-md5=" + externalSymbolsDigest() +
         (ClSummaryLocalGlobals ? " summary-local-globals=1" : "") + "\n" +
         SummaryRulesPrefix + summaryRules() + "\n";
}

/// The names in -tsan-external-symbols, read once; only -tsan-whole-program
/// reads them. The file starts with ExternalSymbolsHeader. After it, a line is
/// a name, or a line of `nm`'s default output: "value type name", or "type
/// name" for an undefined symbol, where type is one letter; a version suffix
/// `@...` is dropped. Blank lines and `#` comments are skipped. Anything else
/// -- another `nm` format, demangled names -- is an error, as is a list that
/// cannot be read, one without the header (an empty file from a failed `nm`,
/// say), and -tsan-whole-program with no list at all: each, taken for fewer
/// names, would claim that nothing outside the program names what it does.
static const StringSet<> &externalSymbols() {
  static const StringSet<> Names = [] {
    if (ClExternalSymbols.empty())
      report_fatal_error("tsan: -tsan-whole-program needs "
                         "-tsan-external-symbols: the names code outside the "
                         "program may use, or the line '" +
                             Twine(ExternalSymbolsHeader) +
                             "' alone if there are none",
                         /*gen_crash_diag=*/false);
    StringSet<> S;
    auto fail = [](const Twine &Why) {
      report_fatal_error("tsan: -tsan-external-symbols file '" +
                             Twine(ClExternalSymbols.getValue()) +
                             "': " + Why,
                         /*gen_crash_diag=*/false);
    };
    ErrorOr<std::unique_ptr<MemoryBuffer>> Buf =
        MemoryBuffer::getFile(ClExternalSymbols.getValue(), /*IsText=*/true);
    if (!Buf)
      fail(Buf.getError().message());
    SmallVector<StringRef, 0> Lines;
    (*Buf)->getBuffer().split(Lines, '\n');
    bool SawHeader = false;
    for (StringRef Line : Lines) {
      StringRef L = Line.trim();
      if (L.empty())
        continue;
      if (!SawHeader) {
        if (L != ExternalSymbolsHeader)
          fail("the first line must be '" + Twine(ExternalSymbolsHeader) +
               "'");
        SawHeader = true;
        continue;
      }
      if (L.starts_with("#"))
        continue;
      SmallVector<StringRef, 4> Fields;
      L.split(Fields, ' ', -1, /*KeepEmpty=*/false);
      for (StringRef &F : Fields)
        F = F.trim("\t");
      StringRef Name;
      if (Fields.size() == 1 && !Fields[0].contains('\t'))
        Name = Fields[0];
      else if ((Fields.size() == 2 || Fields.size() == 3) &&
               Fields[Fields.size() - 2].size() == 1)
        Name = Fields.back();
      else
        fail("cannot read line '" + L + "' (one name, or nm's default "
             "format)");
      Name = Name.split('@').first;
      // A symbol name, mangled or C, has none of these; a demangled one may.
      if (Name.empty() || Name.find_first_of("\t()<>,:") != StringRef::npos)
        fail("cannot read line '" + L + "' (one name, or nm's default "
             "format)");
      S.insert(Name);
    }
    if (!SawHeader)
      fail("empty; a program nothing outside names has the line '" +
           Twine(ExternalSymbolsHeader) + "' alone");
    return S;
  }();
  return Names;
}

bool llvm::isNamedOutsideProgram(const GlobalValue &GV, bool CountEntry) {
  if (GV.hasLocalLinkage())
    return false;
  // The C runtime calls main, whatever the program's IR holds, and hands it
  // arrays the libc keeps too: glibc's environ is main's envp. So main has a
  // caller outside even a whole program's IR, and its arguments are not only
  // what the program passes.
  if (CountEntry && isa<Function>(GV) && GV.getName() == "main")
    return true;
  return !TsanWholeProgram || externalSymbols().contains(GV.getName());
}

bool llvm::tsanSummaryMismatchFatal() { return ClSummaryMismatchFatal; }

bool llvm::openSummary(std::ifstream &In, const std::string &FileName) {
  // A summary is read only under an id the build names, and the same one it
  // was written under. The directory is relative to the working directory by
  // default: without an id, a summary some other build left there (another
  // program, another compiler) would pass the check below as easily as the
  // one this build made.
  //
  // Under -tsan-summary-mismatch-fatal a compile that reads summaries must
  // find this one: a wrong directory or a missing id would drop every verdict
  // silently (audit A37c, C4). The whole-program run that writes it is the
  // one compile that may find none.
  const bool MustFind = ClSummaryMismatchFatal && !TsanWholeProgram;
  if (TsanSummaryId.empty()) {
    if (MustFind)
      summaryMismatch("no -tsan-summary-id to read " + FileName + " under");
    return false;
  }
  In.open(tsanSummaryDir() + "/" + FileName);
  if (!In.is_open()) {
    if (MustFind)
      summaryMismatch(FileName + ": not found in " + tsanSummaryDir());
    return false;
  }
  std::string First;
  std::getline(In, First);
  const std::string Id = First.rfind(SummaryIdPrefix, 0) == 0
                             ? First.substr(SummaryIdPrefix.size())
                             : std::string();
  if (Id != TsanSummaryId.getValue()) {
    In.close();
    return summaryMismatch(FileName + ": written with summary id '" + Id +
                           "', this compile uses '" + TsanSummaryId + "'");
  }
  // The flags line records the external-symbols list the summary was made
  // with, by its contents. A compile that has a list must not load results
  // computed under another one, a summary rerun into the same directory with
  // a new list included: they would claim what the new list forbids. A compile
  // without a list, a per-unit build reading the summaries, takes them as they
  // are.
  std::string Digest = "none";
  std::string Rules;
  while (In.peek() == '#') {
    std::string Line;
    std::getline(In, Line);
    if (Line.rfind(SummaryRulesPrefix, 0) == 0)
      Rules = Line.substr(SummaryRulesPrefix.size());
    if (Line.rfind(SummaryFlagsPrefix, 0) != 0)
      continue;
    const StringRef Key = "external-symbols-md5=";
    const size_t P = Line.find(Key.str());
    if (P != std::string::npos)
      Digest = StringRef(Line).substr(P + Key.size()).split(' ').first.str();
  }
  // Results computed under another analysis rule, or other verdict-changing
  // flags, are not this compile's: ignore them (a missing line included).
  if (Rules != summaryRules()) {
    In.close();
    return summaryMismatch(FileName + ": written under rules '" + Rules +
                           "', this compile uses '" + summaryRules() + "'");
  }
  if (!ClExternalSymbols.empty() && Digest != externalSymbolsDigest()) {
    In.close();
    return summaryMismatch(FileName +
                           ": written with another -tsan-external-symbols list");
  }
  return true;
}



const char *SingleThreadedInfo::toString(FuncContext FC) {
  switch (FC) {
  case FuncContext::ThreadCreator:
    return "ThreadCreator";
  case FuncContext::MultiThreaded:
    return "MultiThreaded";
  case FuncContext::SingleThreaded:
    return "SingleThreaded";
  }
  return "Unknown";
}

bool llvm::collectAccessingInstrs(const Value *V,
                                  SmallVectorImpl<const Instruction *> &Out,
                                  SmallPtrSetImpl<const Value *> &Visited) {
  if (!Visited.insert(V).second)
    return true;
  bool Complete = true;
  for (const User *U : V->users()) {
    if (const auto *I = dyn_cast<Instruction>(U))
      Out.push_back(I);
    else if (isa<ConstantExpr>(U) || isa<GlobalAlias>(U) ||
             isa<ConstantAggregate>(U))
      // A cast or address computation over the address, an alias of the
      // global, or a constant struct, array or vector carrying the address:
      // whatever uses these uses the address.
      Complete &= collectAccessingInstrs(U, Out, Visited);
    else
      // Another global's initializer (`@slot = global ptr @g`, directly or
      // inside an aggregate; llvm.used) or a constant this walk does not
      // model. The address is in memory any thread can load, and every
      // access through the loaded pointer is one this list never sees. Such
      // users were dropped silently, so a global published this way still
      // counted as read-only (SWMR) or lock-protected (LO), and a thread's
      // write through the published pointer raced unreported (shape 20).
      Complete = false;
  }
  return Complete;
}

/// Whether constant \p V is \p GV or is built from its address.
static bool constantMentions(const Value *V, const GlobalValue &GV) {
  if (V == &GV)
    return true;
  const auto *C = dyn_cast<Constant>(V);
  if (!C || isa<GlobalValue>(C))
    return false;
  return any_of(C->operands(),
                [&](const Use &Op) { return constantMentions(Op.get(), GV); });
}

bool llvm::storesAddressOf(const StoreInst &SI, const GlobalValue &GV) {
  return constantMentions(SI.getValueOperand(), GV);
}

/// Whether \p V is \p GV, an alias of it, or a constant built from either.
static bool mentionsThroughAliases(const Value *V, const GlobalValue &GV) {
  if (const auto *GA = dyn_cast<GlobalAlias>(V))
    return GA->getAliasee() &&
           mentionsThroughAliases(GA->getAliasee()->stripPointerCasts(), GV);
  if (constantMentions(V, GV))
    return true;
  const auto *C = dyn_cast<Constant>(V);
  return C && !isa<GlobalValue>(C) &&
         any_of(C->operands(), [&](const Use &Op) {
           return mentionsThroughAliases(Op.get(), GV);
         });
}

/// How a direct call to a library function uses global \p GV, when the
/// global's address reaches the call only as arguments (TsanLibFacts.def,
/// ArgMemOnly): LibCallUse::Read if the callee writes through none of those
/// arguments, LibCallUse::Write if it may, LibCallUse::Escape otherwise --
/// any other callee, the address as the callee or in a bundle, or a pointer
/// result the program uses (it may point into the global, and the accesses
/// through it are not uses of the global this analysis lists).
enum class LibCallUse { Escape, Read, Write };
static LibCallUse libCallUse(const CallBase &CB, const GlobalValue &GV) {
  const Function *F = CB.getCalledFunction();
  if (!F || CB.getFunctionType() != F->getFunctionType() ||
      !tsanlib::has(*F, tsanlib::ArgMemOnly))
    return LibCallUse::Escape;
  if (F->getReturnType()->isPointerTy() && !CB.use_empty())
    return LibCallUse::Escape;
  const unsigned Writes = tsanlib::writesArgsOf(*F);
  const unsigned NumFixed = F->getFunctionType()->getNumParams();
  bool Written = false, Seen = false;
  for (const Use &U : CB.operands()) {
    if (!mentionsThroughAliases(U.get(), GV))
      continue;
    if (!CB.isArgOperand(&U))
      return LibCallUse::Escape;
    Seen = true;
    const unsigned I = CB.getArgOperandNo(&U);
    Written |= I < NumFixed ? bool((Writes >> I) & 1)
                            : bool(Writes & tsanlib::WritesVarArgs);
  }
  if (!Seen)
    return LibCallUse::Escape;
  return Written ? LibCallUse::Write : LibCallUse::Read;
}

std::string llvm::collectModuleAsm(const Module &M) {
  std::string Asm = M.getModuleInlineAsm();
  for (const Function &F : M)
    for (const Instruction &I : instructions(F))
      if (const auto *CB = dyn_cast<CallBase>(&I))
        if (const auto *IA = dyn_cast<InlineAsm>(CB->getCalledOperand())) {
          Asm += '\n';
          Asm += IA->getAsmString();
        }
  return Asm;
}

/// Whether assembler text \p Asm names the symbol \p Name as a whole
/// identifier.
static bool asmNamesSymbol(StringRef Asm, StringRef Name) {
  if (Name.empty())
    return false;
  auto IsIdentChar = [](char C) {
    return isAlnum(C) || C == '_' || C == '.' || C == '$';
  };
  for (size_t Pos = Asm.find(Name); Pos != StringRef::npos;
       Pos = Asm.find(Name, Pos + 1)) {
    const size_t End = Pos + Name.size();
    if ((Pos == 0 || !IsIdentChar(Asm[Pos - 1])) &&
        (End == Asm.size() || !IsIdentChar(Asm[End])))
      return true;
  }
  return false;
}

bool llvm::isReachableOutsideIR(const GlobalValue &GV, StringRef ModuleAsm) {
  if (GV.hasSection() || asmNamesSymbol(ModuleAsm, GV.getName()))
    return true;
  SmallVector<const Value *, 8> Work{&GV};
  SmallPtrSet<const Value *, 8> Seen;
  while (!Work.empty()) {
    const Value *V = Work.pop_back_val();
    if (!Seen.insert(V).second)
      continue;
    for (const User *U : V->users()) {
      if (const auto *GA = dyn_cast<GlobalAlias>(U)) {
        if (isNamedOutsideProgram(*GA) ||
            asmNamesSymbol(ModuleAsm, GA->getName()))
          return true;
        Work.push_back(GA);
      } else if (isa<ConstantExpr>(U)) {
        Work.push_back(U);
      }
    }
  }
  return false;
}

bool llvm::moduleIgnoresSync(const Module &M) {
  // Every match, not just the first: returning on the first candidate answered
  // "no" whenever that one happened to be unused and a later one was not.
  for (const Function &F : M.functions()) {
    const StringRef Name = F.getName();
    if ((Name.contains("AnnotateIgnoreSyncBegin") ||
         Name.contains("__tsan_ignore_thread_sync_begin")) &&
        !F.use_empty())
      return true;
  }
  return false;
}

bool llvm::isKnownThreadCreator(const Function &F) {
  const StringRef Name = F.getName();
  if (KnownThreadCreators.contains(Name))
    return true;
  return llvm::any_of(ThreadCreatorPrefixes, [&Name](StringRef Prefix) {
    return Name.starts_with(Prefix);
  });
}

//===----------------------------------------------------------------------===//
// STC-3: which bodiless functions are known not to start a thread
//===----------------------------------------------------------------------===//
//
// Exact names only (the LO-1 lesson: substring matching was a bug), one group
// per justification. A name here says "this function's own body starts no
// thread"; the callback a few of them take is judged per call site through
// callbackParams. Kept off the list on purpose, so a call to them ends the
// single-threaded prefix: sigaction (the handler arrives in a struct through
// memory, unseen by the callback rule), clone/clone3, timer_create
// (SIGEV_THREAD), mq_notify, the aio_* family and lio_listio (glibc runs them
// on helper threads), getaddrinfo_a, dlopen/dlmopen/dlclose (constructors and
// destructors of the loaded object), daemon, qsort_r (the comparator's index
// differs between glibc and BSD), and every non-libc library.
static const StringSet<> ThreadFreeNames = {
    // pthread: synchronisation, attributes, identity, joining, cancellation,
    // keys and scheduling. Creation is on KnownThreadCreators; once,
    // key_create and atfork are callback carriers.
    "pthread_mutex_init", "pthread_mutex_destroy", "pthread_mutex_lock",
    "pthread_mutex_trylock", "pthread_mutex_timedlock", "pthread_mutex_unlock",
    "pthread_mutexattr_init", "pthread_mutexattr_destroy",
    "pthread_mutexattr_settype", "pthread_mutexattr_gettype",
    "pthread_mutexattr_setpshared", "pthread_mutexattr_getpshared",
    "pthread_mutexattr_setprotocol", "pthread_mutexattr_getprotocol",
    "pthread_mutexattr_setrobust", "pthread_mutexattr_getrobust",
    "pthread_cond_init", "pthread_cond_destroy", "pthread_cond_wait",
    "pthread_cond_timedwait", "pthread_cond_signal", "pthread_cond_broadcast",
    "pthread_condattr_init", "pthread_condattr_destroy",
    "pthread_condattr_setclock", "pthread_condattr_getclock",
    "pthread_condattr_setpshared", "pthread_condattr_getpshared",
    "pthread_rwlock_init", "pthread_rwlock_destroy", "pthread_rwlock_rdlock",
    "pthread_rwlock_wrlock", "pthread_rwlock_tryrdlock",
    "pthread_rwlock_trywrlock", "pthread_rwlock_timedrdlock",
    "pthread_rwlock_timedwrlock", "pthread_rwlock_unlock",
    "pthread_rwlockattr_init", "pthread_rwlockattr_destroy",
    "pthread_rwlockattr_setpshared", "pthread_rwlockattr_getpshared",
    "pthread_rwlockattr_setkind_np", "pthread_rwlockattr_getkind_np",
    "pthread_spin_init", "pthread_spin_destroy", "pthread_spin_lock",
    "pthread_spin_trylock", "pthread_spin_unlock", "pthread_barrier_init",
    "pthread_barrier_destroy", "pthread_barrier_wait",
    "pthread_barrierattr_init", "pthread_barrierattr_destroy",
    "pthread_barrierattr_setpshared", "pthread_barrierattr_getpshared",
    "pthread_attr_init", "pthread_attr_destroy", "pthread_attr_setdetachstate",
    "pthread_attr_getdetachstate", "pthread_attr_setstacksize",
    "pthread_attr_getstacksize", "pthread_attr_setstack",
    "pthread_attr_getstack", "pthread_attr_setguardsize",
    "pthread_attr_getguardsize", "pthread_attr_setschedparam",
    "pthread_attr_getschedparam", "pthread_attr_setschedpolicy",
    "pthread_attr_getschedpolicy", "pthread_attr_setinheritsched",
    "pthread_attr_getinheritsched", "pthread_attr_setscope",
    "pthread_attr_getscope", "pthread_attr_setaffinity_np",
    "pthread_attr_getaffinity_np", "pthread_self", "pthread_equal",
    "pthread_join", "pthread_tryjoin_np", "pthread_timedjoin_np",
    "pthread_detach", "pthread_exit", "pthread_cancel", "pthread_testcancel",
    "pthread_setcancelstate", "pthread_setcanceltype", "pthread_kill",
    "pthread_sigmask", "pthread_setname_np", "pthread_getname_np",
    "pthread_setspecific", "pthread_getspecific", "pthread_key_delete",
    "pthread_yield", "pthread_setaffinity_np", "pthread_getaffinity_np",
    "pthread_setschedparam", "pthread_getschedparam", "pthread_setschedprio",
    "pthread_getattr_np", "pthread_getcpuclockid",
    // C11 threads, minus thrd_create (a creator) and tss_create (a carrier).
    "mtx_init", "mtx_destroy", "mtx_lock", "mtx_trylock", "mtx_timedlock",
    "mtx_unlock", "cnd_init", "cnd_destroy", "cnd_wait", "cnd_timedwait",
    "cnd_signal", "cnd_broadcast", "thrd_join", "thrd_detach", "thrd_current",
    "thrd_yield", "thrd_sleep", "thrd_exit", "thrd_equal", "tss_get",
    "tss_set", "tss_delete",
    // POSIX semaphores.
    "sem_init", "sem_destroy", "sem_wait", "sem_trywait", "sem_timedwait",
    "sem_clockwait", "sem_post", "sem_getvalue", "sem_open", "sem_close",
    "sem_unlink",
    // Signal sets, masks and delivery. signal() and its relatives are
    // carriers; sigaction is not listed (see above).
    "sigemptyset", "sigfillset", "sigaddset", "sigdelset", "sigismember",
    "sigprocmask", "sigpending", "sigsuspend", "sigwait", "sigwaitinfo",
    "sigtimedwait", "sigignore", "sigaltstack", "siginterrupt", "kill",
    "raise", "alarm", "pause",
    // Sockets and name resolution (getaddrinfo_a, the asynchronous one that
    // spawns helper threads, is not listed).
    "socket", "socketpair", "bind", "listen", "accept", "accept4", "connect",
    "shutdown", "send", "sendto", "sendmsg", "recv", "recvfrom", "recvmsg",
    "setsockopt", "getsockopt", "getsockname", "getpeername", "getaddrinfo",
    "freeaddrinfo", "gai_strerror", "getnameinfo", "gethostbyname",
    "gethostbyname_r", "gethostbyaddr", "inet_aton", "inet_ntoa", "inet_pton",
    "inet_ntop", "inet_addr", "if_nametoindex",
    // File descriptors, files, directories: system calls and their glibc
    // wrappers. read/write/open and the stat family are TargetLibraryInfo
    // names already.
    "close", "dup", "dup2", "dup3", "pipe", "pipe2", "fcntl", "fcntl64",
    "ioctl", "lseek", "lseek64", "fsync", "fdatasync", "ftruncate",
    "ftruncate64", "truncate", "readv", "writev", "pread64", "pwrite64",
    // glibc names STC-WL found in memcached, and their POSIX siblings: file
    // I/O into and out of the caller's buffers, or parsing of a string the
    // caller owns. No thread, no synchronisation, no write outside those.
    "preadv", "preadv64", "pwritev", "pwritev64", "__getdelim", "getsubopt",
    "sendfile", "poll", "ppoll", "select", "pselect", "epoll_create",
    "epoll_create1", "epoll_ctl", "epoll_wait", "epoll_pwait", "eventfd",
    "eventfd_read", "eventfd_write", "inotify_init", "inotify_init1",
    "inotify_add_watch", "inotify_rm_watch", "flock", "lockf", "fchmod",
    "fchown", "fchdir", "chdir", "getcwd", "umask", "isatty", "ttyname",
    "ttyname_r", "tcgetattr", "tcsetattr", "openat", "openat64", "creat",
    "creat64", "mkstemp", "mkostemp", "mkdtemp", "mkfifo", "link", "symlink",
    "fstatat", "fstatat64", "__xstat", "__xstat64", "__fxstat", "__fxstat64",
    "__lxstat", "__lxstat64", "__fxstatat", "__fxstatat64", "readdir",
    "readdir64", "readdir_r", "rewinddir", "telldir", "seekdir", "dirfd",
    "sync", "syncfs", "posix_fadvise", "posix_fallocate", "fallocate",
    "getdents64",
    // Memory mapping and allocator tuning (malloc itself is a
    // TargetLibraryInfo name).
    "mmap", "mmap64", "munmap", "mprotect", "madvise", "posix_madvise",
    "mlock", "munlock", "mlockall", "munlockall", "mremap", "msync",
    "mincore", "brk", "sbrk", "shm_open", "shm_unlink", "malloc_usable_size",
    "mallopt", "malloc_trim", "getpagesize", "sysconf", "pathconf",
    "fpathconf", "__libc_malloc", "__libc_free", "__libc_calloc",
    "__libc_realloc", "__libc_memalign", "pvalloc",
    // Process identity, limits, scheduling, waiting; process creation is not
    // thread creation (fork, system, popen and exec are TargetLibraryInfo
    // names; vfork and posix_spawn are here).
    "getpid", "getppid", "gettid", "getuid", "geteuid", "getgid", "getegid",
    "setuid", "setgid", "seteuid", "setegid", "setreuid", "setregid",
    "setresuid", "setresgid", "getresuid", "getresgid", "setgroups",
    "getgroups", "initgroups", "setsid", "getsid", "setpgid", "getpgid",
    "getpgrp", "setpgrp", "setrlimit", "getrlimit", "setrlimit64",
    "getrlimit64", "prlimit", "getrusage", "prctl", "nice", "setpriority",
    "getpriority", "sched_yield", "sched_setaffinity", "sched_getaffinity",
    "sched_getcpu", "sched_setscheduler", "sched_getscheduler",
    "sched_setparam", "sched_getparam", "sched_get_priority_max",
    "sched_get_priority_min", "chroot", "wait", "waitpid", "wait3", "wait4",
    "waitid", "vfork", "posix_spawn", "posix_spawnp", "personality", "capget",
    "capset",
    // Judged per call: SYS_clone and SYS_clone3 start a thread
    // (syscallMayCreateThread).
    "syscall",
    // Time and sleeping (gettimeofday, mktime, times and the itimers are
    // TargetLibraryInfo names; timer_create is not listed).
    "time", "clock_gettime", "clock_getres", "clock_settime", "settimeofday",
    "nanosleep", "clock_nanosleep", "sleep", "usleep", "localtime",
    "localtime_r", "gmtime", "gmtime_r", "strftime", "strptime", "asctime",
    "asctime_r", "ctime", "ctime_r", "difftime", "timegm", "tzset", "clock",
    "timerfd_create", "timerfd_settime", "timerfd_gettime", "ftime",
    "adjtime",
    // Strings, errors, environment, locale, character classes, randomness,
    // logging, regular expressions, conversions, wide characters and the
    // stdio entry points that are not TargetLibraryInfo names.
    "strerror", "strerror_r", "__xpg_strerror_r", "strsignal", "strsep",
    "strcasestr", "memmem", "basename", "dirname", "__xpg_basename", "getopt",
    "getopt_long", "getopt_long_only", "setenv", "putenv", "clearenv",
    "secure_getenv", "setlocale", "localeconv", "nl_langinfo", "uselocale",
    "newlocale", "freelocale", "duplocale", "toupper", "tolower", "isalpha",
    "isalnum", "isspace", "isupper", "islower", "isprint", "ispunct",
    "isxdigit", "iscntrl", "isgraph", "isblank", "__ctype_b_loc",
    "__ctype_tolower_loc", "__ctype_toupper_loc", "__errno_location",
    "__assert_fail", "__assert", "__stack_chk_fail", "__fortify_fail",
    "abort", "exit", "_exit", "_Exit", "quick_exit", "__cxa_finalize", "rand",
    "srand", "random", "srandom", "rand_r", "drand48", "lrand48", "mrand48",
    "srand48", "getrandom", "arc4random", "arc4random_buf",
    "arc4random_uniform", "gethostname", "sethostname", "getlogin",
    "getlogin_r", "getpwuid", "getpwnam_r", "getpwuid_r", "getgrnam",
    "getgrgid", "getgrnam_r", "getgrgid_r", "syslog", "vsyslog", "openlog",
    "closelog", "setlogmask", "err", "errx", "warn", "warnx", "verr", "verrx",
    "vwarn", "vwarnx", "regcomp", "regexec", "regfree", "regerror",
    "iconv_open", "iconv", "iconv_close", "wordexp", "wordfree", "fnmatch",
    "strcoll_l", "strtol_l", "strtoul_l", "strtod_l", "strtoll_l",
    "strtoull_l", "strcasecmp_l", "strncasecmp_l", "mbstowcs", "wcstombs",
    "mbtowc", "wctomb", "mbrtowc", "wcrtomb", "mbsrtowcs", "wcsrtombs",
    "mbrlen", "wcscmp", "wcsncmp", "wcscpy", "wcsncpy", "wcscat", "wcschr",
    "wcsrchr", "wcsstr", "wmemcpy", "wmemset", "wmemcmp", "wmemmove",
    "wcstol", "wcstoul", "wcstod", "swprintf", "swscanf", "vswprintf",
    "iswspace", "iswalpha", "iswdigit", "iswupper", "iswlower", "towupper",
    "towlower", "btowc", "wctob", "getauxval", "explicit_bzero", "index",
    "rindex", "strfmon", "getdelim", "getline", "freopen", "freopen64",
    "fmemopen", "open_memstream", "setlinebuf", "fflush_unlocked", "fpurge",
    "__fpurge", "fileno_unlocked", "tmpnam", "tempnam", "dprintf", "vdprintf",
    "asprintf", "vasprintf", "fwprintf", "wprintf", "vfwprintf", "vwprintf",
    "fputwc", "fgetwc", "putwc", "getwc", "putwchar", "getwchar", "fputws",
    "fgetws", "ungetwc", "fwide", "__uflow", "__overflow", "__underflow",
    "_IO_getc", "_IO_putc", "backtrace", "backtrace_symbols",
    "backtrace_symbols_fd", "dladdr", "dlerror", "dlsym",
    // setjmp and the parts of the C++ and unwind runtime a prefix below does
    // not cover.
    "setjmp", "_setjmp", "__sigsetjmp", "sigsetjmp", "longjmp", "_longjmp",
    "siglongjmp", "__dynamic_cast", "__gxx_personality_v0",
    "__gcc_personality_v0", "__clang_call_terminate", "__tls_get_addr",
    "__gmon_start__"};

/// Closed runtime families: the sanitizer interfaces and annotations, the
/// Itanium C++ ABI runtime, the unwinder, the OpenMP runtime (its fork entry
/// points are creators and are tested first), and the ISO C99/C23 aliases
/// glibc emits for scanf and strtol.
constexpr StringRef ThreadFreePrefixes[] = {
    "__tsan_", "__sanitizer_", "Annotate", "__cxa_", "_Unwind_",
    "__kmpc_", "omp_",         "__isoc99_", "__isoc23_"};

/// Members of namespace std that start a thread, or wrap something that
/// does: std::thread's members (join, detach and hardware_concurrency
/// excepted below), std::async and the future machinery it builds on,
/// std::jthread. Everything else in std is a library that this unit calls
/// into and that comes back without having started a thread.
constexpr StringRef StdCreatorPrefixes[] = {
    "_ZNSt6thread",      "_ZNSt3__16thread", "_ZNSt13__future_base",
    "_ZNSt3__113__future_base", "_ZSt5async", "_ZNSt3__15async",
    "_ZNSt7jthread",     "_ZNSt3__17jthread"};

static const StringSet<> StdThreadFreeExact = {
    "_ZNSt6thread4joinEv", "_ZNSt6thread6detachEv",
    "_ZNSt6thread20hardware_concurrencyEv", "_ZNSt3__16thread4joinEv",
    "_ZNSt3__16thread6detachEv", "_ZNSt3__16thread20hardware_concurrencyEv"};

/// Library functions that receive a callback, and where. A carrier's own body
/// starts no thread; the callback may. Exit-time carriers (atexit and its
/// relatives, thread-specific-data destructors) are listed too: their
/// callback runs after main returns or at thread exit, so treating a creator
/// among them as a creation point here is sound and merely conservative, and
/// keeping every carrier in one table is simpler than arguing each exception.
static const StringMap<SmallVector<unsigned, 3>> CallbackParamTable = {
    {"qsort", {3}},
    {"bsearch", {4}},
    {"lfind", {4}},
    {"lsearch", {4}},
    {"tsearch", {2}},
    {"tfind", {2}},
    {"tdelete", {2}},
    {"tdestroy", {1}},
    {"twalk", {1}},
    {"atexit", {0}},
    {"at_quick_exit", {0}},
    {"__cxa_atexit", {0}},
    {"on_exit", {0}},
    {"__cxa_thread_atexit", {0}},
    {"__cxa_thread_atexit_impl", {0}},
    {"signal", {1}},
    {"bsd_signal", {1}},
    {"sysv_signal", {1}},
    {"sigset", {1}},
    {"ssignal", {1}},
    {"pthread_once", {1}},
    {"call_once", {1}},
    {"pthread_key_create", {1}},
    {"tss_create", {1}},
    {"pthread_atfork", {0, 1, 2}},
    {"_pthread_cleanup_push", {1}},
    {"_pthread_cleanup_push_defer", {1}},
    {"ftw", {1}},
    {"nftw", {1}},
    {"scandir", {2, 3}},
    {"scandirat", {3, 4}},
    {"fts_open", {2}},
    {"glob", {2}},
    {"dl_iterate_phdr", {0}},
    {"makecontext", {1}}};

ArrayRef<unsigned> llvm::callbackParams(const Function &F) {
  const auto It = CallbackParamTable.find(F.getName());
  if (It == CallbackParamTable.end())
    return {};
  return It->second;
}

/// Intrinsics that are themselves a call to whatever their operands name.
static bool intrinsicWrapsCall(StringRef Name) {
  return Name.starts_with("llvm.experimental.gc.statepoint") ||
         Name.starts_with("llvm.experimental.patchpoint") ||
         Name.starts_with("llvm.icall.branch.funnel");
}

/// Itanium mangling: does \p Name denote an entity in namespace std? Handles
/// the nested form (_ZN [CV-qualifiers] [ref-qualifier] St...), the unscoped
/// form (_ZSt...), the standard substitutions for std::allocator,
/// std::basic_string, std::string and the iostream typedefs (Sa Sb Ss Si So
/// Sd), and the thunks a virtual std member gets (_ZTh<off>_ / _ZTv<off>_<off>_).
static bool isStdNamespaceName(StringRef Name) {
  if (!Name.consume_front("_Z"))
    return false;
  if (Name.consume_front("Th")) {
    const size_t Sep = Name.find('_');
    if (Sep == StringRef::npos)
      return false;
    Name = Name.drop_front(Sep + 1);
  } else if (Name.consume_front("Tv")) {
    const size_t First = Name.find('_');
    if (First == StringRef::npos)
      return false;
    const size_t Second = Name.find('_', First + 1);
    if (Second == StringRef::npos)
      return false;
    Name = Name.drop_front(Second + 1);
  }
  Name.consume_front("N");
  while (!Name.empty() && (Name[0] == 'r' || Name[0] == 'V' || Name[0] == 'K'))
    Name = Name.drop_front();
  if (!Name.empty() && (Name[0] == 'R' || Name[0] == 'O'))
    Name = Name.drop_front();
  if (Name.size() < 2 || Name[0] != 'S')
    return false;
  switch (Name[1]) {
  case 't':
  case 'a':
  case 'b':
  case 's':
  case 'i':
  case 'o':
  case 'd':
    return true;
  default:
    return false;
  }
}

/// Bodiless functions that run no program code on the thread that calls them,
/// for the thread-root rule's reach (-tsan-swmr-thread-roots). Starting no
/// thread (isKnownThreadFree) is not enough there: a std:: member calls a
/// derived class's virtual functions, an event loop named in
/// -tsan-thread-free-names dispatches callbacks, and the __kmpc_, __cxa_ and
/// _Unwind_ families run outlined regions, destructors and cleanups (audit
/// A37, H2). Besides intrinsics and the library-facts table's NoThread
/// ("starts no thread and runs no program code"), these exact names, by
/// group. Code they run only through something a carrier registered -- a
/// signal handler, a cleanup handler, a key destructor -- is that carrier's
/// root already.
static const StringSet<> NoProgramCodeNames = {
    // Allocation: bound to libc (A4), and intercepted by the runtime.
    "malloc", "calloc", "realloc", "reallocarray", "free", "posix_memalign",
    "aligned_alloc", "memalign", "valloc", "pvalloc", "malloc_usable_size",
    // Synchronisation, identity and attributes. A cancellation point acting
    // on a cancel runs cleanup handlers, which a carrier registered.
    "pthread_mutex_init", "pthread_mutex_destroy", "pthread_mutex_lock",
    "pthread_mutex_trylock", "pthread_mutex_timedlock", "pthread_mutex_unlock",
    "pthread_cond_init", "pthread_cond_destroy", "pthread_cond_wait",
    "pthread_cond_timedwait", "pthread_cond_signal", "pthread_cond_broadcast",
    "pthread_rwlock_init", "pthread_rwlock_destroy", "pthread_rwlock_rdlock",
    "pthread_rwlock_wrlock", "pthread_rwlock_tryrdlock",
    "pthread_rwlock_trywrlock", "pthread_rwlock_unlock", "pthread_spin_init",
    "pthread_spin_destroy", "pthread_spin_lock", "pthread_spin_trylock",
    "pthread_spin_unlock", "pthread_barrier_init", "pthread_barrier_destroy",
    "pthread_barrier_wait", "pthread_attr_init", "pthread_attr_destroy",
    "pthread_attr_setstacksize", "pthread_attr_setdetachstate",
    "pthread_self", "pthread_equal", "pthread_join", "pthread_detach",
    "pthread_setname_np", "pthread_getspecific", "pthread_setspecific",
    "pthread_sigmask", "mtx_lock", "mtx_trylock", "mtx_timedlock",
    "mtx_unlock", "cnd_wait", "cnd_timedwait", "cnd_signal", "cnd_broadcast",
    "sem_wait", "sem_trywait", "sem_timedwait", "sem_post",
    // Standard I/O. Program code runs here only through a stream fopencookie
    // made or a conversion register_printf_* added; a module that names
    // either gets no thread-root verdict (SWMRThreadRootModel).
    "printf", "fprintf", "vprintf", "vfprintf", "dprintf", "vdprintf",
    "sprintf", "vsprintf", "snprintf", "vsnprintf", "puts", "fputs", "fputc",
    "putc", "putchar", "fwrite", "fflush", "fread", "fgets", "fgetc", "getc",
    "getchar", "fopen", "fdopen", "fclose", "setvbuf", "setbuf", "fileno",
    // Time and sleeping.
    "time", "clock_gettime", "gettimeofday", "nanosleep", "sleep", "usleep",
    // Process exit and signals. What they run of the program -- atexit and
    // on_exit functions, destructors in llvm.global_dtors, signal handlers --
    // a carrier registered (or sigaction installed), and is a root already.
    // fork's child is another process; its atfork handlers are a carrier's.
    "exit", "_exit", "_Exit", "quick_exit", "abort", "raise", "kill",
    "pthread_kill", "fork"};

static bool runsNoProgramCode(const Function &F) {
  StringRef Name = F.getName();
  if (F.isIntrinsic())
    return !intrinsicWrapsCall(Name);
  if (tsanlib::has(F, tsanlib::NoThread))
    return true;
  // The TSan runtime's own entry points (__tsan_init, __tsan_func_entry, ...).
  // The program hooks it calls leave no verdict at all (SWMRThreadRootModel).
  if (Name.starts_with("__tsan_"))
    return true;
  // glibc's _FORTIFY_SOURCE wrappers: __fprintf_chk is fprintf.
  if (Name.starts_with("__") && Name.ends_with("_chk"))
    Name = Name.drop_front(2).drop_back(4);
  return NoProgramCodeNames.contains(Name);
}

bool llvm::isKnownThreadFree(const Function &F, const TargetLibraryInfo &TLI) {
  if (isKnownThreadCreator(F))
    return false;
  const StringRef Name = F.getName();
  if (F.isIntrinsic())
    return !intrinsicWrapsCall(Name);
  if (!callbackParams(F).empty())
    return true;
  LibFunc LF;
  if (TLI.getLibFunc(F, LF) && TLI.has(LF))
    return true;
  if (ThreadFreeNames.contains(Name))
    return true;
  // The shared library-facts table (TsanLibFacts.def), prototype checked.
  if (tsanlib::has(F, tsanlib::NoThread))
    return true;
  if (llvm::is_contained(ClThreadFreeNames, Name))
    return true;
  if (llvm::any_of(ThreadFreePrefixes,
                   [&Name](StringRef P) { return Name.starts_with(P); }))
    return true;
  // glibc's _FORTIFY_SOURCE wrappers: __printf_chk, __fread_chk, ...
  if (Name.starts_with("__") && Name.ends_with("_chk"))
    return true;
  if (isStdNamespaceName(Name)) {
    if (StdThreadFreeExact.contains(Name))
      return true;
    return llvm::none_of(StdCreatorPrefixes, [&Name](StringRef P) {
      return Name.starts_with(P);
    });
  }
  return false;
}

bool SingleThreadedInfo::isSingleThreaded(const Function *F) const {
  // main is answered per instruction, not per function -- see the header.
  if (F && F == MainFunc)
    return false;
  const auto It = FuncType.find(F);
  return It != FuncType.end() && It->second == FuncContext::SingleThreaded;
}

/// syscall(2) runs whatever system call its first argument names, and
/// SYS_clone and SYS_clone3 start a thread. ThreadFreeNames lists syscall for
/// the other numbers, so each call is judged here: thread-free only with a
/// constant number that is neither (x86-64: 56 and 435; on any other target
/// every call may start a thread).
static bool syscallMayCreateThread(const CallBase &CB, const Function &Callee) {
  if (Callee.getName() != "syscall" || !Callee.isDeclaration())
    return false;
  const auto *N =
      CB.arg_size() ? dyn_cast<ConstantInt>(CB.getArgOperand(0)) : nullptr;
  if (!N || Triple(Callee.getParent()->getTargetTriple()).getArch() !=
                Triple::x86_64)
    return true;
  const uint64_t Nr = N->getZExtValue();
  return Nr == 56 || Nr == 435;
}

bool SingleThreadedInfo::mayCreateThread(const CallBase &CB,
                                         const FuncTypeMap &Map) const {
  const Function *Callee = CB.getCalledFunction();
  // An indirect call could reach anything, thread creation included; so
  // could inline asm (a raw clone syscall), and a call whose type disagrees
  // with the callee's is treated the same way.
  if (!Callee)
    return true;
  if (isKnownThreadCreator(*Callee))
    return true;
  if (syscallMayCreateThread(CB, *Callee))
    return true;

  // Only ThreadCreator means "may start a thread": runSTMTAnalysis propagates
  // that property up the call graph from the known creators, and
  // identifyBaseThreadCreators seeds it on every declaration not known
  // thread-free (STC-3). MultiThreaded is a different statement -- that the
  // function *runs* while other threads exist -- and treating it as creation
  // would both over-approximate and, since propagateMTFromMain adds
  // MultiThreaded marks, make this answer depend on how far that propagation
  // had got. find(), never lookup(): ThreadCreator is the enum's zero value.
  const auto It = Map.find(Callee);
  if (It != Map.end() && It->second == FuncContext::ThreadCreator)
    return true;

  // A callback carrier starts no thread itself, but the callback it is handed
  // may: a comparator that calls pthread_create, a pthread_once initialiser
  // that starts the worker pool. A callback we can name is judged by its own
  // verdict (a bodiless one was seeded above); a non-function constant --
  // null, SIG_IGN's inttoptr 1 -- is nothing to call; anything else is a
  // pointer we cannot follow.
  for (const unsigned Idx : callbackParams(*Callee)) {
    if (Idx >= CB.arg_size())
      return true;
    const Value *Arg = CB.getArgOperand(Idx)->stripPointerCastsAndAliases();
    if (const auto *Fn = dyn_cast<Function>(Arg)) {
      if (isKnownThreadCreator(*Fn))
        return true;
      const auto FnIt = Map.find(Fn);
      if (FnIt != Map.end() && FnIt->second == FuncContext::ThreadCreator)
        return true;
      continue;
    }
    if (isa<Constant>(Arg) && !isa<GlobalValue>(Arg))
      continue;
    return true;
  }
  return false;
}

bool SingleThreadedInfo::mayCreateThread(const Instruction &I) const {
  const auto *CB = dyn_cast<CallBase>(&I);
  return CB && mayCreateThread(*CB, FuncType);
}

bool SingleThreadedInfo::blockCreatesThreads(const BasicBlock &BB) const {
  return llvm::any_of(
      BB, [this](const Instruction &I) { return mayCreateThread(I); });
}

/// Whether a static constructor of this module may start a thread. It runs
/// before main, so main is multi-threaded from its first instruction.
/// Constructors of other units are invisible here, as the paper's "the
/// program starts at main" assumption accepts.
bool SingleThreadedInfo::ctorMayCreateThread() const {
  const GlobalVariable *Ctors = M.getGlobalVariable("llvm.global_ctors");
  if (!Ctors || !Ctors->hasInitializer())
    return false;
  const auto *List = dyn_cast<ConstantArray>(Ctors->getInitializer());
  if (!List)
    return false;
  for (const Value *Entry : List->operands()) {
    const auto *CS = dyn_cast<ConstantStruct>(Entry);
    if (!CS || CS->getNumOperands() < 2)
      continue;
    const auto *Ctor =
        dyn_cast<Function>(CS->getOperand(1)->stripPointerCastsAndAliases());
    if (!Ctor)
      continue;
    if (isKnownThreadCreator(*Ctor))
      return true;
    const auto It = FuncType.find(Ctor);
    if (It != FuncType.end() && It->second == FuncContext::ThreadCreator)
      return true;
  }
  return false;
}

void SingleThreadedInfo::computeMainMTBlocks() {
  MTBlocksInMain.clear();
  if (!MainFunc || MainFunc->isDeclaration())
    return;

  // Everything reachable from a block that starts a thread is multi-threaded,
  // including that block itself when it sits on a cycle.
  SmallVector<const BasicBlock *, 16> Worklist;
  bool MayStartThread = ctorMayCreateThread();
  if (MayStartThread) {
    const BasicBlock *Entry = &MainFunc->getEntryBlock();
    MTBlocksInMain.insert(Entry);
    Worklist.push_back(Entry);
  }
  for (const BasicBlock &BB : *MainFunc)
    if (blockCreatesThreads(BB)) {
      MayStartThread = true;
      for (const BasicBlock *Succ : successors(&BB))
        if (MTBlocksInMain.insert(Succ).second)
          Worklist.push_back(Succ);
    }

  // A returns_twice call (setjmp, sigsetjmp, vfork) returns again whenever a
  // longjmp targets it, and that can happen after a thread was started --
  // from main's own code past the creation point or from any callee. The CFG
  // has no edge for that second return, so the blocks after the call looked
  // like the prefix that runs before any thread (shape 30). Once main may run
  // beside another thread at all, the block holding such a call and
  // everything reachable from it are multi-threaded.
  if (MayStartThread)
    for (const BasicBlock &BB : *MainFunc)
      if (any_of(BB, [](const Instruction &I) {
            // __builtin_setjmp lowers to llvm.eh.sjlj.setjmp, which carries no
            // returns_twice attribute, yet __builtin_longjmp returns through
            // it a second time (shape 43).
            const auto *CB = dyn_cast<CallBase>(&I);
            if (const auto *II = dyn_cast_or_null<IntrinsicInst>(CB);
                II && II->getIntrinsicID() == Intrinsic::eh_sjlj_setjmp)
              return true;
            return CB && CB->hasFnAttr(Attribute::ReturnsTwice);
          }))
        if (MTBlocksInMain.insert(&BB).second)
          Worklist.push_back(&BB);

  while (!Worklist.empty())
    for (const BasicBlock *Succ : successors(Worklist.pop_back_val()))
      if (MTBlocksInMain.insert(Succ).second)
        Worklist.push_back(Succ);
}

void SingleThreadedInfo::propagateMTFromMain() {
  if (!MainFunc || !CG || MainFunc->isDeclaration())
    return;

  for (const BasicBlock &BB : *MainFunc) {
    for (const Instruction &I : BB) {
      // Only calls made once main is multi-threaded matter.
      if (isSingleThreaded(&I))
        continue;
      const auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      const Function *Callee = CB->getCalledFunction();
      if (needToSkipFunc(Callee))
        continue;
      if (const CallGraphNode *CGN = (*CG)[Callee])
        markFuncAndAllCalleesAsMultithreaded(Callee, *CGN, FuncType);
    }
  }
}

bool SingleThreadedInfo::isSingleThreaded(const Instruction *I) const {
  if (!I)
    return false;
  const Function *F = I->getFunction();
  if (F != MainFunc)
    return isSingleThreaded(F);

  const BasicBlock *BB = I->getParent();
  if (MTBlocksInMain.contains(BB))
    return false;

  // The block is single-threaded on entry, but a thread creating call earlier
  // in it ends that.
  for (const Instruction &Prev : *BB) {
    if (&Prev == I)
      break;
    if (mayCreateThread(Prev))
      return false;
  }
  return true;
}

void SingleThreadedInfo::identifyBaseThreadCreators() {
  // Local, as in LockOwnership: a reference into a function analysis result
  // must not outlive this call.
  TargetLibraryInfoImpl TLII(Triple(M.getTargetTriple()));
  TargetLibraryInfo TLI(TLII);
  for (Function &F : M) {
    if (isKnownThreadCreator(F)) {
      FuncType[&F] = FuncContext::ThreadCreator;
      LLVM_DEBUG(dbgs() << "Found potential thread creator: " << F.getName()
                        << "\n");
      continue;
    }
    // STC-3. A function with no body here is a possible thread creator unless
    // it is known not to be: the thread that races with the caller's next
    // access is typically started inside exactly such a call -- a helper in
    // another translation unit, a library's initialisation. Seeding these as
    // creators lets the fixpoint below treat them like any other creator. A
    // declaration the whole-program summary found single-threaded is not a
    // creator (loadSummary runs before this).
    if (!F.isDeclaration() || SummaryST.contains(&F) ||
        isKnownThreadFree(F, TLI))
      continue;
    FuncType[&F] = FuncContext::ThreadCreator;
    LLVM_DEBUG(dbgs() << "Unknown external " << F.getName()
                      << " may create threads\n");
  }
}

void SingleThreadedInfo::markCalleesMT(const CallGraphNode &CGN,
                                       FuncTypeMap &FuncTypeNew) {
  for (const auto &[CallSite, CalleeCGN] : CGN) {
    const Function *CalleeFunc = CalleeCGN->getFunction();
    if (needToSkipFunc(CalleeFunc))
      continue;
    markFuncAndAllCalleesAsMultithreaded(CalleeFunc, *CalleeCGN, FuncTypeNew);
  }
}

void SingleThreadedInfo::markFuncAndAllCalleesAsMultithreaded(
    const Function *CallerFunc, const CallGraphNode &CGN,
    FuncTypeMap &FuncTypeNew) {
  const auto FuncTypeIt = FuncTypeNew.find(CallerFunc);
  if ((FuncTypeIt != FuncTypeNew.end()) &&
      ((FuncTypeIt->second == FuncContext::MultiThreaded) ||
       (FuncTypeIt->second == FuncContext::ThreadCreator)))
    return;

  FuncTypeNew[CallerFunc] = FuncContext::MultiThreaded;

  for (const auto &[CallSite2, CalleeCGN] : CGN) {
    const Function *CalleeFunc = CalleeCGN->getFunction();

    if (needToSkipFunc(CalleeFunc) || (CallerFunc == CalleeFunc))
      continue;

    markFuncAndAllCalleesAsMultithreaded(CalleeFunc, *CalleeCGN, FuncTypeNew);
    LLVM_DEBUG(if (CalleeFunc->hasName()) dbgs()
               << "\tMarking function " << CalleeFunc->getName()
               << " as multi-threaded\n");
  }
}

bool SingleThreadedInfo::runSTMTAnalysis() {
  // Locate main() function as entry point for analysis
  MainFunc = M.getFunction("main");
  if (!MainFunc) {
    LLVM_DEBUG(dbgs() << "'main' not found in module " << M.getName()
                      << "; single-threaded analysis cannot run.\n");
    return true;
  }

  FuncType[MainFunc] = FuncContext::SingleThreaded;
  FuncTypeMap FuncTypeNew(FuncType);
  const std::string ModuleAsm = collectModuleAsm(M);

  // Iteratively propagate thread creation information through call graph
  // Continue until no new thread creators are identified (fixed point reached)
  do {
    FuncType = FuncTypeNew;

    // Examine each function in the call graph to identify thread creators
    // and propagate thread creation status to their callees
    for (const auto &[F, CGN] : *CG) {
      if (needToSkipFunc(F))
        continue;

      // Check if the function is used in indirect calls
      // Find and mark functions whose addresses are taken as multi-threaded
      // Per translation unit: a function whose address is taken (reachable
      // from an indirect call, or another thread) or that another unit can
      // name by linkage may run multi-threaded, and so may everything it
      // calls. Only a local, address-not-taken function is a candidate for
      // single-threaded, and only if nothing marks it otherwise below; an
      // unmapped function stays unmapped, which the query reads as "not known
      // single-threaded" -- the fail-closed direction.
      const bool ExternallyReachable =
          F->hasAddressTaken() ||
          (isNamedOutsideProgram(*F) &&
           !SummaryST.contains(F)) ||
          isReachableOutsideIR(*F, ModuleAsm);
      if (ExternallyReachable) {
        LLVM_DEBUG(dbgs() << "Function " << F->getName()
                   << " is externally reachable - marking multi-threaded\n");
        markFuncAndAllCalleesAsMultithreaded(F, *CGN, FuncTypeNew);
      } else if (FuncTypeNew.find(F) == FuncTypeNew.end()) {
        FuncTypeNew[F] = FuncContext::SingleThreaded;
      }

      LLVM_DEBUG(if (F->hasName()) {
        dbgs() << "\nFunction: " << F->getName();
        auto It = FuncTypeNew.find(F);
        if (It != FuncTypeNew.end())
          dbgs() << "\t(" << toString(It->second) << ")";
        dbgs() << "\n";
      });

      // Examine each call site: one that may start a thread -- a creator
      // callee, an unknown external, an indirect call, a carrier handed a
      // creating callback -- makes F a creator and everything it calls
      // multi-threaded. Every call instruction is an edge carrying its call
      // site; the edges without one are a declaration's and the !callback
      // metadata's, which have nothing to judge.
      for (const auto &[CallSite, CalleeNode] : *CGN) {
        if (CallSite) {
          const Value *Site = *CallSite;
          if (const auto *CB = dyn_cast_or_null<CallBase>(Site);
              CB && mayCreateThread(*CB, FuncTypeNew)) {
            LLVM_DEBUG(dbgs() << "\tMarking function " << F->getName()
                              << " as thread creator at " << *CB << "\n");
            FuncTypeNew[F] = FuncContext::ThreadCreator;

            // Mark all callees of F as multithreaded (F stays the creator).
            markCalleesMT(*CGN, FuncTypeNew);
            break;
          }
        }

        const Function *Callee = CalleeNode->getFunction();
        if (!Callee || Callee == MainFunc)
          continue;

        LLVM_DEBUG(if (Callee->hasName()) dbgs()
                   << "\tCallee: " << Callee->getName() << "\n");

        if (FuncTypeNew.find(Callee) == FuncTypeNew.end()) {
          // Reached through a call edge; classify by the same rule as the
          // outer loop rather than defaulting to single-threaded. Only a
          // declaration known thread-free gets here unmapped, so the
          // whole-program branch's SingleThreaded is right for it.
          if (Callee->hasAddressTaken() ||
              (isNamedOutsideProgram(*Callee) &&
               !SummaryST.contains(Callee)) ||
              isReachableOutsideIR(*Callee, ModuleAsm))
            markFuncAndAllCalleesAsMultithreaded(Callee, *CalleeNode,
                                                 FuncTypeNew);
          else
            FuncTypeNew[Callee] = FuncContext::SingleThreaded;
        }
      }
    }

    LLVM_DEBUG(
        dbgs() << "\n----------------------------------------\n";
        dbgs() << "FuncType map contents:\n";
        for (const auto &[Func, Context] : FuncType) if (Func->hasName()) dbgs()
        << "  " << Func->getName() << ": " << toString(Context) << "\n";
        dbgs() << "----------------------------------------\n";
        dbgs() << "FuncTypeNew map contents:\n";
        for (const auto &[Func, Context] : FuncTypeNew) if (Func->hasName())
            dbgs()
        << "  " << Func->getName() << ": " << toString(Context) << "\n";
        dbgs() << "----------------------------------------\n";);
  } while (FuncTypeNew != FuncType);
  return false;
}

SingleThreadedInfo::SingleThreadedInfo(CallGraph &CG_, Module &MM_)
    : M(MM_), CG(&CG_) {
  LLVM_DEBUG(dbgs() << "\n=== Single Threaded Analysis ===\n");
  // A summary seeds a per-unit compile only. The whole-program pass is what
  // writes them, from the linked program it sees entire, and never takes one.
  if (TsanUseAnalysisSummaries && !TsanWholeProgram)
    SummaryLoaded = loadSummary();

  // Seed creators: the known ones and every declaration not known
  // thread-free. After loadSummary, which is what tells a summarised
  // declaration apart from an unknown one.
  identifyBaseThreadCreators();

  // Run STMT analysis to identify single-threaded functions
  runSTMTAnalysis();

  // Refine main down to basic-block granularity, then push that result out
  // into the functions main calls once it is multi-threaded.
  computeMainMTBlocks();
  propagateMTFromMain();

  // Run SWMR analysis
  findSWMRGlobals();
  // Whole-program verdicts this unit cannot reach on its own: a function the
  // linked analysis found single-threaded and nothing here marks otherwise
  // (a unit with no thread creator maps nothing at all), and a variable
  // another unit defines or writes.
  for (const Function *F : SummaryST)
    if (!FuncType.count(F))
      FuncType[F] = FuncContext::SingleThreaded;
  const std::string ModuleAsm =
      SummarySWMRLocal.empty() ? std::string() : collectModuleAsm(M);
  for (const GlobalVariable *GV : SummarySWMR) {
    if (SummarySWMRLocal.contains(GV) && unitScanRefuses(*GV, ModuleAsm)) {
      LLVM_DEBUG(dbgs() << "summary: refusing " << GV->getName()
                        << ": this unit's scan contradicts it\n");
      continue;
    }
    SWMRGlobals.insert(GV);
  }
  // A thread created inside an ignore-sync region is not ordered after its
  // creator's prefix, and one joined there is not ordered before what
  // follows: stock reports races the verdicts above would hide, the prefix's
  // accesses and the reads of a global written before the creation. In a
  // module that opens such a region, conclude nothing (A10). A region opened
  // in another unit, or by the runtime around an interceptor called from an
  // ignored library, is not visible here: a stated premise.
  if (moduleIgnoresSync(M)) {
    for (auto &[Func, Context] : FuncType)
      if (Context == FuncContext::SingleThreaded)
        Context = FuncContext::MultiThreaded;
    if (MainFunc && !MainFunc->isDeclaration())
      for (const BasicBlock &BB : *MainFunc)
        MTBlocksInMain.insert(&BB);
    SWMRGlobals.clear();
  }
  // Only the whole-program pass writes a summary. A per-unit compile's
  // verdicts rest on this unit alone (its SWMR globals, say, without the
  // other units' writers); written where the next compile reads, they would
  // seed that compile as if they covered the program.
  if (TsanUseAnalysisSummaries && TsanWholeProgram)
    writeSummary();
}

//===----------------------------------------------------------------------===//
// SWMR analysis
//===----------------------------------------------------------------------===//

namespace {
/// The functions threads start in, as far as they are known. Top stands for a
/// thread whose code is not known.
struct RootSet {
  SmallPtrSet<const Function *, 4> Fns;
  bool Top = false;
  bool merge(const RootSet &O) {
    bool Changed = O.Top && !Top;
    Top |= O.Top;
    for (const Function *F : O.Fns)
      Changed |= Fns.insert(F).second;
    return Changed;
  }
};
} // namespace

/// Inline asm made only of instructions that neither enter the kernel nor
/// transfer control (cpuid, rdtsc, pause, fences, nop, crc32): it starts no
/// thread and runs no function. Anything else may do both.
static bool isInertAsm(const CallBase &CB) {
  const auto *IA = dyn_cast<InlineAsm>(CB.getCalledOperand());
  if (!IA)
    return false;
  static const StringSet<> Inert = {
      "cpuid",  "rdtsc",  "rdtscp", "pause",  "lfence", "mfence",
      "sfence", "nop",    "crc32b", "crc32w", "crc32l", "crc32q"};
  SmallVector<StringRef, 4> Insns;
  SplitString(IA->getAsmString(), Insns, "\n;");
  for (StringRef Insn : Insns) {
    const StringRef Op = Insn.trim().split(' ').first.split('\t').first;
    if (!Op.empty() && !Inert.contains(Op.lower()))
      return false;
  }
  return true;
}

/// Whether a function's address is used only as pthread_create's start routine
/// (and in direct calls): its arguments then come from the program's own call
/// to pthread_create, not from a library.
static bool onlyStartRoutine(const Function &F) {
  for (const Use &U : F.uses()) {
    const auto *CB = dyn_cast<CallBase>(U.getUser());
    if (!CB)
      return false;
    if (CB->isCallee(&U))
      continue;
    const auto *Callee = dyn_cast<Function>(
        CB->getCalledOperand()->stripPointerCastsAndAliases());
    if (!Callee || Callee->getName() != "pthread_create" ||
        U.getOperandNo() != 2)
      return false;
  }
  return true;
}

/// Whether a called pointer may be a function the program's IR does not show:
/// a library function, or one a library computed (audit A37 M1, A37b N4). A2
/// resolves an indirect call to the address-taken functions of its type, and
/// says nothing of a library's own functions, which may start threads or call
/// back into the program. Seen here: a bodiless function itself (through a phi
/// or a select); a pointer a bodiless or unknown function returned; one loaded
/// from a library's data (a declared global), or through a pointer that is
/// itself such a value (lib_ops->start); a phi or select with such an operand;
/// an argument of a function code outside the IR may call, since a callback
/// receives what its library passes. Not seen, and stated as a premise next to
/// A2: a pointer only a library produced that reaches the call through the
/// program's own memory.
static bool mayBeForeignPtr(const Value *V, SmallPtrSetImpl<const Value *> &Seen,
                            unsigned Depth) {
  V = V->stripPointerCastsAndAliases();
  if (Depth > 8)
    return true; // conservative at the depth limit
  if (!Seen.insert(V).second)
    return false; // a cycle adds no new source
  if (const auto *F = dyn_cast<Function>(V))
    return F->isDeclaration();
  if (const auto *C = dyn_cast<CallBase>(V)) {
    const auto *Callee = dyn_cast<Function>(
        C->getCalledOperand()->stripPointerCastsAndAliases());
    return !Callee || Callee->isDeclaration();
  }
  if (const auto *L = dyn_cast<LoadInst>(V)) {
    const Value *Obj = getUnderlyingObject(L->getPointerOperand());
    if (const auto *G = dyn_cast<GlobalVariable>(Obj))
      return G->isDeclaration();
    if (isa<LoadInst>(Obj) || isa<CallBase>(Obj) || isa<Argument>(Obj) ||
        isa<PHINode>(Obj) || isa<SelectInst>(Obj))
      return mayBeForeignPtr(Obj, Seen, Depth + 1);
    return false;
  }
  if (const auto *P = dyn_cast<PHINode>(V)) {
    for (const Value *In : P->incoming_values())
      if (mayBeForeignPtr(In, Seen, Depth + 1))
        return true;
    return false;
  }
  if (const auto *Sel = dyn_cast<SelectInst>(V))
    return mayBeForeignPtr(Sel->getTrueValue(), Seen, Depth + 1) ||
           mayBeForeignPtr(Sel->getFalseValue(), Seen, Depth + 1);
  if (const auto *A = dyn_cast<Argument>(V)) {
    const Function &F = *A->getParent();
    return (F.hasAddressTaken() && !onlyStartRoutine(F)) ||
           isNamedOutsideProgram(F, /*CountEntry=*/false);
  }
  return false;
}

static bool mayCallForeign(const CallBase &CB) {
  SmallPtrSet<const Value *, 16> Seen;
  return mayBeForeignPtr(CB.getCalledOperand(), Seen, 0);
}

/// SWMR's thread-root rule (-tsan-swmr-thread-roots). Which threads may
/// already run at a write, and what code each of them can reach.
///
/// A thread is named by its start routine: pthread_create's third argument
/// when it is a constant function; any other creation (a computed start
/// routine, another creator, an unknown external, inline asm) is Top. A
/// callback handed to a library carrier (a signal handler, an atexit or
/// pthread_once function) counts as a thread alive from the start: it may run
/// asynchronously, on any thread. Indirect calls reach the address-taken
/// functions of their own function type (A2). Code outside the IR -- an
/// unknown external, inline asm -- may enter any function it can name: an
/// address-taken one, or one named outside the program.
class llvm::SWMRThreadRootModel {
  TargetLibraryInfoImpl TLII;
  TargetLibraryInfo TLI;
  const SmallPtrSetImpl<const Function *> &SummaryST;
  DenseMap<const FunctionType *, SmallVector<const Function *, 4>> ByType;
  SmallVector<const Function *, 16> Enterable;
  DenseMap<const Function *, RootSet> Creates;
  /// The threads any enterable function may start: what a bodiless callee
  /// that runs program code may start through that code (audit A37b, N1).
  RootSet EnterableCreates;
  DenseMap<const Function *, SmallPtrSet<const Function *, 32>> Reach;

  bool threadFree(const Function &F) const {
    return SummaryST.contains(&F) || isKnownThreadFree(F, TLI);
  }

  /// The threads one call may start, transitively.
  RootSet callCreates(const CallBase &CB) const {
    RootSet R;
    if (CB.isInlineAsm()) {
      R.Top = !isInertAsm(CB);
      return R;
    }
    auto Of = [&](const Function &F) {
      if (!F.isDeclaration()) {
        if (auto It = Creates.find(&F); It != Creates.end())
          R.merge(It->second);
        return;
      }
      if (F.getName() == "pthread_create") {
        const Value *Start =
            CB.arg_size() > 2 ? CB.getArgOperand(2)->stripPointerCasts()
                              : nullptr;
        if (const auto *S = dyn_cast_or_null<Function>(Start))
          R.Fns.insert(S);
        else
          R.Top = true;
        return;
      }
      if (isKnownThreadCreator(F) || syscallMayCreateThread(CB, F) ||
          !threadFree(F)) {
        R.Top = true;
        return;
      }
      // A bodiless callee that may run program code -- a std:: member's
      // virtual calls, an event loop's callbacks -- starts what that code
      // starts: any thread an enterable function may start (audit A37b, N1).
      if (callbackParams(F).empty() && !runsNoProgramCode(F)) {
        R.merge(EnterableCreates);
        return;
      }
      // A carrier's callback may itself start threads.
      for (const unsigned Idx : callbackParams(F)) {
        const Value *Arg =
            Idx < CB.arg_size()
                ? CB.getArgOperand(Idx)->stripPointerCastsAndAliases()
                : nullptr;
        if (const auto *Fn = dyn_cast_or_null<Function>(Arg)) {
          if (Fn->isDeclaration())
            R.Top |= !threadFree(*Fn);
          else if (auto It = Creates.find(Fn); It != Creates.end())
            R.merge(It->second);
        } else if (!Arg || !isa<Constant>(Arg) || isa<GlobalValue>(Arg)) {
          R.Top = true;
        }
      }
    };
    if (const Function *Callee = dyn_cast<Function>(
            CB.getCalledOperand()->stripPointerCastsAndAliases()))
      Of(*Callee);
    else if (mayCallForeign(CB))
      R.Top = true;
    else
      for (const Function *T : ByType.lookup(CB.getFunctionType()))
        Of(*T);
    return R;
  }

public:
  /// Callbacks handed to library carriers anywhere in the module.
  RootSet Async;

  SWMRThreadRootModel(const Module &M, StringRef ModuleAsm,
                  const SmallPtrSetImpl<const Function *> &SummaryST)
      : TLII(Triple(M.getTargetTriple())), TLI(TLII),
        SummaryST(SummaryST) {
    for (const Function &F : M) {
      // Code outside the program may hold a pointer to a function it can
      // name, and pass it back to an indirect call (audit A37, M1).
      // Not main by name alone: the C runtime calls it once, at the start
      // (audit A37b).
      if (F.hasAddressTaken() ||
          (!F.isDeclaration() && isNamedOutsideProgram(F, /*CountEntry=*/false)))
        ByType[F.getFunctionType()].push_back(&F);
      if (!F.isDeclaration() &&
          (F.hasAddressTaken() || isNamedOutsideProgram(F, /*CountEntry=*/false) ||
           isReachableOutsideIR(F, ModuleAsm)))
        Enterable.push_back(&F);
    }
    // Every thread a function may start, wherever in it: a fixed point over
    // the calls, since a callee's set grows as the iteration proceeds.
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (const Function &F : M) {
        if (F.isDeclaration())
          continue;
        RootSet R;
        for (const Instruction &I : instructions(F))
          if (const auto *CB = dyn_cast<CallBase>(&I))
            R.merge(callCreates(*CB));
        Changed |= Creates[&F].merge(R);
      }
      RootSet U;
      for (const Function *E : Enterable)
        if (auto It = Creates.find(E); It != Creates.end())
          U.merge(It->second);
      Changed |= EnterableCreates.merge(U);
    }
    // A carrier's callback, however the carrier is called: directly, through
    // a cast, or indirectly (audit A37, L2).
    for (const Function &F : M) {
      if (F.isDeclaration())
        continue;
      for (const Instruction &I : instructions(F)) {
        const auto *CB = dyn_cast<CallBase>(&I);
        if (!CB || CB->isInlineAsm())
          continue;
        SmallVector<const Function *, 4> Targets;
        if (const auto *Callee = dyn_cast<Function>(
                CB->getCalledOperand()->stripPointerCastsAndAliases()))
          Targets.push_back(Callee);
        else
          for (const Function *T : ByType.lookup(CB->getFunctionType()))
            Targets.push_back(T);
        for (const Function *T : Targets)
          for (const unsigned Idx : callbackParams(*T)) {
            const Value *Arg =
                Idx < CB->arg_size()
                    ? CB->getArgOperand(Idx)->stripPointerCastsAndAliases()
                    : nullptr;
            if (const auto *Fn = dyn_cast_or_null<Function>(Arg))
              Async.Fns.insert(Fn);
            else if (!Arg || !isa<Constant>(Arg) || isa<GlobalValue>(Arg))
              Async.Top = true;
          }
      }
    }
    // A handler sigaction installs runs on any thread, at any time, as one
    // signal() installs does; it arrives in a struct, so every function of a
    // handler's type counts (A2; audit A37, M2).
    LLVMContext &Ctx = M.getContext();
    Type *I32 = Type::getInt32Ty(Ctx), *Ptr = PointerType::getUnqual(Ctx);
    for (StringRef Name : {"sigaction", "__sigaction", "sigvec"})
      if (const Function *SA = M.getFunction(Name); SA && !SA->use_empty()) {
        for (FunctionType *HT :
             {FunctionType::get(Type::getVoidTy(Ctx), {I32}, false),
              FunctionType::get(Type::getVoidTy(Ctx), {I32, Ptr, Ptr}, false)})
          for (const Function *H : ByType.lookup(HT))
            Async.Fns.insert(H);
      }
    // A destructor in llvm.global_dtors runs on whichever thread calls exit
    // (audit A37, L1).
    if (const GlobalVariable *D = M.getNamedGlobal("llvm.global_dtors");
        D && D->hasInitializer()) {
      if (const auto *CA = dyn_cast<ConstantArray>(D->getInitializer())) {
        for (const Use &Op : CA->operands()) {
          const auto *CS = dyn_cast<ConstantStruct>(Op.get());
          const Value *Fn = CS && CS->getNumOperands() > 1
                                ? CS->getOperand(1)->stripPointerCastsAndAliases()
                                : nullptr;
          if (const auto *DF = dyn_cast_or_null<Function>(Fn))
            Async.Fns.insert(DF);
          else
            Async.Top = true;
        }
      } else if (!isa<ConstantAggregateZero>(D->getInitializer())) {
        Async.Top = true;
      }
    }
    // Code this model cannot see at all: a function pointer dlsym returns, a
    // stream whose functions fopencookie takes, a printf conversion
    // register_printf_* adds (audit A37, M1; see NoProgramCodeNames). A
    // module that names any of them gets no thread-root verdict.
    for (StringRef Name :
         {"dlsym", "dlvsym", "fopencookie", "funopen", "fropen", "fwopen",
          "open_obstack_stream", "register_printf_function",
          "register_printf_specifier", "register_printf_modifier",
          "register_printf_type", "__sanitizer_install_malloc_and_free_hooks"})
      if (const Function *X = M.getFunction(Name); X && !X->use_empty())
        Async.Top = true;
    // The runtime calls program hooks back from inside names this model takes
    // for running no program code: __sanitizer_malloc_hook and the weak hooks
    // from allocation and the string interceptors, on any thread (audit A37b,
    // N2); __tsan_on_report from every report and __tsan_on_finalize from
    // exit (audit A37c, C1). Any definition in the sanitizers' namespaces
    // gives no verdict.
    for (const Function &F : M)
      if (!F.isDeclaration() && (F.getName().starts_with("__tsan_") ||
                                 F.getName().starts_with("__sanitizer_")))
        Async.Top = true;
    // Code a section attribute places in the loader's start or exit arrays,
    // rather than llvm.global_ctors or llvm.global_dtors: it runs on whichever
    // thread loads or exits, unseen here (audit A37c, C2).
    for (const GlobalVariable &GV : M.globals()) {
      const StringRef Sec = GV.getSection();
      if (Sec.starts_with(".init_array") || Sec.starts_with(".fini_array") ||
          Sec.starts_with(".preinit_array") || Sec.starts_with(".ctors") ||
          Sec.starts_with(".dtors"))
        Async.Top = true;
    }
  }

  /// The calls in \p F that may start a thread of unknown code (debugging).
  void printTopCalls(const Function &F, raw_ostream &OS) const {
    for (const Instruction &I : instructions(F))
      if (const auto *CB = dyn_cast<CallBase>(&I); CB && callCreates(*CB).Top)
        OS << "    unknown thread at " << *CB << "\n";
  }

  /// One chain of calls from \p F to a call that starts a thread of unknown
  /// code, through callees whose own set is Top (debugging).
  void explainTop(const Function &F, raw_ostream &OS) const {
    SmallPtrSet<const Function *, 16> Seen;
    const Function *Cur = &F;
    while (Cur && Seen.insert(Cur).second) {
      const Function *Next = nullptr;
      for (const Instruction &I : instructions(*Cur)) {
        const auto *CB = dyn_cast<CallBase>(&I);
        if (!CB || !callCreates(*CB).Top)
          continue;
        const Function *Callee = dyn_cast<Function>(
            CB->getCalledOperand()->stripPointerCastsAndAliases());
        if (Callee && !Callee->isDeclaration()) {
          OS << "    " << Cur->getName() << " -> " << Callee->getName() << "\n";
          Next = Callee;
        } else if (!Callee) {
          for (const Function *T : ByType.lookup(CB->getFunctionType()))
            if (T->isDeclaration() ? !threadFree(*T)
                                   : Creates.lookup(T).Top) {
              OS << "    " << Cur->getName() << " -icall-> " << T->getName()
                 << "\n";
              Next = T->isDeclaration() ? nullptr : T;
              break;
            }
          if (!Next)
            OS << "    " << Cur->getName() << ": " << *CB << "\n";
        } else {
          OS << "    " << Cur->getName() << ": " << *CB << "\n";
        }
        break;
      }
      Cur = Next;
    }
  }

  /// Add every thread the threads in \p R may start in turn.
  void close(RootSet &R) const {
    SmallVector<const Function *, 8> Work(R.Fns.begin(), R.Fns.end());
    while (!Work.empty()) {
      const Function *F = Work.pop_back_val();
      if (F->isDeclaration()) {
        R.Top |= !threadFree(*F);
        continue;
      }
      if (auto It = Creates.find(F); It != Creates.end()) {
        R.Top |= It->second.Top;
        for (const Function *G : It->second.Fns)
          if (R.Fns.insert(G).second)
            Work.push_back(G);
      }
    }
  }

  /// The threads that may exist when \p I runs, given \p Init at the entry
  /// of its function: those started on some path from the entry to \p I.
  RootSet aliveAt(const Instruction &I, const RootSet &Init) const {
    const Function &F = *I.getFunction();
    DenseMap<const BasicBlock *, RootSet> In, Out;
    In[&F.getEntryBlock()].merge(Init);
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (const BasicBlock &BB : F) {
        RootSet &BI = In[&BB];
        for (const BasicBlock *P : predecessors(&BB))
          Changed |= BI.merge(Out[P]);
        RootSet O = BI;
        for (const Instruction &J : BB)
          if (const auto *CB = dyn_cast<CallBase>(&J))
            O.merge(callCreates(*CB));
        Changed |= Out[&BB].merge(O);
      }
    }
    RootSet R = In[I.getParent()];
    for (const Instruction &J : *I.getParent()) {
      if (&J == &I)
        break;
      if (const auto *CB = dyn_cast<CallBase>(&J))
        R.merge(callCreates(*CB));
    }
    return R;
  }

  /// Every function a thread started in \p Root can run.
  const SmallPtrSetImpl<const Function *> &reach(const Function *Root) {
    if (auto It = Reach.find(Root); It != Reach.end())
      return It->second;
    SmallPtrSet<const Function *, 32> Seen;
    SmallVector<const Function *, 32> Work;
    auto Add = [&](const Function *F) {
      if (Seen.insert(F).second)
        Work.push_back(F);
    };
    auto AddEnterable = [&]() {
      for (const Function *F : Enterable)
        Add(F);
    };
    if (Root->isDeclaration())
      AddEnterable();
    else
      Add(Root);
    while (!Work.empty()) {
      const Function *F = Work.pop_back_val();
      if (F->isDeclaration())
        continue;
      for (const Instruction &I : instructions(*F)) {
        const auto *CB = dyn_cast<CallBase>(&I);
        if (!CB)
          continue;
        if (CB->isInlineAsm()) {
          if (!isInertAsm(*CB))
            AddEnterable();
          continue;
        }
        auto Visit = [&](const Function &C) {
          if (!C.isDeclaration()) {
            Add(&C);
            return;
          }
          // A new thread's start routine runs on that thread, a root of its
          // own; pthread_create itself enters nothing on this one.
          if (C.getName() == "pthread_create")
            return;
          // A bodiless callee that may run program code may run any function
          // code outside the IR can enter; a carrier runs only its callbacks
          // (audit A37, H2).
          if (!threadFree(C) ||
              (callbackParams(C).empty() && !runsNoProgramCode(C))) {
            AddEnterable();
            return;
          }
          for (const unsigned Idx : callbackParams(C)) {
            const Value *Arg =
                Idx < CB->arg_size()
                    ? CB->getArgOperand(Idx)->stripPointerCastsAndAliases()
                    : nullptr;
            if (const auto *Fn = dyn_cast_or_null<Function>(Arg))
              Add(Fn);
            else if (!Arg || !isa<Constant>(Arg) || isa<GlobalValue>(Arg))
              AddEnterable();
          }
        };
        if (const Function *Callee = dyn_cast<Function>(
                CB->getCalledOperand()->stripPointerCastsAndAliases()))
          Visit(*Callee);
        else if (mayCallForeign(*CB))
          AddEnterable();
        else
          for (const Function *T : ByType.lookup(CB->getFunctionType()))
            Visit(*T);
      }
    }
    return Reach[Root] = std::move(Seen);
  }
};

/// Whether \p F returns twice somewhere: a longjmp back into it can resume
/// after any later thread creation (shapes 30, 43).
static bool hasReturnsTwice(const Function &F) {
  for (const Instruction &I : instructions(F)) {
    const auto *CB = dyn_cast<CallBase>(&I);
    if (!CB)
      continue;
    if (const auto *II = dyn_cast<IntrinsicInst>(CB);
        II && II->getIntrinsicID() == Intrinsic::eh_sjlj_setjmp)
      return true;
    if (CB->hasFnAttr(Attribute::ReturnsTwice))
      return true;
  }
  return false;
}

bool SingleThreadedInfo::storesPrecedeReaders(
    ArrayRef<const Instruction *> Stores,
    ArrayRef<const Instruction *> Accesses, StringRef ModuleAsm) {
  // Whole-program compiles only (A12). In one unit an indirect call may reach
  // another unit's function, which may start a thread or call back into this
  // one, and the callbacks other units hand to carriers are unseen: the model
  // would take threads for absent (audit A37, H1). A per-unit compile takes
  // the whole-program verdicts from the summary instead.
  if (!TsanWholeProgram) {
    LLVM_DEBUG(dbgs() << "  thread roots: not a whole-program compile\n");
    return false;
  }
  if (!MainFunc || MainFunc->isDeclaration() || !MainFunc->use_empty() ||
      hasReturnsTwice(*MainFunc)) {
    LLVM_DEBUG(dbgs() << "  thread roots: no main with one activation\n");
    return false;
  }
  if (!RootModel)
    RootModel = std::make_shared<SWMRThreadRootModel>(M, ModuleAsm, SummaryST);
  SWMRThreadRootModel &RM = *RootModel;
  if (RM.Async.Top) {
    LLVM_DEBUG(dbgs() << "  thread roots: the module registers code the "
                         "model cannot see\n");
    return false;
  }
  SmallPtrSet<const Function *, 8> Touch;
  for (const Instruction *I : Accesses)
    Touch.insert(I->getFunction());
  RootSet AtMainEntry;
  AtMainEntry.Top = ctorMayCreateThread();

  for (const Instruction *S : Stores) {
    const Function *F = S->getFunction();
    RootSet Alive;
    if (F == MainFunc) {
      Alive = RM.aliveAt(*S, AtMainEntry);
    } else {
      // A function only main calls, directly: then the threads alive in it
      // are those alive at its call sites plus those it starts itself.
      if (F->hasAddressTaken() || isNamedOutsideProgram(*F) ||
          isReachableOutsideIR(*F, ModuleAsm) || hasReturnsTwice(*F)) {
        LLVM_DEBUG(dbgs() << "  thread roots: the writer " << F->getName()
                          << " may run outside a call from main\n");
        return false;
      }
      RootSet AtEntry;
      for (const User *U : F->users()) {
        const auto *CB = dyn_cast<CallBase>(U);
        if (!CB || CB->getCalledOperand() != F || CB->getFunction() != MainFunc) {
          LLVM_DEBUG(dbgs() << "  thread roots: the writer " << F->getName()
                            << " is not called only from main\n");
          return false;
        }
        AtEntry.merge(RM.aliveAt(*CB, AtMainEntry));
      }
      Alive = RM.aliveAt(*S, AtEntry);
    }
    const bool TopBeforeClosure = Alive.Top;
    Alive.merge(RM.Async);
    RM.close(Alive);
    if (Alive.Top) {
      LLVM_DEBUG({
        dbgs() << "  thread roots: an unknown thread may run at " << *S
               << (TopBeforeClosure ? " (started on the way to it)"
                                    : " (started by a thread alive there)")
               << "; known roots:";
        for (const Function *R : Alive.Fns)
          dbgs() << " " << R->getName();
        dbgs() << "\n";
        if (TopBeforeClosure) {
          RM.printTopCalls(*MainFunc, dbgs());
          if (F != MainFunc)
            RM.printTopCalls(*F, dbgs());
        } else {
          for (const Function *R : Alive.Fns)
            if (!R->isDeclaration())
              RM.explainTop(*R, dbgs());
        }
      });
      return false;
    }
    for (const Function *Root : Alive.Fns)
      for (const Function *T : Touch)
        if (RM.reach(Root).contains(T)) {
          LLVM_DEBUG(dbgs() << "  thread roots: " << Root->getName()
                            << " may run at " << *S << " and reaches "
                            << T->getName() << "\n");
          return false;
        }
  }
  return true;
}

bool SingleThreadedInfo::unitScanRefuses(const GlobalVariable &GV,
                                         const std::string &ModuleAsm) const {
  // A summary's static was judged on the linked program, where every write
  // shows. This unit's own scan still rejects what it can see makes the
  // verdict wrong whatever the other units do: its address leaving the
  // unit's sight, or a library call writing it (audit A37d, D2). Plain
  // stores are not judged here: the whole program placed them.
  if (isReachableOutsideIR(GV, ModuleAsm))
    return true;
  SmallVector<const Instruction *, 8> Accesses;
  SmallPtrSet<const Value *, 8> VisitedUsers;
  if (!collectAccessingInstrs(&GV, Accesses, VisitedUsers))
    return true;
  for (const Instruction *I : Accesses) {
    if (const auto *LI = dyn_cast<LoadInst>(I))
      if (getUnderlyingObject(LI->getPointerOperand()) == &GV)
        continue;
    if (const auto *SI = dyn_cast<StoreInst>(I))
      if (getUnderlyingObject(SI->getPointerOperand()) == &GV &&
          !storesAddressOf(*SI, GV))
        continue;
    if (const auto *CB = dyn_cast<CallBase>(I))
      if (libCallUse(*CB, GV) == LibCallUse::Read)
        continue;
    return true;
  }
  return false;
}

void SingleThreadedInfo::findSWMRGlobals() {
  LLVM_DEBUG(dbgs() << "\n=== SWMR Analysis ===\n");

  // For each global, check if it's only read in multithreaded functions.
  //
  // Only a global no other translation unit can name qualifies. Each unit is
  // compiled alone, so a global with external linkage -- or a declaration
  // whose definition lives elsewhere -- may be written in a unit this
  // analysis never sees; classifying it read-only here elided every access
  // to it in this unit (memcached's current_time: written by the main
  // thread's clock callback in memcached.c, read unsynchronised by workers in
  // items.c and proto_text.c, where it is only an extern declaration).
  const std::string ModuleAsm = collectModuleAsm(M);
  for (const auto &GV : M.globals()) {
    // Skip constant global variables
    if (GV.isConstant())
      continue;
    if (isNamedOutsideProgram(GV) || GV.isDeclaration())
      continue;
    // Local, but writable from code this unit's IR does not show.
    if (isReachableOutsideIR(GV, ModuleAsm))
      continue;

    LLVM_DEBUG(dbgs() << "Checking global: " << GV.getName() << "\n");
    bool IsWrittenInMT = false;
    // Plain writes made while threads already run: they leave the global
    // read-only for its readers if each precedes their creation.
    SmallVector<const Instruction *, 4> MTStores;

    SmallVector<const Instruction *, 8> Accesses;
    SmallPtrSet<const Value *, 8> VisitedUsers;
    // Its address in another global's initializer: written through a loaded
    // pointer by code this list never shows.
    if (!collectAccessingInstrs(&GV, Accesses, VisitedUsers)) {
      LLVM_DEBUG(dbgs() << "  address is in a constant initializer\n");
      continue;
    }

    for (const Instruction *I : Accesses) {
      // A plain load never writes.
      //
      // Comparing a store's pointer operand against the global itself, as this
      // used to, recognised only `g = x` for a scalar g. It missed `g[2] = x`,
      // whose pointer operand is a constant getelementptr, and anything
      // written through a derived pointer -- so an array written by every
      // thread was still reported as read-only.
      if (const auto *LI = dyn_cast<LoadInst>(I))
        if (getUnderlyingObject(LI->getPointerOperand()) == &GV)
          continue;

      if (const auto *SI = dyn_cast<StoreInst>(I)) {
        // head.next = &head writes the global and publishes its address in
        // the same store: a thread that loads the pointer writes the global
        // through it, and none of those writes is listed here. Taking it for
        // a plain write left head read-only while a thread wrote it (shape
        // 42); it is an escape, below.
        if (getUnderlyingObject(SI->getPointerOperand()) == &GV &&
            !storesAddressOf(*SI, GV)) {
          // A write that runs before any thread exists cannot make the global
          // unsafe to read concurrently.
          if (isSingleThreaded(I))
            continue;
          if (ClSWMRThreadRoots) {
            MTStores.push_back(I);
            continue;
          }
          IsWrittenInMT = true;
          LLVM_DEBUG(dbgs() << "  written in MT context: " << *I << "\n");
          break;
        }
      }

      // A library call that reads or writes only the memory its arguments
      // reach and keeps no pointer (TsanLibFacts.def): a read, or a write
      // judged like a store.
      if (const auto *CB = dyn_cast<CallBase>(I)) {
        const LibCallUse LU = libCallUse(*CB, GV);
        if (LU == LibCallUse::Read)
          continue;
        if (LU == LibCallUse::Write) {
          if (isSingleThreaded(I))
            continue;
          IsWrittenInMT = true;
          LLVM_DEBUG(dbgs() << "  written by a library call in MT context: "
                            << *I << "\n");
          break;
        }
      }

      // Anything else hands the address somewhere we cannot follow: a call, or
      // a store of the pointer itself. The thread-context test does not apply
      // here -- passing &g to pthread_create happens while the program is
      // still single-threaded, and that is precisely the case where the write
      // arrives later, on another thread.
      IsWrittenInMT = true;
      LLVM_DEBUG(dbgs() << "  address escapes at: " << *I << "\n");
      break;
    }

    if (!IsWrittenInMT && !MTStores.empty() &&
        !storesPrecedeReaders(MTStores, Accesses, ModuleAsm)) {
      IsWrittenInMT = true;
      LLVM_DEBUG(dbgs() << "  written in MT context: " << *MTStores.front()
                        << "\n");
    }
    if (!IsWrittenInMT)
      SWMRGlobals.insert(&GV);
  }
}

void SingleThreadedInfo::print(raw_ostream &OS) const {
  if (!ReadFromSummary) {
    OS << "\n============================================\n"
       << "            Thread Creator Functions          \n"
       << "============================================\n\n";
    for (const auto &[Func, Context] : FuncType)
      if (!Func->isDeclaration() && Func->hasName() &&
          Context == FuncContext::ThreadCreator)
        OS << "  " << Func->getName() << "\n";

    OS << "\n============================================\n"
       << "           Multi-Threaded Functions          \n"
       << "============================================\n\n";
    for (const auto &[Func, Context] : FuncType)
      if (!Func->isDeclaration() && Func->hasName() &&
          Context == FuncContext::MultiThreaded)
        OS << "  " << Func->getName() << "\n";
  }

  OS << "\n============================================\n"
     << "           Single-Threaded Functions          \n"
     << "============================================\n\n";
  // main is deliberately absent: it is classified per basic block, and
  // isSingleThreaded() answers false for it, so listing it here as
  // single-threaded described something the analysis does not believe.
  for (const auto &[Func, Context] : FuncType)
    if (!Func->isDeclaration() && Func->hasName() && Func != MainFunc &&
        Context == FuncContext::SingleThreaded)
      OS << "  " << Func->getName() << "\n";

  if (!ReadFromSummary) {
    OS << "\n============================================\n"
       << "            Unclassified Functions           \n"
       << "============================================\n\n";
    for (const auto &[F, CGN] : *CG)
      if (F && !F->isDeclaration() && F->hasName() && !FuncType.contains(F))
        OS << "  " << F->getName() << "\n";
  }

  OS << "\n============================================\n"
     << "              Read-Only Globals              \n"
     << "============================================\n\n";
  for (const GlobalVariable *GV : SWMRGlobals)
    OS << "  " << GV->getName() << "\n";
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

/// A compile unit's identity for the summary: its file name as the compiler
/// was given it and the MD5 of that file's contents, which clang records in
/// the debug info. The directory does not enter: the summary's generator and
/// the timed build compile the same sources in different directories. None
/// without a name or an MD5 (audit A37d, D1).
static std::optional<std::string> unitIdentity(const DICompileUnit &CU) {
  const DIFile *F = CU.getFile();
  if (!F || F->getFilename().empty())
    return std::nullopt;
  const auto CS = F->getChecksum();
  if (!CS || CS->Kind != DIFile::CSK_MD5 || CS->Value.empty())
    return std::nullopt;
  return F->getFilename().str() + " " + CS->Value.str();
}

/// The unit-independent names of \p M's local globals, for the summary: the
/// identity of the compile unit that lists the global (unitIdentity), and its
/// source name, qualified by the function a static inside one belongs to,
/// however deep its block. The linked program and a unit compiled alone name
/// the same static alike; llvm-link's renaming (storage.674) does not enter.
/// A global without exactly one debug entry, or whose unit has no identity,
/// has no key, and a key that two globals share maps to null.
static StringMap<const GlobalVariable *> localGlobalKeys(const Module &M) {
  DenseMap<const DIGlobalVariable *, const DICompileUnit *> CUOf;
  for (const DICompileUnit *CU : M.debug_compile_units())
    for (const DIGlobalVariableExpression *GVE : CU->getGlobalVariables())
      if (GVE && GVE->getVariable())
        CUOf[GVE->getVariable()] = CU;
  StringMap<const GlobalVariable *> Keys;
  for (const GlobalVariable &GV : M.globals()) {
    if (!GV.hasLocalLinkage())
      continue;
    SmallVector<DIGlobalVariableExpression *, 1> GVEs;
    GV.getDebugInfo(GVEs);
    if (GVEs.size() != 1 || !GVEs[0]->getVariable())
      continue;
    const DIGlobalVariable *DV = GVEs[0]->getVariable();
    const auto It = CUOf.find(DV);
    if (It == CUOf.end() || DV->getName().empty())
      continue;
    const std::optional<std::string> Unit = unitIdentity(*It->second);
    if (!Unit)
      continue;
    std::string Key = *Unit + " ";
    const DIScope *Sc = DV->getScope();
    while (Sc && isa<DILexicalBlockBase>(Sc))
      Sc = cast<DILexicalBlockBase>(Sc)->getScope();
    if (const auto *SP = dyn_cast_or_null<DISubprogram>(Sc))
      Key += SP->getName().str() + "::";
    Key += DV->getName().str();
    auto [Ins, New] = Keys.try_emplace(Key, &GV);
    if (!New)
      Ins->second = nullptr;
  }
  return Keys;
}

static constexpr StringLiteral SummaryLocalPrefix = "local ";
static constexpr StringLiteral SummaryHeaderUnits =
    "--- Linked Units (file MD5) ---";

void SingleThreadedInfo::writeSummary() const {
  createLogDir();

  const auto STSummaryPath =
      tsanSummaryDir() + "/" + SingleThreadedSummaryFileName;
  std::ofstream Summary(STSummaryPath);
  if (!Summary.is_open()) {
    errs() << "Error: Could not open " << STSummaryPath << " for writing\n";
    return;
  }
  LLVM_DEBUG(dbgs() << "Writing analysis results to "
                    << SingleThreadedSummaryFileName << "\n");

  // Only externally visible entities: a local one is private to its unit,
  // and llvm-link renames the clashing ones, so a name would be ambiguous.
  // Sorted, so the file is a function of the analysis alone.
  Summary << summaryHeader();
  // The linked module this summary was made from: the program whose compiles
  // may read it (audit A37d, D1). A comment line; readers skip it.
  if (ClSummaryLocalGlobals)
    Summary << "# tsan-summary-link: " << M.getModuleIdentifier() << "\n";
  std::vector<std::string> Lines;
  for (const auto &[Func, Context] : FuncType)
    if (!Func->isDeclaration() && Func->hasName() && Func != MainFunc &&
        !Func->hasLocalLinkage() && Context == FuncContext::SingleThreaded)
      Lines.push_back(Func->getName().str());
  llvm::sort(Lines);
  Summary << SummaryHeaderST << "\n";
  for (const auto &L : Lines)
    Summary << L << "\n";
  Summary << "\n";
  Lines.clear();
  for (const GlobalVariable *GV : SWMRGlobals)
    if (GV->hasName() && !GV->hasLocalLinkage())
      Lines.push_back(GV->getName().str());
  // Statics, by their unit-independent key (-tsan-summary-local-globals).
  if (ClSummaryLocalGlobals)
    for (const auto &E : localGlobalKeys(M))
      if (E.second && SWMRGlobals.contains(E.second))
        Lines.push_back(SummaryLocalPrefix.str() + E.first().str());
  llvm::sort(Lines);
  Summary << SummaryHeaderSWMR << "\n";
  for (const auto &L : Lines)
    Summary << L << "\n";
  // The units linked into this program, by identity, once per unit: a reader
  // takes statics only if its own identity is here exactly once (audit A37d,
  // D1). A unit compiled from the same source for another program is not told
  // apart here; the build passes the summary only to the program's own
  // compiles (the link line names the module it was made from).
  if (ClSummaryLocalGlobals) {
    Lines.clear();
    for (const DICompileUnit *CU : M.debug_compile_units())
      if (const std::optional<std::string> Unit = unitIdentity(*CU))
        Lines.push_back(*Unit);
    llvm::sort(Lines);
    Summary << "\n" << SummaryHeaderUnits.str() << "\n";
    for (const auto &L : Lines)
      Summary << L << "\n";
  }
  Summary.close();
}

bool SingleThreadedInfo::loadSummary() {
  std::ifstream Summary;
  if (!openSummary(Summary, SingleThreadedSummaryFileName))
    return false;
  std::vector<std::string> All;
  for (std::string Line; std::getline(Summary, Line);)
    All.push_back(Line);
  // Statics are taken only by a unit the summary lists exactly once: one
  // compile unit here, with an identity (file name and MD5), named once in
  // the linked units (audit A37d, D1).
  bool TakeLocal = false;
  const DICompileUnit *OnlyCU = nullptr;
  unsigned NumCUs = 0;
  for (const DICompileUnit *CU : M.debug_compile_units()) {
    OnlyCU = CU;
    ++NumCUs;
  }
  if (ClSummaryLocalGlobals && NumCUs == 1)
    if (const std::optional<std::string> Own = unitIdentity(*OnlyCU)) {
      unsigned Listed = 0;
      for (auto L = llvm::find(All, SummaryHeaderUnits.str());
           L != All.end() && ++L != All.end() && !L->empty();)
        Listed += *L == *Own;
      TakeLocal = Listed == 1;
    }
  std::optional<StringMap<const GlobalVariable *>> LocalKeys;
  bool ReadingST = false;
  bool ReadingSWMR = false;
  for (const std::string &Line : All) {
    if (Line == SummaryHeaderST) {
      ReadingST = true;
      ReadingSWMR = false;
      continue;
    }
    if (Line == SummaryHeaderSWMR) {
      ReadingST = false;
      ReadingSWMR = true;
      continue;
    }
    if (Line.empty() || StringRef(Line) == SummaryHeaderUnits) {
      ReadingST = false;
      ReadingSWMR = false;
      continue;
    }
    // A summary speaks only for externally visible entities; a local one of
    // the same name in this unit is a different thing. Statics come keyed by
    // their unit ("local <file> <MD5> [<function>::]<name>",
    // -tsan-summary-local-globals).
    if (ReadingST) {
      if (Line == "main")
        continue; // classified per instruction, never wholesale
      if (const Function *F = M.getFunction(Line))
        if (!F->hasLocalLinkage())
          SummaryST.insert(F);
    } else if (ReadingSWMR) {
      if (StringRef(Line).starts_with(SummaryLocalPrefix)) {
        // A static of this unit, if this compile takes them, the summary
        // lists this unit once, and the key names exactly one static here.
        if (!TakeLocal)
          continue;
        if (!LocalKeys)
          LocalKeys.emplace(localGlobalKeys(M));
        const auto It = LocalKeys->find(
            StringRef(Line).drop_front(SummaryLocalPrefix.size()));
        if (It != LocalKeys->end() && It->second) {
          SummarySWMR.insert(It->second);
          SummarySWMRLocal.insert(It->second);
        }
        continue;
      }
      if (const GlobalVariable *GV = M.getGlobalVariable(Line, true))
        if (!GV->hasLocalLinkage())
          SummarySWMR.insert(GV);
    }
  }
  return true;
}

AnalysisKey SingleThreaded::Key;

SingleThreaded::Result SingleThreaded::run(Module &M,
                                           ModuleAnalysisManager &AM) {
  LLVM_DEBUG(dbgs() << "No summary file found. Running full analysis.\n");
  return SingleThreadedInfo(AM.getResult<CallGraphAnalysis>(M), M);
}

PreservedAnalyses
SingleThreadedPrinterPass::run(Module &M, ModuleAnalysisManager &AM) const {
  OS << "Printing analysis 'Single Threaded' for module '" << M.getName()
     << "':\n";
  AM.getResult<SingleThreaded>(M).print(OS);
  return PreservedAnalyses::all();
}