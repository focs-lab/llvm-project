; -tsan-inline-hit-test with -tsan-inline-hit-test-max-loop=20 and
; -tsan-preserve-most-entries together. Both accesses of the small loop get the
; inline hit test; the load outside any loop keeps its call, to the _pm entry
; with the preserve_most convention. No call reaches a _pm entry without the
; convention. (The test also combined them with -tsan-loop-guard, which the
; compiler now rejects: loop-guard.ll.)

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-max-loop=20 -tsan-preserve-most-entries -S | FileCheck %s --check-prefix=IPM --implicit-check-not=__tsan_shadow_generation

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g = global i32 0, align 4
@h = global i32 0, align 4

define void @f(ptr %a, i64 %n) sanitize_thread {
; IPM-LABEL: @f(
; IPM:         call preserve_mostcc void @__tsan_read4_pm(ptr @g)
; IPM:       loop:
; IPM:         call void @__tsan_read4_miss2(
; IPM:         call void @__tsan_write4_miss2(
; IPM:         ret void
entry:
  %v = load i32, ptr @g, align 4
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %x = load i32, ptr @h, align 4
  %s = add i32 %x, %v
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 %s, ptr %p, align 4
  %i.next = add i64 %i, 1
  %done = icmp eq i64 %i.next, %n
  br i1 %done, label %exit, label %loop
exit:
  ret void
}
