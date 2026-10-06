//===- TsanLibFacts.h - Library-function facts for the TSan analyses -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// One table of what the TSan instrumentation-reduction analyses may assume
// about functions the program calls but does not define (libc, libm,
// libstdc++, libevent, OpenSSL, zlib, ...). The entries live in
// TsanLibFacts.def; each analysis reads only the facts it needs:
//
//   NoThread       STC, and SWMR through STC: starts no thread and runs no
//                  program code.
//   NoLockRel      LO: releases no lock the caller holds and runs no program
//                  code.
//   NoSync         DE: creates no happens-before edge TSan models.
//   ArgMemOnly     SWMR: reads and writes no program memory except what its
//                  pointer arguments reach, keeps no pointer to that memory
//                  after it returns, and stores no pointer except by copying
//                  bytes into a buffer it writes (errno and state private to
//                  the library excepted). Which arguments it may write
//                  through is the row's WritesArgs. It says nothing about
//                  where the bytes go: that is EA's columns.
//   PureReader     EA: reads caller buffers but passes none of their bytes
//                  anywhere (strlen, strcmp, memcmp).
//   VarArg         part of the prototype, not a fact.
//
// A fact is a claim about the library's documented semantics (POSIX, the C
// and C++ standards, the glibc manual, the library's own documentation), not
// about the program. It is used only for a call to a declaration: a program
// that defines a function of the same name is analysed from its body. The
// C and POSIX standards reserve these names (with external linkage) to the
// implementation, so a declaration of one binds to the library (A4). The
// prototype is checked as well -- arity, varargs and which parameters are
// pointers -- so a same-named function with another signature does not
// match.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_ANALYSIS_TSANLIBFACTS_H
#define LLVM_ANALYSIS_TSANLIBFACTS_H

#include "llvm/ADT/ArrayRef.h"

namespace llvm {
class Function;

namespace tsanlib {

enum Fact : unsigned {
  NoThread = 1u << 0,
  NoLockRel = 1u << 1,
  NoSync = 1u << 2,
  ArgMemOnly = 1u << 3,
  PureReader = 1u << 4,
  VarArg = 1u << 5,
};

/// WritesArgs bit for the variadic pointer arguments (printf's %n, scanf).
constexpr unsigned WritesVarArgs = 1u << 31;

/// One row of TsanLibFacts.def. Unused integer columns are -1. A function
/// with two store pairs has two rows; the rows of one name must agree on the
/// prototype.
struct Entry {
  const char *Name;
  int Arity;         ///< Fixed parameters.
  unsigned PtrMask;  ///< Bit i: parameter i is a pointer.
  int WritesArgs;    ///< Bit i: the call may write through parameter i;
                     ///< WritesVarArgs for the variadic ones (-1: unknown).
  unsigned Facts;    ///< Fact bits, VarArg included.
  int NoEscArgs;     ///< EA: bit i: argument i does not escape (-1: none);
                     ///< bit 31 reserved for the variadic arguments.
  int StoresSrc;     ///< EA: the library stores this argument's pointer ...
  int StoresDst;     ///< ... through this one (strtol's end pointer).
  int RetInto;       ///< EA: the result points into this argument.
};

/// The rows for \p F: F is a declaration, not an intrinsic, and its name and
/// prototype match. Empty otherwise, and always under -tsan-lib-facts=false
/// (the table's off switch: the same binary gives the verdicts without it).
ArrayRef<const Entry *> lookup(const Function &F);

/// The union of the fact bits of \p F's rows (0 if it has none).
unsigned factsOf(const Function &F);

/// Whether every bit of \p Facts holds for \p F.
inline bool has(const Function &F, unsigned Facts) {
  return (factsOf(F) & Facts) == Facts;
}

/// The parameters \p F may write through, as a WritesArgs mask; all bits set
/// when unknown or when \p F has no row.
unsigned writesArgsOf(const Function &F);

} // namespace tsanlib
} // namespace llvm

#endif // LLVM_ANALYSIS_TSANLIBFACTS_H
