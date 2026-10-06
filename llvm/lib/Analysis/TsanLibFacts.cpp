//===- TsanLibFacts.cpp - Library-function facts for the TSan analyses -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Analysis/TsanLibFacts.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/CommandLine.h"

using namespace llvm;
using namespace llvm::tsanlib;

static cl::opt<bool>
    ClLibFacts("tsan-lib-facts", cl::init(true), cl::Hidden,
               cl::desc("Let the TSan analyses use the library-facts table "
                        "(TsanLibFacts.def); false makes every lookup empty"));

static const Entry Table[] = {
#define TSAN_LIBFN(NAME, ARITY, PTRMASK, WRITES, FACTS, NOESC, SSRC, SDST,     \
                   RETINTO)                                                    \
  {NAME, ARITY, PTRMASK, WRITES, FACTS, NOESC, SSRC, SDST, RETINTO},
#include "llvm/Analysis/TsanLibFacts.def"
};

static const StringMap<SmallVector<const Entry *, 1>> &index() {
  static const StringMap<SmallVector<const Entry *, 1>> Index = [] {
    StringMap<SmallVector<const Entry *, 1>> M;
    for (const Entry &E : Table) {
      auto &Rows = M[E.Name];
      // Rows of one name share the prototype: lookup checks only the first.
      assert((Rows.empty() || (Rows.front()->Arity == E.Arity &&
                               Rows.front()->PtrMask == E.PtrMask &&
                               (Rows.front()->Facts & VarArg) ==
                                   (E.Facts & VarArg))) &&
             "TsanLibFacts.def: rows of one name disagree on the prototype");
      Rows.push_back(&E);
    }
    return M;
  }();
  return Index;
}

static bool prototypeMatches(const Function &F, const Entry &E) {
  const FunctionType *FT = F.getFunctionType();
  if (FT->isVarArg() != bool(E.Facts & VarArg))
    return false;
  if (E.Arity < 0 || FT->getNumParams() != unsigned(E.Arity))
    return false;
  for (unsigned I = 0, N = FT->getNumParams(); I != N; ++I)
    if (FT->getParamType(I)->isPointerTy() != bool((E.PtrMask >> I) & 1))
      return false;
  return true;
}

ArrayRef<const Entry *> tsanlib::lookup(const Function &F) {
  if (!ClLibFacts || !F.isDeclaration() || F.isIntrinsic())
    return {};
  const auto &M = index();
  const auto It = M.find(F.getName());
  if (It == M.end())
    return {};
  // Rows of one name share the prototype (asserted in index()).
  if (!prototypeMatches(F, *It->second.front()))
    return {};
  return It->second;
}

unsigned tsanlib::factsOf(const Function &F) {
  unsigned Facts = 0;
  for (const Entry *E : lookup(F))
    Facts |= E->Facts;
  return Facts & ~unsigned(VarArg);
}

unsigned tsanlib::writesArgsOf(const Function &F) {
  const auto Rows = lookup(F);
  if (Rows.empty())
    return ~0u;
  unsigned W = 0;
  for (const Entry *E : Rows)
    // -1 is unknown; bit 31 (WritesVarArgs) makes the int negative too.
    W |= E->WritesArgs == -1 ? ~0u : unsigned(E->WritesArgs);
  return W;
}
