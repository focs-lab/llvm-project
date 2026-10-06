; -tsan-loop-guard is rejected. The guard skipped a re-check of a loop
; access while __tsan_shadow_generation was unchanged, and the runtime keeps
; no such counter any more, so a guard could keep skipping checks that the
; runtime would make. Without the flag the same loop keeps its check in every
; iteration.

; RUN: not opt < %s -passes='module(tsan-module),function(tsan)' -tsan-loop-guard -S 2>&1 | FileCheck %s --check-prefix=REJECT
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -S | FileCheck %s --check-prefix=OFF

; REJECT: LLVM ERROR: -tsan-loop-guard is not supported

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0, align 4

declare void @opaque() nounwind

; OFF-LABEL: @invariant_load(
; OFF-NOT:    __tsan_shadow_generation
; OFF:        call void @__tsan_read4(ptr @g)
; OFF-NEXT:   load i32, ptr @g
define void @invariant_load(i32 %k) sanitize_thread {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %latch ]
  %v = load i32, ptr @g, align 4
  %c = icmp sgt i32 %v, 100
  br i1 %c, label %cold, label %latch
cold:
  call void @opaque()
  br label %latch
latch:
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}
