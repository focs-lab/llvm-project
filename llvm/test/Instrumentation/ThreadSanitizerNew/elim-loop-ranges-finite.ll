; A loop range is emitted only for a loop scalar evolution can count. Under
; mustprogress (the function attribute, or the loop's llvm.loop.mustprogress)
; scalar evolution may count a loop by assuming it finite, a plain store being
; no side effect: @sweep's u8 index steps by 2 and wraps, so with an odd %n its
; exit is never taken, yet it gets a count and a range on an exit it never
; reaches (audit A38, F2). -tsan-de-no-assumed-finite takes only counts that
; hold without that assumption: @sweep and @sweep_md keep their per-iteration
; checks; @counted, which exits by an unsigned bound, keeps its range. The
; function attribute and the loop metadata are put back.

; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -tsan-de-loop-ranges -S | FileCheck %s --check-prefix=ASSUMED
; RUN: opt < %s -passes=tsan -tsan-use-dominance-analysis -tsan-de-loop-ranges -tsan-de-no-assumed-finite -S | FileCheck %s --check-prefix=STRICT

target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; ASSUMED-LABEL: define void @sweep(
; ASSUMED-NOT:     call void @__tsan_write4(
; ASSUMED:         call void @__tsan_write_range_all(
; STRICT-LABEL:  define void @sweep(
; STRICT:          call void @__tsan_write4(
; STRICT-NOT:      call void @__tsan_write_range_all(
; STRICT:          ret void
define void @sweep(ptr %a, i8 %n) sanitize_thread mustprogress {
entry:
  br label %body
body:
  %i = phi i8 [ 0, %entry ], [ %inc, %body ]
  %idx = zext i8 %i to i64
  %p = getelementptr inbounds i32, ptr %a, i64 %idx
  store i32 1, ptr %p, align 4
  %q = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %q, align 4
  %inc = add i8 %i, 2
  %c = icmp eq i8 %inc, %n
  br i1 %c, label %exit, label %body
exit:
  ret void
}

; The same loop, mustprogress through its metadata.
; ASSUMED-LABEL: define void @sweep_md(
; ASSUMED-NOT:     call void @__tsan_write4(
; ASSUMED:         call void @__tsan_write_range_all(
; STRICT-LABEL:  define void @sweep_md(
; STRICT:          call void @__tsan_write4(
; STRICT:          br i1 %c, label %exit, label %body, !llvm.loop
; STRICT-NOT:      call void @__tsan_write_range_all(
; STRICT:          ret void
define void @sweep_md(ptr %a, i8 %n) sanitize_thread {
entry:
  br label %body
body:
  %i = phi i8 [ 0, %entry ], [ %inc, %body ]
  %idx = zext i8 %i to i64
  %p = getelementptr inbounds i32, ptr %a, i64 %idx
  store i32 1, ptr %p, align 4
  %q = getelementptr inbounds i8, ptr %p, i64 4
  store i32 1, ptr %q, align 4
  %inc = add i8 %i, 2
  %c = icmp eq i8 %inc, %n
  br i1 %c, label %exit, label %body, !llvm.loop !0
exit:
  ret void
}

; A count that needs no assumption: ranged both ways.
; ASSUMED-LABEL: define void @counted(
; ASSUMED:         call void @__tsan_write_range_all(
; STRICT-LABEL:  define void @counted(
; STRICT-NOT:      call void @__tsan_write4(
; STRICT:          call void @__tsan_write_range_all(
define void @counted(ptr %a, i64 %n) sanitize_thread mustprogress {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %exit, label %ph
ph:
  br label %body
body:
  %i = phi i64 [ 0, %ph ], [ %inc, %body ]
  %p = getelementptr inbounds i32, ptr %a, i64 %i
  store i32 1, ptr %p, align 4
  %inc = add nuw nsw i64 %i, 1
  %c = icmp ult i64 %inc, %n
  br i1 %c, label %body, label %exit
exit:
  ret void
}

; STRICT: attributes #{{[0-9]+}} = { mustprogress {{.*}}sanitize_thread
; STRICT: !{!"llvm.loop.mustprogress"}
!0 = distinct !{!0, !1}
!1 = !{!"llvm.loop.mustprogress"}
