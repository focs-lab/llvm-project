; The empty-record rule: with -tsan-phase-derive, a phase spec with no line,
; neither the file's nor the whole-program record's, compiles the module
; exactly as without the phase options (no quiet words, no hoisted skip-bit
; reads, no tsan.phase_ctor). The output with the phase options, an empty spec
; and an empty record made by the whole-program pass equals the output without
; them. Controls, each keeping the phase code: the same compile with
; -tsan-phase-empty-inert=false; an empty spec without -tsan-phase-derive (the
; main thread still skips while the others are quiet); and a spec with one
; line.

; RUN: rm -rf %t && mkdir -p %t
; RUN: printf '' > %t/empty.spec
; RUN: echo '# tsan-external-symbols v1' > %t/ext.txt
; RUN: echo 'exclude-all g' > %t/one.spec
; DEFINE: %{tsan} = opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs
; DEFINE: %{phase} = -tsan-phase-quiet-words -tsan-phase-hoist-front -tsan-phase-register-excluded -tsan-phase-config-table-proof
; DEFINE: %{derive} = -tsan-phase-derive -tsan-use-analysis-summaries -tsan-summary-dir=%t/rec -tsan-summary-id=inert-test
; RUN: %{tsan} -S -o %t/plain.ll
; RUN: FileCheck %s --check-prefix=PLAIN < %t/plain.ll
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/rec -tsan-summary-id=inert-test -tsan-phase-guard-spec=%t/empty.spec -tsan-phase-derive -tsan-phase-config-table-proof %s
; RUN: FileCheck %s --check-prefix=REC --input-file=%t/rec/phase_summary.txt
; RUN: %{tsan} %{phase} %{derive} -tsan-phase-guard-spec=%t/empty.spec -S -o %t/inert.ll 2>&1 | FileCheck %s --check-prefix=QUIET --allow-empty --implicit-check-not='ignoring phase_summary' --implicit-check-not='phase guard refused'
; RUN: diff %t/plain.ll %t/inert.ll
; RUN: %{tsan} %{phase} %{derive} -tsan-phase-empty-inert=false -tsan-phase-guard-spec=%t/empty.spec -S | FileCheck %s --check-prefix=KEPT
; RUN: %{tsan} %{phase} -tsan-phase-guard-spec=%t/empty.spec -S | FileCheck %s --check-prefix=KEPT
; The phase options alone, without the inline hit test: an inert module keeps
; that line, and an active one keeps it too (no hit test is added) and calls the
; phase entries (R3) where the inline =fs test would skip, the plain entry for
; the excluded @g; with the inline hit test given, those accesses get the
; inline test instead.
; DEFINE: %{bare} = opt < %s -passes='module(tsan-module),function(tsan)'
; RUN: %{bare} -S -o %t/bare.ll
; RUN: %{bare} %{phase} %{derive} -tsan-phase-guard-spec=%t/empty.spec -S -o %t/bare-inert.ll
; RUN: diff %t/bare.ll %t/bare-inert.ll
; RUN: FileCheck %s --check-prefix=BARE < %t/bare.ll
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/rec1 -tsan-summary-id=inert-test -tsan-phase-guard-spec=%t/one.spec -tsan-phase-derive -tsan-phase-config-table-proof %s
; RUN: %{bare} %{phase} -tsan-phase-derive -tsan-use-analysis-summaries -tsan-summary-dir=%t/rec1 -tsan-summary-id=inert-test -tsan-phase-guard-spec=%t/one.spec -S -o %t/bare-one.ll
; RUN: %{tsan} %{phase} -tsan-phase-derive -tsan-use-analysis-summaries -tsan-summary-dir=%t/rec1 -tsan-summary-id=inert-test -tsan-phase-guard-spec=%t/one.spec -S -o %t/full-one.ll
; RUN: FileCheck %s --check-prefix=R3 --implicit-check-not='tsan.single' --implicit-check-not='tsan.fs' < %t/bare-one.ll
; RUN: FileCheck %s --check-prefix=ONE < %t/full-one.ll
; The hoisted front read needs the hit test that reads it; with the test turned
; off it is not emitted (it used to dereference a missing placeholder).
; RUN: %{bare} -tsan-inline-hit-test=false -tsan-inline-hit-test-skip-single=fs %{phase} -tsan-phase-guard-spec=%t/one.spec -S | FileCheck %s --check-prefix=NOHIT
; RUN: %{tsan} %{phase} -tsan-phase-derive -tsan-use-analysis-summaries -tsan-summary-dir=%t/rec1 -tsan-summary-id=inert-test -tsan-phase-guard-spec=%t/one.spec -S 2>&1 | FileCheck %s --check-prefix=ONE --implicit-check-not='phase guard refused'

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0
@h = global i32 0

declare void @callee()

define i32 @f(ptr %p) sanitize_thread {
entry:
  %v = load i32, ptr %p
  call void @callee()
  store i32 %v, ptr @h
  %w = load i32, ptr @g
  ret i32 %w
}

; The record was read and holds no derived line (its spec digest is the empty
; base's).
; REC: # tsan-summary-rules:
; REC-NEXT: phase-derived-base [[D:[0-9A-F]+]]
; REC-NEXT: phase-derived-spec [[D]]{{$}}

; QUIET-NOT: tsan

; KEPT: @llvm.global_ctors = {{.*}}@tsan.phase_ctor
; KEPT: %tsan.single.h{{[0-9]*}} = and i32
; KEPT: call void @__tsan_phase_init(

; BARE-NOT: tsan.fs
; BARE: call void @__tsan_read4(
; R3-DAG: call void @__tsan_phase_read4(ptr %p)
; R3-DAG: call void @__tsan_phase_write4(ptr @h)
; R3-DAG: call void @__tsan_read4(ptr @g)
; R3: call void @__tsan_phase_init(i64 {{-?[0-9]+}}, i32 7)
; NOHIT-NOT: tsan.single.h
; NOHIT: call void @__tsan_phase_init(

; ONE: %tsan.single.h{{[0-9]*}} = and i32
; ONE: call void @__tsan_phase_init(
; PLAIN-NOT: __tsan_phase_init
; PLAIN-NOT: tsan.single.h
