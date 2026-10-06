; The runtime's thread-locals that compiled code reads (here the thread's state,
; for the inline hit test) are defined hidden under a _local name and exported
; under their public names as aliases. A module built for an executable (it has
; a PIE level) names the hidden definition: a dso_local thread-local, so the
; access is a fixed offset from the thread pointer and needs no GOT load. A
; module that may go into a shared library (PIC without PIE) keeps the exported
; name, and so does every module with -tsan-tls-hidden=0 (a -shared-libsan
; runtime has no hidden definition to resolve to).

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -S \
; RUN:   | FileCheck %s --check-prefix=PIE --implicit-check-not='@__tsan_thread_placeholder{{[^_]}}'
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-tls-hidden=0 -S \
; RUN:   | FileCheck %s --check-prefix=EXPORTED --implicit-check-not=_local
; RUN: sed -e 's/^!llvm.module.flags = !{!0, !1}$/!llvm.module.flags = !{!0}/' %s \
; RUN:   | opt -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -S \
; RUN:   | FileCheck %s --check-prefix=EXPORTED --implicit-check-not=_local

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g8 = global i64 0, align 8

; PIE: @__tsan_thread_placeholder_local = external hidden thread_local(initialexec) global [0 x i8]
; EXPORTED: @__tsan_thread_placeholder = external thread_local(initialexec) global [0 x i8]

define i64 @read8() sanitize_thread {
; PIE-LABEL: define i64 @read8(
; PIE: call ptr @llvm.threadlocal.address.p0(ptr @__tsan_thread_placeholder_local)
; PIE: call void @__tsan_read8_miss2(
; EXPORTED-LABEL: define i64 @read8(
; EXPORTED: call ptr @llvm.threadlocal.address.p0(ptr @__tsan_thread_placeholder)
; EXPORTED: call void @__tsan_read8_miss2(
entry:
  %v = load i64, ptr @g8, align 8
  ret i64 %v
}

!llvm.module.flags = !{!0, !1}
!0 = !{i32 8, !"PIC Level", i32 2}
!1 = !{i32 7, !"PIE Level", i32 2}
