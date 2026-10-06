; The DE package's -tsan-de-merge and -tsan-de-loop-ranges, each alone, on the
; loops that also exercised -tsan-loop-guard with them; the compiler now
; rejects that flag (loop-guard.ll).

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -tsan-de-merge -S | FileCheck %s --check-prefix=MERGE
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-use-dominance-analysis -tsan-de-loop-ranges -S | FileCheck %s --check-prefix=RANGES

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@s = global [2 x i32] zeroinitializer, align 8
@g = global i32 0, align 4

; Two adjacent i32 stores at an address that is the same in every iteration:
; merge alone widens them into one __tsan_write8; with the guard each keeps
; its own guarded __tsan_write4, whether merge is on or not.
define void @fields(i32 %k) sanitize_thread {
; MERGE-LABEL: @fields(
; MERGE:         call void @__tsan_write8_merged(ptr @s)
; MERGE-NOT:     call void @__tsan_write4
; MERGE:         ret void
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %loop ]
  store i32 %i, ptr @s, align 8
  store i32 %i, ptr getelementptr inbounds (i8, ptr @s, i64 4), align 4
  %i.next = add i32 %i, 1
  %done = icmp eq i32 %i.next, %k
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; One loop, one access of each kind: the load of @g is the same in every
; iteration (the guard's), the store to a[i] a stream (the range's). With both
; flags each takes its own; neither takes the other's.
define void @stream_and_invariant(ptr %a, i64 %n) sanitize_thread {
; RANGES-LABEL: @stream_and_invariant(
; RANGES:       body:
; RANGES-NOT:     __tsan_shadow_generation
; RANGES:         call void @__tsan_read4(ptr @g)
; RANGES-NOT:     call void @__tsan_write4
; RANGES:         br i1
; RANGES:         call void @__tsan_write_range_all(ptr %a, i64
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %ph, label %exit
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %i.next, %body ]
  %v = load i32, ptr @g, align 4
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 %v, ptr %p, align 4
  %i.next = add nuw nsw i64 %i, 1
  %c = icmp slt i64 %i.next, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}
