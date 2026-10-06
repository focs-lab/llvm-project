; -tsan-inline-hit-test-max-loop=N: the hit test is inlined only for accesses in
; a loop with at most N checked accesses (inner loops included); every other
; access keeps its call. 0, the default, inlines it everywhere.

; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-max-loop=1 -S | FileCheck %s --check-prefix=ONE
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-max-loop=2 -S | FileCheck %s --check-prefix=TWO
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -S | FileCheck %s --check-prefix=ALL
; RUN: opt < %s -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test-max-loop=2 -S | FileCheck %s --check-prefix=OFF --implicit-check-not=_miss2

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@g4 = global i32 0, align 4

; One check in the loop, one outside it.
; ONE-LABEL:    @one_check(
; ONE:          call void @__tsan_read4(ptr @g4)
; ONE:          loop:
; ONE-NOT:      call void @__tsan_write4(
; ONE:          call void @__tsan_write4_miss2(
; ONE:          ret void
; ALL-LABEL:    @one_check(
; ALL:          call void @__tsan_read4_miss2(
; ALL:          call void @__tsan_write4_miss2(
; ALL:          ret void
; OFF-LABEL:    @one_check(
; OFF:          call void @__tsan_read4(ptr @g4)
; OFF:          call void @__tsan_write4(ptr %a)
define void @one_check(ptr %p, i64 %n) sanitize_thread {
entry:
  %s = load i32, ptr @g4, align 4
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %a = getelementptr inbounds i32, ptr %p, i64 %i
  store i32 %s, ptr %a, align 4
  %i.next = add i64 %i, 1
  %c = icmp ult i64 %i.next, %n
  br i1 %c, label %loop, label %exit

exit:
  ret void
}

; Two checks, one in an inner loop: the outer loop counts both, so a limit of
; one keeps the outer loop's call and inlines only the inner loop's test.
; ONE-LABEL:    @nested(
; ONE:          call void @__tsan_write4(ptr %a)
; ONE:          inner:
; ONE:          call void @__tsan_write4_miss2(
; ONE:          ret void
; TWO-LABEL:    @nested(
; TWO-NOT:      call void @__tsan_write4(
; TWO:          call void @__tsan_write4_miss2(
; TWO:          call void @__tsan_write4_miss2(
; TWO:          ret void
; OFF-LABEL:    @nested(
; OFF:          call void @__tsan_write4(ptr %a)
; OFF:          call void @__tsan_write4(ptr %b)
define void @nested(ptr %p, ptr %q, i64 %n) sanitize_thread {
entry:
  br label %outer

outer:
  %i = phi i64 [ 0, %entry ], [ %i.next, %outer.latch ]
  %a = getelementptr inbounds i32, ptr %p, i64 %i
  store i32 1, ptr %a, align 4
  br label %inner

inner:
  %j = phi i64 [ 0, %outer ], [ %j.next, %inner ]
  %b = getelementptr inbounds i32, ptr %q, i64 %j
  store i32 2, ptr %b, align 4
  %j.next = add i64 %j, 1
  %cj = icmp ult i64 %j.next, %n
  br i1 %cj, label %inner, label %outer.latch

outer.latch:
  %i.next = add i64 %i, 1
  %ci = icmp ult i64 %i.next, %n
  br i1 %ci, label %outer, label %exit

exit:
  ret void
}
