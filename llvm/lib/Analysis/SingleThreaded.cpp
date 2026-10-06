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

std::string llvm::summaryHeader() {
  return SummaryIdPrefix + TsanSummaryId + "\n" + SummaryFlagsPrefix +
         "whole-program=" + (TsanWholeProgram ? "1" : "0") +
         " external-symbols=" + ClExternalSymbols.getValue() +
         " external-symbols-md5=" + externalSymbolsDigest() + "\n" +
         SummaryRulesPrefix + eaSummaryRules() + "\n";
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

bool llvm::openSummary(std::ifstream &In, const std::string &FileName) {
  // A summary is read only under an id the build names, and the same one it
  // was written under. The directory is relative to the working directory by
  // default: without an id, a summary some other build left there (another
  // program, another compiler) would pass the check below as easily as the
  // one this build made.
  if (TsanSummaryId.empty())
    return false;
  In.open(tsanSummaryDir() + "/" + FileName);
  if (!In.is_open())
    return false;
  std::string First;
  std::getline(In, First);
  const std::string Id = First.rfind(SummaryIdPrefix, 0) == 0
                             ? First.substr(SummaryIdPrefix.size())
                             : std::string();
  if (Id != TsanSummaryId.getValue()) {
    errs() << "warning: ignoring " << FileName << ": written with summary id '"
           << Id << "', this compile uses '" << TsanSummaryId << "'\n";
    In.close();
    return false;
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
  if (Rules != eaSummaryRules()) {
    errs() << "warning: ignoring " << FileName << ": written under rules '"
           << Rules << "', this compile uses '" << eaSummaryRules() << "'\n";
    In.close();
    return false;
  }
  if (!ClExternalSymbols.empty() && Digest != externalSymbolsDigest()) {
    errs() << "warning: ignoring " << FileName
           << ": written with another -tsan-external-symbols list\n";
    In.close();
    return false;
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
  for (const GlobalVariable *GV : SummarySWMR)
    SWMRGlobals.insert(GV);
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
  llvm::sort(Lines);
  Summary << SummaryHeaderSWMR << "\n";
  for (const auto &L : Lines)
    Summary << L << "\n";
  Summary.close();
}

bool SingleThreadedInfo::loadSummary() {
  std::ifstream Summary;
  if (!openSummary(Summary, SingleThreadedSummaryFileName))
    return false;
  std::string Line;
  bool ReadingST = false;
  bool ReadingSWMR = false;
  while (std::getline(Summary, Line)) {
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
    if (Line.empty()) {
      ReadingST = false;
      ReadingSWMR = false;
      continue;
    }
    // A summary speaks only for externally visible entities; a local one of
    // the same name in this unit is a different thing.
    if (ReadingST) {
      if (Line == "main")
        continue; // classified per instruction, never wholesale
      if (const Function *F = M.getFunction(Line))
        if (!F->hasLocalLinkage())
          SummaryST.insert(F);
    } else if (ReadingSWMR) {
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